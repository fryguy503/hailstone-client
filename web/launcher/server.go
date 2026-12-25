package main

// What the page may ask of the launcher, and who counts as the page.

import (
	"bytes"
	"crypto/rand"
	"crypto/subtle"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"io"
	"net"
	"net/http"
	"os"
	"path"
	"path/filepath"
	"strings"
	"sync"
	"time"
)

const (
	linkKeep   = 60 * time.Second // a lost connection's UDP sockets, for the page to come back to
	keyLives   = 5 * time.Minute  // of an address for the browser that no one opened
	pageHeader = "X-Hailstone-Fetch"
)

type server struct {
	host     string // 127.0.0.1:port, the one name the page has
	program  string // the page's files
	settings *settings
	data     *dataFolder
	links    *links
	fetch    *fetcher
	pages    *pageWatch
	updates  *updater
	pick     func() (string, error)
	open     func(address string) error // in a browser
	again    string                     // what a second start of the launcher shows (once.go)

	mutex   sync.Mutex
	session string               // the cookie's value
	keys    map[string]time.Time // for one opening each
	game    string               // the game's folder, looked at and found to be one
	picking sync.Mutex
	sockets chan struct{}
}

func randomName() string {
	b := make([]byte, 16)
	rand.Read(b)
	return hex.EncodeToString(b)
}

func newServer(host, program string, s *settings, data *dataFolder) *server {
	return &server{host: host, program: program, settings: s, data: data,
		links: &links{keep: linkKeep, byName: map[string]*ports{}}, fetch: newFetcher(fromGitHub),
		pages: newPageWatch(), pick: pickFolder, again: randomName(), session: randomName(),
		keys: map[string]time.Time{}, sockets: make(chan struct{}, maxWebSockets)}
}

// address is where a browser gets in, once: other users of this computer can read a program's arguments, and the key
// among them is used up by the time they do.
func (s *server) address() string {
	key := randomName()
	s.mutex.Lock()
	defer s.mutex.Unlock()
	s.keys[key] = time.Now().Add(keyLives)
	return "http://" + s.host + "/open?key=" + key
}

// A cookie knows no port, so its name does: two launchers may run on two folders.
func cookieName(host string) string { return "hailstone" + host[strings.LastIndexByte(host, ':')+1:] }

func (s *server) cookieName() string { return cookieName(s.host) }

func same(a, b string) bool { return subtle.ConstantTimeCompare([]byte(a), []byte(b)) == 1 }

func (s *server) letIn(w http.ResponseWriter, r *http.Request) {
	key := r.URL.Query().Get("key")
	s.mutex.Lock()
	until, known := s.keys[key]
	delete(s.keys, key)
	s.mutex.Unlock()
	if !known || time.Now().After(until) {
		if !s.isPage(r) { // a reload of an address that was used
			s.refuse(w)
			return
		}
	} else {
		http.SetCookie(w, &http.Cookie{Name: s.cookieName(), Value: s.session, Path: "/", HttpOnly: true,
			SameSite: http.SameSiteStrictMode})
	}
	// Not a redirect: a browser does not send a Strict cookie along with one that another program's link began.
	w.Header().Set("Content-Type", "text/html; charset=utf-8")
	io.WriteString(w, `<!DOCTYPE html><title>Hailstone</title><style>html{background:#111}</style><script>location.replace("/")</script>`)
}

func (s *server) isPage(r *http.Request) bool {
	cookie, err := r.Cookie(s.cookieName())
	return err == nil && same(cookie.Value, s.session)
}

func (s *server) refuse(w http.ResponseWriter) {
	http.Error(w, "Start Hailstone from its own program: it opens this page itself.", http.StatusForbidden)
}

func (s *server) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	h := w.Header()
	h.Set("Cross-Origin-Opener-Policy", "same-origin")
	h.Set("Cross-Origin-Embedder-Policy", "require-corp")
	h.Set("Cross-Origin-Resource-Policy", "same-origin")
	h.Set("X-Content-Type-Options", "nosniff")
	h.Set("X-Frame-Options", "DENY")
	h.Set("Referrer-Policy", "no-referrer")
	h.Set("Cache-Control", "no-store")
	// Another site's name can be pointed at this computer (DNS rebinding); its page would then be "the same origin".
	if r.Host != s.host {
		http.Error(w, "Unknown host name", http.StatusForbidden)
		return
	}
	switch r.URL.Path {
	case "/open":
		s.letIn(w, r)
		return
	case "/again":
		if !same(r.Header.Get("X-Hailstone-Again"), s.again) {
			s.refuse(w)
			return
		}
		if err := s.open(s.address()); err != nil {
			http.Error(w, err.Error(), http.StatusInternalServerError)
			return
		}
		s.pages.expect()
		w.WriteHeader(http.StatusNoContent)
		return
	}
	if !s.isPage(r) {
		s.refuse(w)
		return
	}
	switch r.URL.Path {
	case "/udp", "/alive":
		s.webSocket(w, r)
	case "/data", "/game", "/fetch", "/launcher", "/launcher/files", "/launcher/pick", "/launcher/game", "/launcher/update":
		// The cookie goes along with requests of any page on this computer, whatever its port. This header does not.
		if r.Header.Get(pageHeader) != "1" {
			http.Error(w, "Only Hailstone's page may ask", http.StatusForbidden)
			return
		}
		s.answer(w, r)
	default:
		s.file(w, r)
	}
}

func (s *server) webSocket(w http.ResponseWriter, r *http.Request) {
	if r.Header.Get("Origin") != "http://"+s.host {
		http.Error(w, "Another site", http.StatusForbidden)
		return
	}
	select {
	case s.sockets <- struct{}{}:
		defer func() { <-s.sockets }()
	default:
		http.Error(w, "Too many connections", http.StatusServiceUnavailable)
		return
	}
	ws, name := acceptWebSocket(w, r)
	if ws == nil {
		return
	}
	if r.URL.Path == "/udp" {
		s.links.serve(ws, name)
		return
	}
	s.pages.come(ws.conn)
	defer s.pages.go_(ws.conn)
	defer ws.conn.Close()
	ws.run(func([]byte) error { return nil })
}

func (s *server) answer(w http.ResponseWriter, r *http.Request) {
	post := r.Method == http.MethodPost
	switch p := r.URL.Path; {
	case p == "/data" && post:
		s.data.ServeHTTP(w, r)
	case p == "/game" && !post:
		serveGame(w, r, s.gameDir())
	case p == "/fetch" && !post:
		s.fetch.ServeHTTP(w, r)
	case p == "/launcher" && !post:
		s.tellState(w)
	case p == "/launcher/files" && !post:
		tell(w, listGame(s.gameDir()))
	case p == "/launcher/update" && !post:
		tell(w, s.updates.now())
	case p == "/launcher/update" && post:
		if s.pages.count() > 1 {
			http.Error(w, "Hailstone is open in another window or tab. Close it first.", http.StatusConflict)
			return
		}
		if err := s.updates.begin(); err != nil {
			http.Error(w, err.Error(), http.StatusConflict)
			return
		}
		tell(w, s.updates.now())
	case p == "/launcher/pick" && post:
		if !s.picking.TryLock() {
			http.Error(w, "The folder dialog is already open.", http.StatusConflict)
			return
		}
		defer s.picking.Unlock()
		dir, err := s.pick()
		if err != nil {
			http.Error(w, err.Error(), http.StatusNotImplemented)
		} else if dir == "" { // closed without a choice
			s.tellState(w)
		} else {
			s.takeGame(w, dir)
		}
	case p == "/launcher/game" && post:
		dir, err := io.ReadAll(http.MaxBytesReader(w, r.Body, 32768))
		if err != nil {
			http.Error(w, "too long", http.StatusBadRequest)
			return
		}
		s.takeGame(w, string(dir))
	default:
		http.Error(w, "Not like this", http.StatusMethodNotAllowed)
	}
}

func tell(w http.ResponseWriter, what any) {
	w.Header().Set("Content-Type", "application/json")
	json.NewEncoder(w).Encode(what)
}

func (s *server) tellState(w http.ResponseWriter) {
	s.mutex.Lock()
	s.game = "" // the page starts, or another folder was chosen: look again
	s.mutex.Unlock()
	tell(w, map[string]string{"game": s.gameDir(), "data": s.data.root.Name()})
}

// gameDir is the folder in the settings if it is one, "" otherwise. It is looked at once, not for every read: it has
// thousands of files.
func (s *server) gameDir() string {
	dir := s.settings.get("game_dir")
	s.mutex.Lock()
	defer s.mutex.Unlock()
	if dir != s.game {
		s.game = ""
		if dir != "" && isGameFolder(dir) {
			s.game = dir
		}
	}
	return s.game
}

func (s *server) takeGame(w http.ResponseWriter, dir string) {
	dir = strings.Trim(strings.TrimSpace(dir), `"`)
	if rest, home := strings.CutPrefix(dir, "~/"); home {
		if at, err := os.UserHomeDir(); err == nil {
			dir = filepath.Join(at, rest)
		}
	}
	why := ""
	if dir == "" {
		why = "No folder was given."
	} else if info, err := os.Stat(dir); !filepath.IsAbs(dir) || err != nil || !info.IsDir() {
		why = "There is no folder " + dir + " (its whole path is needed)."
	} else if !isGameFolder(dir) {
		why = "There are no EverQuest files (eqgame.exe, .s3d) in " + dir + "."
	}
	if why != "" {
		http.Error(w, why, http.StatusUnprocessableEntity)
		return
	}
	if err := s.settings.set("game_dir", filepath.Clean(dir)); err != nil {
		http.Error(w, "The folder could not be saved: "+err.Error(), http.StatusInternalServerError)
		return
	}
	s.tellState(w)
}

// Given here, not asked of the system: Windows has them in its registry, where other programs change them.
var fileTypes = map[string]string{".html": "text/html; charset=utf-8", ".js": "text/javascript", ".mjs": "text/javascript",
	".wasm": "application/wasm", ".data": "application/octet-stream", ".png": "image/png"}

func (s *server) file(w http.ResponseWriter, r *http.Request) {
	name := strings.TrimPrefix(r.URL.Path, "/")
	if name == "" {
		name = "index.html"
	}
	kind := fileTypes[path.Ext(name)]
	if r.Method != http.MethodGet && r.Method != http.MethodHead || kind == "" || !validPath(name) {
		http.NotFound(w, r)
		return
	}
	file, err := os.Open(filepath.Join(s.program, filepath.FromSlash(name)))
	if err != nil {
		http.NotFound(w, r)
		return
	}
	defer file.Close()
	info, err := file.Stat()
	if err != nil || info.IsDir() {
		http.NotFound(w, r)
		return
	}
	w.Header().Set("Content-Type", kind)
	if name == "index.html" { // web/hailstone.js asks for a launcher's folders only where there is one
		text, _ := io.ReadAll(file)
		w.Write(bytes.Replace(text, []byte(`<html `), []byte(`<html data-launcher `), 1))
		return
	}
	// Asked for again each time, and answered "not modified": the browser keeps the compiled program.
	w.Header().Set("Cache-Control", "no-cache")
	// By more than its time: a version put back is older than the one the browser keeps.
	w.Header().Set("ETag", fmt.Sprintf(`"%s-%x-%x"`, version, info.ModTime().UnixNano(), info.Size()))
	http.ServeContent(w, r, "", info.ModTime(), file)
}

// pageWatch says when no page is left, for the launcher to end.
type pageWatch struct {
	mutex sync.Mutex
	open  map[net.Conn]bool
	quiet *time.Timer
	done  chan struct{}
}

const firstPageWithin = 10 * time.Minute // a browser that asks its user things first

var nextPageWithin = 60 * time.Second // a reload, or a computer that slept

func newPageWatch() *pageWatch {
	p := &pageWatch{open: map[net.Conn]bool{}, done: make(chan struct{}, 1)}
	p.quiet = time.AfterFunc(firstPageWithin, p.end)
	return p
}

func (p *pageWatch) end() {
	p.mutex.Lock()
	defer p.mutex.Unlock()
	if len(p.open) == 0 {
		select {
		case p.done <- struct{}{}:
		default:
		}
	}
}

func (p *pageWatch) come(page net.Conn) {
	p.mutex.Lock()
	defer p.mutex.Unlock()
	p.open[page] = true
	p.quiet.Stop()
}

func (p *pageWatch) go_(page net.Conn) {
	p.mutex.Lock()
	defer p.mutex.Unlock()
	if delete(p.open, page); len(p.open) == 0 {
		p.quiet.Reset(nextPageWithin)
	}
}

// expect gives a page that is about to open its time.
func (p *pageWatch) expect() {
	p.mutex.Lock()
	defer p.mutex.Unlock()
	if len(p.open) == 0 {
		p.quiet.Reset(firstPageWithin)
	}
}

func (p *pageWatch) count() int {
	p.mutex.Lock()
	defer p.mutex.Unlock()
	return len(p.open)
}

// closeAll lets the next launcher have the port.
func (p *pageWatch) closeAll() {
	p.mutex.Lock()
	defer p.mutex.Unlock()
	for page := range p.open {
		page.Close()
	}
}
