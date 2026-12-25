package main

import (
	"bufio"
	"bytes"
	"encoding/binary"
	"encoding/json"
	"errors"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"net/netip"
	"net/url"
	"os"
	"path/filepath"
	"regexp"
	"runtime"
	"slices"
	"strings"
	"sync"
	"testing"
	"time"
)

type rig struct {
	*testing.T
	s         *server
	web       *httptest.Server
	dir, game string
	cookie    *http.Cookie
}

func put(t *testing.T, path, text string) {
	t.Helper()
	if err := errors.Join(os.MkdirAll(filepath.Dir(path), 0o755), os.WriteFile(path, []byte(text), 0o644)); err != nil {
		t.Fatal(err)
	}
}

func newRig(t *testing.T) *rig {
	r := &rig{T: t, dir: t.TempDir(), game: t.TempDir()}
	program := filepath.Join(r.dir, "program")
	put(t, filepath.Join(program, "index.html"), `<html lang="en">`)
	put(t, filepath.Join(program, "hailstone.js"), "js")
	put(t, filepath.Join(r.dir, "Hailstone.bin"), "launcher")
	put(t, filepath.Join(r.game, "eqgame.exe"), "0123456789")
	put(t, filepath.Join(r.game, "Resources", "a b.txt"), "deep")
	settings, err := openSettings(filepath.Join(r.dir, "launcher.ini"))
	if err != nil {
		t.Fatal(err)
	}
	folder, err := openDataFolder(r.dir, append([]string{"Hailstone.bin"}, ownNames...))
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { folder.root.Close() })
	r.web = httptest.NewUnstartedServer(nil)
	r.s = newServer(r.web.Listener.Addr().String(), program, settings, folder)
	r.web.Config.Handler = r.s
	r.web.Start()
	t.Cleanup(r.web.Close)
	r.cookie = &http.Cookie{Name: r.s.cookieName(), Value: r.s.session}
	return r
}

func (r *rig) ask(method, path, body string, change func(*http.Request)) (*http.Response, string) {
	r.Helper()
	q, _ := http.NewRequest(method, r.web.URL+path, strings.NewReader(body))
	q.AddCookie(r.cookie)
	q.Header.Set(pageHeader, "1")
	if change != nil {
		change(q)
	}
	a, err := http.DefaultTransport.RoundTrip(q)
	if err != nil {
		r.Fatal(err)
	}
	defer a.Body.Close()
	text, _ := io.ReadAll(a.Body)
	return a, string(text)
}

func (r *rig) data(op, path, more, body string) (string, string) {
	r.Helper()
	a, text := r.ask("POST", "/data?op="+op+"&path="+url.QueryEscape(path)+more, body, nil)
	if a.StatusCode != 200 {
		r.Fatalf("%s %s: %d", op, path, a.StatusCode)
	}
	return text, a.Header.Get("X-Hailstone-Error")
}

func (r *rig) want(error string, op, path, more, body string) string {
	r.Helper()
	text, got := r.data(op, path, more, body)
	if got != error {
		r.Errorf("%s %q%s: %q, not %q", op, path, more, got, error)
	}
	return text
}

func TestOnlyThePageGetsIn(t *testing.T) {
	r := newRig(t)
	for name, change := range map[string]func(*http.Request){
		"no cookie":    func(q *http.Request) { q.Header.Del("Cookie") },
		"wrong cookie": func(q *http.Request) { q.Header.Set("Cookie", r.s.cookieName()+"=x") },
		"another host": func(q *http.Request) { q.Host = "evil.example" },
		"localhost":    func(q *http.Request) { q.Host = strings.Replace(r.s.host, "127.0.0.1", "localhost", 1) },
	} {
		for _, path := range []string{"/", "/launcher", "/data?op=list&path=.", "/game?path=eqgame.exe", "/udp", "/again"} {
			if a, _ := r.ask("GET", path, "", change); a.StatusCode != 403 {
				t.Errorf("%s: %s answered %d", name, path, a.StatusCode)
			}
		}
	}
	for _, path := range []string{"/data?op=list&path=.", "/launcher/game", "/launcher/pick"} {
		if a, _ := r.ask("POST", path, "", func(q *http.Request) { q.Header.Del(pageHeader) }); a.StatusCode != 403 {
			t.Errorf("%s without the header: %d", path, a.StatusCode)
		}
	}
	a, text := r.ask("GET", "/", "", nil)
	if a.StatusCode != 200 || text != `<html data-launcher lang="en">` {
		t.Errorf("the page: %d %q", a.StatusCode, text)
	}
	if a.Header.Get("Cross-Origin-Opener-Policy") != "same-origin" || a.Header.Get("Cross-Origin-Embedder-Policy") != "require-corp" {
		t.Error("the page is not isolated")
	}
	for _, path := range []string{"/../launcher.ini", "/launcher.ini", "/%2e%2e/launcher.ini", "/index.html/x.js"} {
		if a, _ := r.ask("GET", path, "", nil); a.StatusCode != 404 {
			t.Errorf("%s: %d", path, a.StatusCode)
		}
	}
}

func TestAKeyOpensOnce(t *testing.T) {
	r := newRig(t)
	noCookie := func(q *http.Request) { q.Header.Del("Cookie") }
	address := strings.TrimPrefix(r.s.address(), "http://"+r.s.host)
	a, _ := r.ask("GET", address, "", noCookie)
	if a.StatusCode != 200 || len(a.Cookies()) != 1 {
		t.Fatalf("%d, %v", a.StatusCode, a.Cookies())
	}
	if c := a.Cookies()[0]; c.Value != r.s.session || !c.HttpOnly || c.SameSite != http.SameSiteStrictMode {
		t.Errorf("the cookie: %v", c)
	}
	if a, _ := r.ask("GET", address, "", noCookie); a.StatusCode != 403 {
		t.Errorf("the key again: %d", a.StatusCode)
	}
	if a, _ := r.ask("GET", address, "", nil); a.StatusCode != 200 {
		t.Errorf("a reload with the cookie: %d", a.StatusCode)
	}
	old := r.s.address()
	r.s.keys[old[strings.Index(old, "=")+1:]] = time.Now().Add(-time.Second)
	if a, _ := r.ask("GET", strings.TrimPrefix(old, "http://"+r.s.host), "", noCookie); a.StatusCode != 403 {
		t.Errorf("an old key: %d", a.StatusCode)
	}
}

func TestDataFolder(t *testing.T) {
	r := newRig(t)
	r.want("", "mkdir", "servers", "&mode=755", "")
	r.want("EEXIST", "mkdir", "servers", "&mode=755", "")
	r.want("ENOENT", "mkdir", "no/such", "&mode=755", "")
	r.want("", "create", "servers/a b.ini", "&mode=644", "")
	r.want("EEXIST", "create", "servers/a b.ini", "&mode=644", "")
	r.want("", "write", "servers/a b.ini", "&at=0", "hello world")
	r.want("", "write", "servers/a b.ini", "&at=6", "there")
	r.want("", "sync", "servers/a b.ini", "", "")
	if got := r.want("", "read", "servers/a b.ini", "&at=6&size=100", ""); got != "there" {
		t.Errorf("read %q", got)
	}
	r.want("", "resize", "servers/a b.ini", "&size=5", "")
	if got := r.want("", "read", "servers/a b.ini", "&at=0&size=100", ""); got != "hello" {
		t.Errorf("read %q", got)
	}
	if got := r.want("", "read", "servers/a b.ini", "&at=50&size=100", ""); got != "" {
		t.Errorf("past the end: %q", got)
	}
	if got := r.want("", "stat", "servers/a b.ini", "", ""); !regexp.MustCompile(`^f\t5\t\d{13}$`).MatchString(got) {
		t.Errorf("stat %q", got)
	}
	if got := r.want("", "stat", ".", "", ""); !strings.HasPrefix(got, "d\t") {
		t.Errorf("stat %q", got)
	}
	if got := r.want("", "list", "servers", "", ""); !regexp.MustCompile(`^f\t5\t\d+\ta b\.ini\n$`).MatchString(got) {
		t.Errorf("list %q", got)
	}
	r.want("", "create", "servers/new", "&mode=644", "")
	r.want("", "write", "servers/new", "&at=0", "newer")
	r.want("", "rename", "servers/new", "&to=servers/a+b.ini", "") // over the old one, as every save does
	if got, _ := os.ReadFile(filepath.Join(r.dir, "servers", "a b.ini")); string(got) != "newer" {
		t.Errorf("after the rename: %q", got)
	}
	r.want("ENOTEMPTY", "remove", "servers", "", "")
	r.want("", "remove", "servers/a b.ini", "", "")
	r.want("ENOENT", "remove", "servers/a b.ini", "", "")
	r.want("ENOENT", "stat", "servers/a b.ini", "", "")
	r.want("ENOENT", "read", "servers/a b.ini", "&at=0&size=1", "")
	r.want("ENOENT", "write", "servers/a b.ini", "&at=0", "x")
	r.want("", "remove", "servers", "", "")
	r.want("EINVAL", "read", "x", "&at=-1&size=1", "")
	r.want("EINVAL", "read", "x", "&at=0&size=99999999999", "")
	r.want("EINVAL", "burn", "x", "", "")
}

func TestThePageStaysInTheFolder(t *testing.T) {
	r := newRig(t)
	outside := filepath.Join(t.TempDir(), "outside")
	put(t, outside, "secret")
	for _, path := range []string{"../x", "/etc/passwd", "a/../../x", "a//b", "", "a/./b", "a\x00b"} {
		for _, op := range []string{"stat", "read", "write", "create", "remove"} {
			r.want("EINVAL", op, path, "&at=0&size=9&mode=644", "x")
		}
		r.want("EINVAL", "rename", "hailstone.ini", "&to="+url.QueryEscape(path), "")
	}
	if runtime.GOOS == "windows" {
		return
	}
	os.Symlink(outside, filepath.Join(r.dir, "link"))
	os.Symlink(filepath.Dir(outside), filepath.Join(r.dir, "links"))
	for _, path := range []string{"link", "links/outside"} {
		if text, error := r.data("read", path, "&at=0&size=9", ""); error == "" || text != "" {
			t.Errorf("%s was read: %q", path, text)
		}
		if _, error := r.data("write", path, "&at=0", "x"); error == "" {
			t.Errorf("%s was written", path)
		}
	}
	if got, _ := os.ReadFile(outside); string(got) != "secret" {
		t.Errorf("outside is now %q", got)
	}
}

func TestThePageCannotChangeTheProgram(t *testing.T) {
	r := newRig(t)
	put(t, filepath.Join(r.dir, "hailstone.ini"), "x")
	for _, path := range []string{"program/index.html", "program", "PROGRAM/hailstone.js", "launcher.ini", "Hailstone.bin", "."} {
		for _, op := range []string{"write", "resize", "remove", "create", "mkdir"} {
			r.want("EPERM", op, path, "&at=0&size=0&mode=644", "x")
		}
		r.want("EPERM", "rename", path, "&to=elsewhere", "")
		r.want("EPERM", "rename", "hailstone.ini", "&to="+path, "")
	}
	for _, path := range []string{"version.dll", "Hailstone.EXE", "run.bat", "x.exe.", "Hailstone.exe.local"} {
		r.want("EPERM", "create", path, "&mode=755", "")
	}
	r.want("", "mkdir", "plugins", "&mode=755", "")
	r.want("", "create", "plugins/a.dll", "&mode=644", "") // where the desktop client's plugins are too
	if runtime.GOOS != "windows" {
		os.Symlink("program", filepath.Join(r.dir, "other")) // a second name for it
		r.want("EPERM", "write", "other/index.html", "&at=0", "x")
	}
	if got := r.want("", "read", "program/index.html", "&at=0&size=5", ""); got != "<html" {
		t.Errorf("read %q", got)
	}
}

func TestGameFolder(t *testing.T) {
	r := newRig(t)
	if a, _ := r.ask("GET", "/game?path=eqgame.exe", "", nil); a.StatusCode != 404 {
		t.Errorf("without a folder: %d", a.StatusCode)
	}
	for dir, why := range map[string]string{"": "No folder was given", " ": "No folder was given", "relative": "no folder relative",
		r.dir: "no EverQuest files", filepath.Join(r.game, "none"): "There is no folder", filepath.Join(r.game, "eqgame.exe"): "There is no folder"} {
		if a, text := r.ask("POST", "/launcher/game", dir, nil); a.StatusCode != 422 || !strings.Contains(text, why) {
			t.Errorf("%q: %d %s", dir, a.StatusCode, text)
		}
	}
	a, text := r.ask("POST", "/launcher/game", ` "`+r.game+`" `, nil)
	var state map[string]string
	if json.Unmarshal([]byte(text), &state); a.StatusCode != 200 || state["game"] != r.game {
		t.Fatalf("%d %s", a.StatusCode, text)
	}
	if again, _ := openSettings(r.s.settings.path); again.get("game_dir") != r.game || again.get("browser") != "auto" {
		t.Error("the folder was not saved, or the rest was lost")
	}
	if runtime.GOOS != "windows" {
		os.Symlink(r.game, filepath.Join(r.game, "Resources", "round")) // must not go on for ever
	}
	_, text = r.ask("GET", "/launcher/files", "", nil)
	var files []gameFile
	json.Unmarshal([]byte(text), &files)
	slices.SortFunc(files, func(a, b gameFile) int { return strings.Compare(a.Path, b.Path) })
	if want := []gameFile{{"Resources/a b.txt", 4}, {"eqgame.exe", 10}}; !slices.Equal(files, want) {
		t.Errorf("files %v", files)
	}
	a, text = r.ask("GET", "/game?path=eqgame.exe", "", func(q *http.Request) { q.Header.Set("Range", "bytes=3-5") })
	if a.StatusCode != 206 || text != "345" {
		t.Errorf("a range: %d %q", a.StatusCode, text)
	}
	for _, path := range []string{"../x", "Resources", "none", "/etc/passwd", ""} {
		if a, _ := r.ask("GET", "/game?path="+url.QueryEscape(path), "", nil); a.StatusCode != 404 {
			t.Errorf("%q: %d", path, a.StatusCode)
		}
	}
	if a, _ := r.ask("POST", "/game?path=eqgame.exe", "x", nil); a.StatusCode != 405 {
		t.Errorf("writing the game: %d", a.StatusCode)
	}
}

func TestPickingAFolder(t *testing.T) {
	r := newRig(t)
	r.s.pick = func() (string, error) { return "", nil }
	if a, text := r.ask("POST", "/launcher/pick", "", nil); a.StatusCode != 200 || !strings.Contains(text, `"game":""`) {
		t.Errorf("closed: %d %s", a.StatusCode, text)
	}
	r.s.pick = func() (string, error) { return r.game, nil }
	if a, _ := r.ask("POST", "/launcher/pick", "", nil); a.StatusCode != 200 || r.s.gameDir() != r.game {
		t.Errorf("picked: %d %q", a.StatusCode, r.s.gameDir())
	}
	r.s.pick = func() (string, error) { return "", errors.New("no dialog") }
	if a, text := r.ask("POST", "/launcher/pick", "", nil); a.StatusCode != 501 || !strings.Contains(text, "no dialog") {
		t.Errorf("none: %d %s", a.StatusCode, text)
	}
}

// A browser's end of a WebSocket.
type page struct {
	*testing.T
	conn net.Conn
	in   *bufio.Reader
}

func (r *rig) page(path, name string) *page {
	r.Helper()
	conn, err := net.Dial("tcp", r.s.host)
	if err != nil {
		r.Fatal(err)
	}
	r.Cleanup(func() { conn.Close() })
	q, _ := http.NewRequest("GET", r.web.URL+path, nil)
	q.AddCookie(r.cookie)
	for k, v := range map[string]string{"Origin": "http://" + r.s.host, "Upgrade": "websocket", "Connection": "Upgrade",
		"Sec-WebSocket-Key": "dGhlIHNhbXBsZSBub25jZQ==", "Sec-WebSocket-Version": "13", "Sec-WebSocket-Protocol": name} {
		q.Header.Set(k, v)
	}
	q.Write(conn)
	in := bufio.NewReader(conn)
	a, err := http.ReadResponse(in, q)
	if err != nil || a.StatusCode != 101 || a.Header.Get("Sec-WebSocket-Accept") != "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=" {
		r.Fatalf("handshake: %v %v", a, err)
	}
	return &page{r.T, conn, in}
}

func (p *page) send(first byte, payload []byte) {
	head := []byte{first, 0x80 | byte(len(payload))}
	if len(payload) > 125 {
		head = binary.BigEndian.AppendUint16([]byte{first, 0x80 | 126}, uint16(len(payload)))
	}
	mask := []byte{1, 2, 3, 4}
	head = append(head, mask...)
	for i, b := range payload {
		head = append(head, b^mask[i%4])
	}
	p.conn.Write(head)
}

func (p *page) get() (byte, []byte) {
	p.Helper()
	p.conn.SetReadDeadline(time.Now().Add(5 * time.Second))
	var head [2]byte
	if _, err := io.ReadFull(p.in, head[:]); err != nil {
		p.Fatal(err)
	}
	size := int(head[1])
	if size == 126 {
		var wide [2]byte
		io.ReadFull(p.in, wide[:])
		size = int(binary.BigEndian.Uint16(wide[:]))
	}
	payload := make([]byte, size)
	io.ReadFull(p.in, payload)
	return head[0] & 15, payload
}

func datagram(to netip.AddrPort, text string) []byte {
	m := append([]byte{msgDatagram}, packed(to.Addr())...)
	return append(binary.BigEndian.AppendUint16(m, to.Port()), text...)
}

func gameServer(t *testing.T) (*net.UDPConn, netip.AddrPort) {
	udp, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { udp.Close() })
	udp.SetDeadline(time.Now().Add(20 * time.Second))
	return udp, udp.LocalAddr().(*net.UDPAddr).AddrPort()
}

func receive(t *testing.T, udp *net.UDPConn) (string, netip.AddrPort) {
	t.Helper()
	buffer := make([]byte, 65536)
	n, from, err := udp.ReadFromUDPAddrPort(buffer)
	if err != nil {
		t.Fatal(err)
	}
	return string(buffer[:n]), from
}

func TestDatagrams(t *testing.T) {
	r := newRig(t)
	game, at := gameServer(t)
	p := r.page("/udp", "")
	long := strings.Repeat("x", 1400)
	m := datagram(at, long)
	p.send(opBinary, m[:3]) // in two fragments, with a ping between them
	p.send(0x80|opPing, []byte("?"))
	p.send(0x80|opContinuation, m[3:])
	if op, text := p.get(); op != opPong || string(text) != "?" {
		t.Errorf("the ping: %d %q", op, text)
	}
	text, from := receive(t, game)
	if text != long {
		t.Errorf("%d bytes came", len(text))
	}
	other, _ := gameServer(t)
	other.WriteToUDPAddrPort([]byte("not asked"), from)
	time.Sleep(50 * time.Millisecond)
	game.WriteToUDPAddrPort([]byte("answer"), from)
	if op, got := p.get(); op != opBinary || !bytes.Equal(got, datagram(at, "answer")) {
		t.Errorf("%d %q", op, got)
	}
	for burst := range 5 { // no more at once than the test's own socket holds
		for i := range 100 {
			p.send(0x80|opBinary, datagram(at, string(rune('a'+(burst+i)%26))))
		}
		for i := range 100 {
			if text, _ := receive(t, game); text != string(rune('a'+(burst+i)%26)) {
				t.Fatalf("datagram %d of burst %d: %q", i, burst, text)
			}
		}
	}
}

func TestALostConnectionKeepsItsPort(t *testing.T) {
	r := newRig(t)
	game, at := gameServer(t)
	port := func(name string) (*page, netip.AddrPort) {
		p := r.page("/udp", name)
		p.send(0x80|opBinary, datagram(at, "hi"))
		_, from := receive(t, game)
		return p, from
	}
	name := "hailstone-" + strings.Repeat("0a", 16)
	p, first := port(name)
	p.conn.Close()
	time.Sleep(50 * time.Millisecond)
	p, second := port(name)
	if first != second {
		t.Error("a lost one came back with another port")
	}
	p2, third := port(name) // before the old connection is missed
	if third != first {
		t.Error("the port did not go along")
	}
	_ = p
	p2.send(0x80|opClose, []byte{3, 232})
	if op, _ := p2.get(); op != opClose {
		t.Error("the close was not answered")
	}
	time.Sleep(50 * time.Millisecond)
	if _, fourth := port(name); fourth == first {
		t.Error("a closed one was kept")
	}

	r.s.links.keep = 20 * time.Millisecond
	name = "hailstone-" + strings.Repeat("0b", 16)
	p, _ = port(name)
	p.conn.Close()
	time.Sleep(200 * time.Millisecond)
	r.s.links.mutex.Lock()
	defer r.s.links.mutex.Unlock()
	if r.s.links.byName[name] != nil {
		t.Error("it did not expire")
	}
}

func TestBrokenFramesClose(t *testing.T) {
	r := newRig(t)
	for name, c := range map[string]struct {
		bytes []byte
		code  uint16
	}{
		"unmasked":       {[]byte{0x82, 1, 0}, 1002},
		"reserved":       {[]byte{0xF2, 0x80, 0, 0, 0, 0}, 1002},
		"text":           {[]byte{0x81, 0x80, 0, 0, 0, 0}, 1003},
		"continuation":   {[]byte{0x80, 0x80, 0, 0, 0, 0}, 1002},
		"too long":       {[]byte{0x82, 0xFF, 0, 0, 0, 0, 0xFF, 0, 0, 0}, 1009},
		"negative":       {[]byte{0x82, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}, 1009},
		"no datagram":    {[]byte{0x82, 0x81, 0, 0, 0, 0, 1}, 1002},
		"no such family": {[]byte{0x82, 0x82, 0, 0, 0, 0, 1, 5}, 1002},
	} {
		p := r.page("/udp", "")
		p.conn.Write(c.bytes)
		if op, got := p.get(); op != opClose || binary.BigEndian.Uint16(got) != c.code {
			t.Errorf("%s: %d %v", name, op, got)
		}
	}
	if a, _ := r.ask("GET", "/udp", "", func(q *http.Request) { q.Header.Set("Origin", "http://127.0.0.1:1") }); a.StatusCode != 403 {
		t.Errorf("another site's page: %d", a.StatusCode)
	}
}

func TestWhereDatagramsMayGo(t *testing.T) {
	for text, want := range map[string]bool{"1.2.3.4:5999": true, "192.168.1.2:1": true, "[2001:db8::1]:9": true, "1.2.3.4:0": false,
		"224.0.0.1:9": false, "255.255.255.255:9": false, "0.0.0.0:9": false, "[ff02::1]:9": false, "[::]:9": false} {
		if got := mayReceive(netip.MustParseAddrPort(text)); got != want {
			t.Errorf("%s: %v", text, got)
		}
	}
}

func TestLookup(t *testing.T) {
	r := newRig(t)
	p := r.page("/udp", "")
	p.send(0x80|opBinary, append([]byte{msgLookup}, "localhost"...))
	if _, got := p.get(); !bytes.HasPrefix(got, []byte{msgAddresses, 4, 127, 0, 0, 1}) {
		t.Errorf("localhost: %v", got)
	}
	p.send(0x80|opBinary, append([]byte{msgLookup}, "no..name"...))
	if _, got := p.get(); got[0] != msgError || len(got) < 2 {
		t.Errorf("no name: %q", got)
	}
}

func TestFetch(t *testing.T) {
	var hub *httptest.Server
	hub = httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, q *http.Request) {
		switch q.URL.Path {
		case "/file":
			io.WriteString(w, "whole")
		case "/moved":
			http.Redirect(w, q, "/file", http.StatusFound)
		case "/away":
			http.Redirect(w, q, "http://localhost:1/x", http.StatusFound)
		case "/cut":
			w.Header().Set("Content-Length", "100")
			io.WriteString(w, "half")
		default:
			http.NotFound(w, q)
		}
	}))
	defer hub.Close()
	r := newRig(t)
	r.s.fetch = newFetcher(func(a string) bool { return strings.HasPrefix(a, hub.URL+"/") })
	get := func(path string) (*http.Response, string) {
		return r.ask("GET", "/fetch?url="+url.QueryEscape(hub.URL+path), "", nil)
	}
	a, text := get("/moved")
	if a.StatusCode != 200 || text != "whole" || a.Header.Get("X-Hailstone-Url") != hub.URL+"/file" || a.Header.Get("X-Hailstone-Status") != "200" {
		t.Errorf("%d %q %v", a.StatusCode, text, a.Header)
	}
	if a, _ := get("/none"); a.StatusCode != 502 || a.Header.Get("X-Hailstone-Status") != "404" {
		t.Errorf("none: %d %v", a.StatusCode, a.Header)
	}
	if a, text := get("/away"); a.StatusCode != 502 || a.Header.Get("X-Hailstone-Status") != "0" || !strings.Contains(text, "may not come from") {
		t.Errorf("away: %d %q", a.StatusCode, text)
	}
	q, _ := http.NewRequest("GET", r.web.URL+"/fetch?url="+url.QueryEscape(hub.URL+"/cut"), nil)
	q.AddCookie(r.cookie)
	q.Header.Set(pageHeader, "1")
	if a, err := http.DefaultClient.Do(q); err == nil {
		if _, err = io.ReadAll(a.Body); err == nil {
			t.Error("a cut file looked whole")
		}
	}
}

func TestGitHubAlone(t *testing.T) {
	for address, want := range map[string]bool{"https://github.com/a/b": true, "https://GitHub.com/a": true, "http://github.com/a": false,
		"https://github.com:444/a": false, "https://github.com@evil.example/": false, "https://evil.example/github.com/": false,
		"https://github.com": false, "https://github.com/a b": false, "https://127.0.0.1/": false} {
		if fromGitHub(address) != want {
			t.Errorf("%s: %v", address, !want)
		}
	}
	source, err := os.ReadFile("../../src/core/addon_source.cpp")
	if err != nil {
		t.Skip("not in the repository")
	}
	_, after, _ := strings.Cut(string(source), "addon_download_allowed(")
	body, _, _ := strings.Cut(after, "\n}")
	var hosts []string
	for _, m := range regexp.MustCompile(`"([a-z.-]+\.com)"`).FindAllStringSubmatch(body, -1) {
		hosts = append(hosts, m[1])
	}
	ours := slices.Sorted(slices.Values(fetchHosts))
	if slices.Sort(hosts); !slices.Equal(hosts, ours) {
		t.Errorf("the client allows %v, the launcher %v", hosts, ours)
	}
}

func TestASecondStartHandsOver(t *testing.T) {
	r := newRig(t)
	var opened []string
	var mutex sync.Mutex
	r.s.open = func(address string) error {
		mutex.Lock()
		defer mutex.Unlock()
		opened = append(opened, address)
		return nil
	}
	path := filepath.Join(r.dir, "launcher.run")
	if running, err := handOver(path, r.s.host, r.s.again); running || err != nil {
		t.Fatal(running, err)
	}
	if running, err := handOver(path, "127.0.0.1:1", "x"); !running || err != nil || len(opened) != 1 {
		t.Fatal(running, err, opened)
	}
	put(t, path, "127.0.0.1:1 dead\n") // of one that was killed
	if running, err := handOver(path, r.s.host, r.s.again); running || err != nil {
		t.Fatal(running, err)
	}
	if text, _ := os.ReadFile(path); !strings.HasPrefix(string(text), r.s.host) {
		t.Errorf("it holds %q", text)
	}
}

func TestItEndsWithItsLastPage(t *testing.T) {
	p := newPageWatch()
	ended := func() bool {
		select {
		case <-p.done:
			return true
		default:
			return false
		}
	}
	p.come(nil)
	p.end() // a timer that fired as the page came
	if ended() {
		t.Error("it ended with a page open")
	}
	p.go_(nil)
	p.quiet.Reset(time.Millisecond)
	time.Sleep(50 * time.Millisecond)
	if !ended() {
		t.Error("it goes on without a page")
	}
	r := newRig(t)
	page := r.page("/alive", "")
	page.send(0x80|opPing, nil)
	page.get()
	if r.s.pages.count() != 1 {
		t.Error("the page is not counted")
	}
}

func TestPlaces(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("macOS paths")
	}
	root := t.TempDir()
	if got := findPlaces(root+"/Hailstone", "/config"); got != (places{root + "/program", root}) {
		t.Errorf("beside the program: %v", got)
	}
	inside := root + "/Hailstone.app/Contents/Resources/program"
	if got := findPlaces(root+"/Hailstone.app/Contents/MacOS/Hailstone", "/config"); got != (places{inside, "/config/Hailstone"}) {
		t.Errorf("an app alone: %v", got)
	}
	put(t, root+"/ui/modern/ui.ini", "")
	if got := findPlaces(root+"/Hailstone.app/Contents/MacOS/Hailstone", "/config"); got != (places{inside, root}) {
		t.Errorf("an app in its folder: %v", got)
	}
}
