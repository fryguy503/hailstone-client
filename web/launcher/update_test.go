package main

import (
	"archive/zip"
	"crypto/ed25519"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"io"
	"io/fs"
	"net"
	"net/http"
	"net/http/httptest"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"runtime"
	"slices"
	"strings"
	"sync"
	"testing"
	"time"
)

func releaseKey() (string, ed25519.PrivateKey) {
	private := ed25519.NewKeyFromSeed([]byte("a key of these tests and no other"[:32]))
	return hex.EncodeToString(private.Public().(ed25519.PublicKey)), private
}

func signed(body string) string {
	_, private := releaseKey()
	return body + "signature " + hex.EncodeToString(ed25519.Sign(private, []byte(body))) + "\n"
}

func TestManifest(t *testing.T) {
	key, _ := releaseKey()
	hash := strings.Repeat("ab", 32)
	good := "hailstone-update 1\nversion 1.2.3-beta\nnotes https://example.org/x\nlater record\n" +
		"package linux-x64 core 5 " + hash + " desktop.zip\npackage web-macos core 7 " + hash + " web.zip\n"
	m, err := parseManifest(signed(good), key, "web-macos")
	if err != nil || m.version != "1.2.3-beta" || m.notes != "https://example.org/x" || m.pack == nil || m.pack.file != "web.zip" || m.pack.size != 7 {
		t.Fatal(m, err)
	}
	if m, err := parseManifest(signed(good), key, "web-linux-x64"); err != nil || m.pack != nil {
		t.Error("another system's package", m, err)
	}
	for name, text := range map[string]string{
		"unsigned":               good,
		"changed":                strings.Replace(signed(good), "1.2.3", "1.2.4", 1),
		"more after it":          signed(good) + "version 9.0.0\n",
		"another kind":           signed(strings.Replace(good, "update 1", "update 2", 1)),
		"no version":             signed("hailstone-update 1\n"),
		"two versions":           signed(good + "version 2.0.0\n"),
		"a version that is none": signed(strings.Replace(good, "1.2.3", "1.02.3", 1)),
		"a folder in a name":     signed(strings.Replace(good, " web.zip", " ../web.zip", 1)),
		"a script for notes":     signed(strings.Replace(good, "https://example.org/x", "javascript:x", 1)),
		"no size":                signed(strings.Replace(good, "core 7", "core 0", 1)),
		"empty":                  "",
	} {
		if m, err := parseManifest(text, key, "web-macos"); err == nil {
			t.Errorf("%s: taken, %+v", name, m)
		}
	}
	if _, err := parseManifest(signed(good), strings.Repeat("00", 32), "web-macos"); err == nil {
		t.Error("another key's signature was taken")
	}
}

func TestVersionsInOrder(t *testing.T) {
	order := []string{"0.7.8-alpha", "0.7.8-alpha.1", "0.7.8-alpha.beta", "0.7.8-beta", "0.7.8-beta.2", "0.7.8-beta.11", "0.7.8", "0.7.10-beta", "0.10.0", "1.0.0"}
	for i, a := range order {
		for j, b := range order {
			if got := compareVersions(a, b); got < 0 != (i < j) || got > 0 != (i > j) {
				t.Errorf("%s and %s: %d", a, b, got)
			}
		}
	}
}

func TestTheDesktopsFeed(t *testing.T) {
	cmake, err := os.ReadFile("../../CMakeLists.txt")
	if err != nil {
		t.Skip(err)
	}
	if m := regexp.MustCompile(`HAILSTONE_UPDATE_FEED "([^"]+)"`).FindSubmatch(cmake); m == nil || string(m[1]) != usualFeed {
		t.Errorf("the feed is %s, not %s", m[1], usualFeed)
	}
}

// release is a feed with one version in it.
type release struct {
	*httptest.Server
	mutex    sync.Mutex
	manifest string
	files    map[string][]byte
}

func newRelease(t *testing.T) *release {
	r := &release{files: map[string][]byte{}}
	r.Server = httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, q *http.Request) {
		r.mutex.Lock()
		defer r.mutex.Unlock()
		if q.URL.Path == "/latest/feed.txt" {
			io.WriteString(w, r.manifest)
		} else if file, there := r.files[strings.TrimPrefix(q.URL.Path, "/latest/")]; there {
			w.Write(file)
		} else {
			http.NotFound(w, q)
		}
	}))
	t.Cleanup(r.Close)
	return r
}

func zipped(t *testing.T, files map[string]string, runs string) []byte {
	var whole strings.Builder
	z := zip.NewWriter(&whole)
	for name, text := range files {
		h := &zip.FileHeader{Name: "hailstone-web/" + name, Method: zip.Deflate}
		h.SetMode(0o644)
		if name == runs {
			h.SetMode(0o755)
		}
		w, err := z.CreateHeader(h)
		if err != nil {
			t.Fatal(err)
		}
		io.WriteString(w, text)
	}
	if err := z.Close(); err != nil {
		t.Fatal(err)
	}
	return []byte(whole.String())
}

func (r *release) put(version string, pack []byte) {
	r.mutex.Lock()
	defer r.mutex.Unlock()
	r.files["web.zip"] = pack
	r.manifest = signed(fmt.Sprintf("hailstone-update 1\nversion %s\npackage %s core %d %x web.zip\n",
		version, updatePlatform(), len(pack), sha256.Sum256(pack)))
}

func folderAt(t *testing.T, root string) map[string]string {
	t.Helper()
	all := map[string]string{}
	err := filepath.WalkDir(root, func(path string, d fs.DirEntry, err error) error {
		if err == nil && d.Type().IsRegular() {
			text, _ := os.ReadFile(path)
			name, _ := filepath.Rel(root, path)
			all[filepath.ToSlash(name)] = string(text)
		}
		return err
	})
	if err != nil {
		t.Fatal(err)
	}
	return all
}

func ending() string {
	if runtime.GOOS == "windows" {
		return ".exe"
	}
	return ""
}

var built sync.Map // version: a function that builds it once

// program is the launcher itself with a version of its own.
func program(t *testing.T, version string) string {
	t.Helper()
	build, _ := built.LoadOrStore(version, sync.OnceValues(func() (string, error) {
		key, _ := releaseKey()
		return buildGo("-tags", "quick", "-ldflags", "-X main.version="+version+" -X main.updateKey="+key, ".")
	}))
	exe, err := build.(func() (string, error))()
	if err != nil {
		t.Skip("no Go to build with:", err)
	}
	return exe
}

func buildGo(args ...string) (string, error) {
	dir, err := os.MkdirTemp("", "hailstone-launcher-")
	if err != nil {
		return "", err
	}
	defer os.RemoveAll(dir)
	at := filepath.Join(dir, "it"+ending())
	if out, err := exec.Command("go", append([]string{"build", "-o", at}, args...)...).CombinedOutput(); err != nil {
		return "", fmt.Errorf("%w %s", err, out)
	}
	text, err := os.ReadFile(at)
	return string(text), err
}

func packageOf(shipped, exe, version string, more ...string) map[string]string {
	files := map[string]string{shipped: exe, "program/index.html": `<html lang="en">` + version, "ui/modern/ui.ini": version}
	for _, name := range more {
		files[name] = version
	}
	names := []string{"program/files.txt"}
	for name := range files {
		names = append(names, name)
	}
	slices.Sort(names)
	files["program/files.txt"] = strings.Join(names, "\n") + "\n"
	return files
}

func read(t *testing.T, path string) string {
	t.Helper()
	text, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	return string(text)
}

type installed struct {
	*testing.T
	in    *installation
	u     *updater
	feed  *release
	files map[string]string
}

// newInstalled is version 1.0.0 in a folder with a player's files, and a feed.
func newInstalled(t *testing.T) *installed {
	key, _ := releaseKey()
	dir := t.TempDir()
	in := newInstallation(filepath.Join(dir, "Hailstone"+ending()))
	x := &installed{T: t, in: in, feed: newRelease(t)}
	x.files = packageOf(in.shipped, "old program", "1.0.0", "ui/gone.lua")
	for name, text := range x.files {
		put(t, filepath.Join(dir, name), text)
	}
	put(t, filepath.Join(dir, "hailstone.ini"), "mine")
	put(t, filepath.Join(dir, "ui", "my pack", "a.lua"), "mine too")
	s, err := openSettings(filepath.Join(dir, "launcher.ini"))
	if err != nil {
		t.Fatal(err)
	}
	s.set("update_feed", x.feed.URL+"/latest/feed.txt")
	x.u = newUpdater("1.0.0", key, s, in)
	return x
}

func (x *installed) after(state string) updateState {
	x.Helper()
	for range 600 {
		if s := x.u.now(); s.State == state {
			return s
		}
		time.Sleep(50 * time.Millisecond)
	}
	x.Fatalf("never %s: %+v", state, x.u.now())
	return updateState{}
}

func TestAnUpdateGoesInAndComesOut(t *testing.T) {
	t.Parallel()
	x := newInstalled(t)
	before := folderAt(t, x.in.root)
	exe := program(t, "1.1.0-beta")
	x.feed.put("1.1.0-beta", zipped(t, packageOf(x.in.shipped, exe, "1.1.0-beta", "ui/new file.lua"), x.in.shipped))
	x.u.check()
	if s := x.u.now(); s.State != "available" || s.New != "1.1.0-beta" || s.ByHand != "" {
		t.Fatalf("%+v", s)
	}
	if err := x.u.begin(); err != nil {
		t.Fatal(err)
	}
	if err := x.u.begin(); err == nil {
		t.Error("begun twice")
	}
	x.after("installing")
	if version := <-x.u.ready; version != "1.1.0-beta" {
		t.Fatal(version)
	}
	if err := x.in.swap("1.1.0-beta"); err != nil {
		t.Fatal(err)
	}
	now := folderAt(t, x.in.root)
	if now[x.in.shipped] != exe || now["ui/modern/ui.ini"] != "1.1.0-beta" || now["ui/new file.lua"] == "" ||
		now["hailstone.ini"] != "mine" || now["ui/my pack/a.lua"] != "mine too" {
		t.Error("not the new version, or not the player's files")
	}
	if _, there := now["ui/gone.lua"]; there {
		t.Error("a file the new version does not have stayed")
	}
	if info, err := os.Stat(x.in.exe); err != nil || runtime.GOOS != "windows" && info.Mode().Perm()&0o111 == 0 {
		t.Error("the program does not run", err)
	}
	if err := x.in.undo(); err != nil {
		t.Fatal(err)
	}
	x.in.finish()
	after := folderAt(t, x.in.root)
	delete(before, "launcher.ini")
	delete(after, "launcher.ini")
	if fmt.Sprint(before) != fmt.Sprint(after) {
		t.Error("the old version is not back as it was")
	}
}

// Cut off after any of its moves, the install is undone at the next start of the old program.
func TestACutInstallIsUndone(t *testing.T) {
	t.Parallel()
	for cut := 0; ; cut++ {
		x := newInstalled(t)
		before := folderAt(t, x.in.root)
		for name, text := range packageOf(x.in.shipped, "new program", "2.0.0", "ui/new.lua") {
			put(t, x.in.unpacked(name), text)
		}
		if err := x.in.swap("2.0.0"); err != nil {
			t.Fatal(err)
		}
		var plan journal
		if err := json.Unmarshal([]byte(read(t, x.in.journal())), &plan); err != nil {
			t.Fatal(err)
		}
		if last := plan.Moves[len(plan.Moves)-1]; last.Name != x.in.shipped {
			t.Fatal("the program is not the last to go in, but ", last.Name)
		}
		if cut >= len(plan.Moves) {
			// Whole: the new program is the one that starts, and keeps it.
			if err := x.in.tidy("2.0.0"); err != nil || read(t, x.in.exe) != "new program" || x.in.interrupted() {
				t.Error("a whole install did not stay", err)
			}
			return
		}
		// As it is after `cut` moves: the later ones taken back by hand.
		for _, m := range slices.Backward(plan.Moves[cut:]) {
			if !m.Gone {
				os.MkdirAll(filepath.Dir(x.in.unpacked(m.Name)), 0o755)
				os.Rename(x.in.place(m.Name), x.in.unpacked(m.Name))
			}
			if m.Had {
				os.Rename(x.in.previous(m.Name), x.in.place(m.Name))
			}
		}
		if err := x.in.tidy("1.0.0"); err != nil {
			t.Fatal(cut, err)
		}
		if after := folderAt(t, x.in.root); fmt.Sprint(before) != fmt.Sprint(after) {
			t.Errorf("cut after %d moves: %v, not %v", cut, after, before)
		}
	}
}

func TestAFailedMovePutsAllBack(t *testing.T) {
	x := newInstalled(t)
	for name, text := range packageOf(x.in.shipped, "new", "2.0.0", "zz/late.lua") {
		put(t, x.in.unpacked(name), text)
	}
	put(t, filepath.Join(x.in.root, "zz"), "the player's file, where the update has a folder")
	before := folderAt(t, x.in.root)
	if x.in.swap("2.0.0") == nil {
		t.Fatal("it went in")
	}
	after := folderAt(t, x.in.root)
	for name, text := range before {
		if !strings.HasPrefix(name, "launcher.update/") && after[name] != text {
			t.Errorf("%s is %q", name, after[name])
		}
	}
	if x.in.interrupted() {
		t.Error("still to be undone")
	}
}

func TestPackagesThatAreRefused(t *testing.T) {
	t.Parallel()
	x := newInstalled(t)
	exe := program(t, "2.0.0")
	before := folderAt(t, x.in.root)
	for name, change := range map[string]func(map[string]string){
		"another version in it":       func(f map[string]string) { f[x.in.shipped] = program(t, "1.9.0") },
		"a program that runs nowhere": func(f map[string]string) { f[x.in.shipped] = "not a program" },
		"a file out of the folder":    func(f map[string]string) { f["../evil"] = "x" },
		"a file it does not list":     func(f map[string]string) { f["ui/extra.lua"] = "x" },
		"a file that is missing":      func(f map[string]string) { delete(f, "ui/modern/ui.ini") },
		"no list":                     func(f map[string]string) { delete(f, "program/files.txt") },
		"a list with a way out":       func(f map[string]string) { f["program/files.txt"] += "../../x\n" },
	} {
		files := packageOf(x.in.shipped, exe, "2.0.0")
		change(files)
		x.feed.put("2.0.0", zipped(t, files, x.in.shipped))
		x.u.check()
		if err := x.u.begin(); err != nil {
			t.Fatal(name, err)
		}
		if s := x.after("available"); s.Error == "" {
			t.Errorf("%s: no reason", name)
		}
	}
	// A download that is not what the manifest says: another file, a longer one, none.
	for name, change := range map[string]func(){
		"changed": func() { x.feed.files["web.zip"][100] ^= 1 },
		"longer":  func() { x.feed.files["web.zip"] = append(x.feed.files["web.zip"], 0) },
		"gone":    func() { delete(x.feed.files, "web.zip") },
	} {
		x.feed.put("2.0.0", zipped(t, packageOf(x.in.shipped, exe, "2.0.0"), x.in.shipped))
		x.u.check()
		change()
		if err := x.u.begin(); err != nil {
			t.Fatal(name, err)
		}
		if s := x.after("available"); s.Error == "" {
			t.Errorf("%s: no reason", name)
		}
	}
	after := folderAt(t, x.in.root)
	for name, text := range before {
		if name != "launcher.ini" && after[name] != text {
			t.Errorf("%s changed", name)
		}
	}
}

func TestWhatTheCheckSays(t *testing.T) {
	x := newInstalled(t)
	says := func(state string) {
		t.Helper()
		x.u.check()
		if s := x.u.now(); s.State != state {
			t.Errorf("%+v, not %s", s, state)
		}
	}
	says("unknown") // nothing there
	x.feed.put("1.0.0", []byte("x"))
	if err := x.u.begin(); err != nil { // "Look again"
		t.Error(err)
	}
	if s := x.after("current"); s.Error != "" {
		t.Errorf("%+v", s)
	}
	x.feed.put("1.0.0-beta", []byte("x"))
	says("behind") // than what it showed before
	x.feed.manifest = signed("hailstone-update 1\nversion 3.0.0\n")
	says("available")
	if s := x.u.now(); s.ByHand == "" || x.u.begin() == nil {
		t.Error("offered without a package")
	}
	x.u.settings.set("update_check", "0")
	if s := newUpdater("1.0.0", x.u.key, x.u.settings, x.in).now(); s.State != "off" {
		t.Errorf("switched off: %+v", s)
	}
}

func TestAnAppsPlaces(t *testing.T) {
	dir := t.TempDir()
	exe := filepath.Join(dir, "My Hail.app", "Contents", "MacOS", "Hailstone")
	put(t, exe, "")
	in := newInstallation(exe)
	if !in.alone || in.place("ui/modern/ui.ini") != "" {
		t.Error("an app on its own would be given the folder's files")
	}
	put(t, filepath.Join(dir, "ui", "modern", "ui.ini"), "")
	in = newInstallation(exe)
	for name, want := range map[string]string{
		"Hailstone.app/Contents/MacOS/Hailstone": exe,
		"Hailstone.app/Contents/Info.plist":      filepath.Join(dir, "My Hail.app", "Contents", "Info.plist"),
		"ui/modern/ui.ini":                       filepath.Join(dir, "ui", "modern", "ui.ini"),
	} {
		if got := in.place(name); got != want {
			t.Errorf("%s: %s", name, got)
		}
	}
}

// Without an app its folder's name is a name like others, not a way out of the folder.
func TestNoAppNoSpecialName(t *testing.T) {
	dir := t.TempDir()
	in := newInstallation(filepath.Join(dir, "Hailstone"+ending()))
	if got, want := in.place("Hailstone.app/x"), filepath.Join(dir, "Hailstone.app", "x"); got != want {
		t.Errorf("%s, not %s", got, want)
	}
}

func TestAFileWithItsCaseChanged(t *testing.T) {
	x := newInstalled(t)
	put(t, filepath.Join(x.in.root, "ui", "GONE.lua"), "?") // where names have no case, the same file
	put(t, x.in.place("ui/gone.lua"), "1.0.0")
	for name, text := range packageOf(x.in.shipped, "new program", "2.0.0", "ui/Gone.lua") {
		put(t, x.in.unpacked(name), text)
	}
	if err := x.in.swap("2.0.0"); err != nil {
		t.Fatal(err)
	}
	if got := read(t, x.in.place("ui/Gone.lua")); got != "2.0.0" {
		t.Error(got)
	}
	if err := x.in.undo(); err != nil || read(t, x.in.place("ui/gone.lua")) != "1.0.0" {
		t.Error("not put back", err)
	}
}

// Another program has the port by the time the next launcher wants it: that one opens a page of its own, says where it is
// in launcher.run alone, and leaves the old version's files to the launcher that waits for it.
func TestTheNextVersionWithoutThePort(t *testing.T) {
	t.Parallel()
	x := newInstalled(t)
	put(t, x.in.exe, program(t, "1.1.0"))
	os.Chmod(x.in.exe, 0o755)
	put(t, x.in.journal(), `{"version":"1.1.0"}`)
	put(t, x.in.previous("ui/gone.lua"), "old")
	taken := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, q *http.Request) {
		if len(q.Cookies()) > 0 {
			t.Error("the cookie went to another program")
		}
		io.WriteString(w, `{"version":"1.1.0"}`)
	}))
	defer taken.Close()
	run := filepath.Join(x.in.root, "launcher.run")
	page := handover{Host: strings.TrimPrefix(taken.URL, "http://"), Session: "0123456789abcdef"}
	defer func(args []string) { os.Args = args }(os.Args)
	os.Args = []string{"", "--no-browser"}
	if err := x.in.follow(page, "1.1.0", run); err != nil {
		t.Fatal(err)
	}
	if host, _, _ := strings.Cut(read(t, run), " "); host == page.Host || !x.in.interrupted() || !isFile(x.in.previous("ui/gone.lua")) {
		t.Error("the other program was taken for it, or the old version's files are gone")
	}
	// It has the 10 minutes of a page that is yet to come: ask it to go.
	host, _, _ := strings.Cut(read(t, run), " ")
	socket(t, host, page.Session).Close()
	for range 400 {
		if !isFile(run) {
			time.Sleep(100 * time.Millisecond)
			return
		}
		time.Sleep(50 * time.Millisecond)
	}
	t.Error("the launcher runs on")
}

// socket is a page that is open in the launcher at host.
func socket(t *testing.T, host, session string) net.Conn {
	t.Helper()
	c, err := net.Dial("tcp", host)
	if err != nil {
		t.Fatal(err)
	}
	fmt.Fprintf(c, "GET /alive HTTP/1.1\r\nHost: %s\r\nOrigin: http://%s\r\nCookie: %s=%s\r\nUpgrade: websocket\r\n"+
		"Connection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: MDEyMzQ1Njc4OWFiY2RlZg==\r\n\r\n",
		host, host, cookieName(host), session)
	first := make([]byte, 12)
	if _, err := io.ReadFull(c, first); err != nil || string(first) != "HTTP/1.1 101" {
		t.Fatalf("%q %v", first, err)
	}
	return c
}

func TestOnePageUpdates(t *testing.T) {
	r := newRig(t)
	x := newInstalled(t)
	x.feed.put("9.0.0", []byte("no zip"))
	r.s.updates = x.u
	x.u.check()
	r.page("/alive", "")
	other := r.page("/alive", "")
	for r.s.pages.count() < 2 {
		time.Sleep(10 * time.Millisecond)
	}
	if a, text := r.ask("POST", "/launcher/update", "", nil); a.StatusCode != 409 {
		t.Errorf("with two pages: %d %s", a.StatusCode, text)
	}
	other.conn.Close()
	for r.s.pages.count() > 1 {
		time.Sleep(10 * time.Millisecond)
	}
	if a, text := r.ask("POST", "/launcher/update", "", nil); a.StatusCode != 200 || !strings.Contains(text, `"version":"1.0.0"`) {
		t.Errorf("with one page: %d %s", a.StatusCode, text)
	}
	x.after("available")
	if a, _ := r.ask("POST", "/launcher/update", "", func(q *http.Request) { q.Header.Del(pageHeader) }); a.StatusCode != 403 {
		t.Errorf("without the header: %d", a.StatusCode)
	}
}

// takeOver runs version 1.0.0 for real, has its page ask for the update, and waits until it says what `done` wants. It
// returns the page's way to ask, which must still be let in by its cookie.
func takeOver(t *testing.T, version, next string, done func(updateState) bool) (*installed, func(method, path string) (string, error)) {
	x := newInstalled(t)
	put(t, x.in.exe, program(t, "1.0.0"))
	if err := os.Chmod(x.in.exe, 0o755); err != nil {
		t.Fatal(err)
	}
	x.feed.put(version, zipped(t, packageOf(x.in.shipped, next, version), x.in.shipped))
	c := exec.Command(x.in.exe, "--no-browser")
	c.Stderr = os.Stderr
	out, err := c.StdoutPipe()
	if err != nil {
		t.Fatal(err)
	}
	if err := c.Start(); err != nil {
		t.Fatal(err)
	}
	said := make([]byte, 200)
	n, _ := out.Read(said)
	address := strings.TrimSpace(string(said[:n]))
	client := &http.Client{Timeout: 5 * time.Second, Transport: &http.Transport{DisableKeepAlives: true}}
	first, err := client.Get(address)
	if err != nil || len(first.Cookies()) != 1 {
		c.Process.Kill()
		t.Fatal(address, err)
	}
	first.Body.Close()
	ask := func(method, path string) (string, error) {
		q, _ := http.NewRequest(method, strings.Split(address, "/open")[0]+path, nil)
		q.AddCookie(first.Cookies()[0])
		q.Header.Set(pageHeader, "1")
		a, err := client.Do(q)
		if err != nil {
			return "", err
		}
		defer a.Body.Close()
		text, err := io.ReadAll(a.Body)
		return string(text), err
	}
	until := func(done func(updateState) bool) {
		t.Helper()
		var s updateState
		for range 600 {
			if text, err := ask("GET", "/launcher/update"); err == nil && json.Unmarshal([]byte(text), &s) == nil && done(s) {
				return
			}
			time.Sleep(50 * time.Millisecond)
		}
		c.Process.Kill()
		t.Fatalf("the last it said: %+v", s)
	}
	run := filepath.Join(x.in.root, "launcher.run")
	t.Cleanup(func() { // the one that runs now ends without a page
		for range 600 {
			if !isFile(run) {
				time.Sleep(100 * time.Millisecond) // removed just before its end
				return
			}
			time.Sleep(50 * time.Millisecond)
		}
		t.Error("the launcher runs on without a page")
	})
	until(func(s updateState) bool { return s.State == "available" })
	ask("POST", "/launcher/update")
	until(done)
	if err := c.Wait(); err != nil {
		t.Error("the first launcher:", err)
	}
	if !isFile(run) {
		t.Error("a second start would not find the launcher")
	}
	return x, ask
}

func TestTheNextVersionTakesOver(t *testing.T) {
	t.Parallel()
	x, ask := takeOver(t, "1.1.0", program(t, "1.1.0"), func(s updateState) bool { return s.Version == "1.1.0" && s.State == "current" })
	if text, err := ask("GET", "/"); err != nil || !strings.HasSuffix(text, "1.1.0") {
		t.Errorf("the page: %q %v", text, err)
	}
	if x.in.interrupted() {
		t.Error("the update is not finished")
	}
}

// One that says its version and never serves.
func TestAVersionThatDoesNotServeIsTakenOut(t *testing.T) {
	t.Parallel()
	source := filepath.Join(t.TempDir(), "main.go")
	put(t, source, `package main
import "os"
func main() { if len(os.Args) > 1 && os.Args[1] == "--version" { os.Stdout.WriteString("1.2.0") } else { os.Exit(3) } }`)
	broken, err := buildGo(source)
	if err != nil {
		t.Skip("no Go to build with:", err)
	}
	x, ask := takeOver(t, "1.2.0", broken, func(s updateState) bool { return s.Version == "1.0.0" && s.State == "available" && s.Error != "" })
	if text, err := ask("GET", "/"); err != nil || !strings.HasSuffix(text, "1.0.0") {
		t.Errorf("the page: %q %v", text, err)
	}
	if x.in.interrupted() || read(t, x.in.exe) != program(t, "1.0.0") {
		t.Error("the version before it is not back")
	}
}
