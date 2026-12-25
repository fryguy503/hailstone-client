package main

// Putting a new version in the old one's place, and taking it back out (docs/web.md "Updates").

import (
	"archive/zip"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"net/http"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"slices"
	"strings"
	"time"
)

const (
	unpackedBytes = 2 << 30
	startsWithin  = 30 * time.Second
	handedOver    = "HAILSTONE_LAUNCHER_HANDOVER"
)

// installation is the program's folder and the names in it. A package's names are those of a folder no one renamed.
type installation struct {
	root    string // holds the program, or the macOS app
	exe     string
	work    string // the update's own folder, on the same volume: every move is a rename
	program string // the page's files, in the package's names
	shipped string // the program's name in the package
	app     string // the macOS app, whatever it is called now; "" on other systems
	alone   bool   // an app outside its Hailstone folder: only the app is updated
}

func newInstallation(exe string) *installation {
	dir := filepath.Dir(exe)
	if contents := filepath.Dir(dir); filepath.Base(dir) == "MacOS" && filepath.Base(contents) == "Contents" {
		root := filepath.Dir(filepath.Dir(contents))
		return &installation{root: root, exe: exe, app: filepath.Dir(contents), work: filepath.Join(contents, "launcher.update"),
			program: "Hailstone.app/Contents/Resources/program", shipped: "Hailstone.app/Contents/MacOS/Hailstone",
			alone: !isFile(filepath.Join(root, "ui", "modern", "ui.ini"))}
	}
	shipped := "Hailstone"
	if runtime.GOOS == "windows" {
		shipped += ".exe"
	}
	return &installation{root: dir, exe: exe, work: filepath.Join(dir, "launcher.update"), program: "program", shipped: shipped}
}

// place is where a package's file goes, "" for one this installation does not have.
func (in *installation) place(name string) string {
	if name == in.shipped {
		return in.exe
	}
	if rest, inApp := strings.CutPrefix(name, "Hailstone.app/"); inApp && in.app != "" {
		return filepath.Join(in.app, filepath.FromSlash(rest))
	}
	if in.alone {
		return ""
	}
	return filepath.Join(in.root, filepath.FromSlash(name))
}

func (in *installation) writable() bool {
	return writable(filepath.Dir(in.work)) && writable(filepath.Dir(in.exe)) && writable(filepath.Dir(in.place(in.list()))) &&
		(in.alone || writable(in.root))
}

// list is the package's list of its own files, so that the next version's can tell which are gone.
func (in *installation) list() string { return in.program + "/files.txt" }

func (in *installation) journal() string { return filepath.Join(in.work, "journal.json") }
func (in *installation) unpacked(n string) string {
	return filepath.Join(in.work, "new", filepath.FromSlash(n))
}
func (in *installation) previous(n string) string {
	return filepath.Join(in.work, "previous", filepath.FromSlash(n))
}
func (in *installation) interrupted() bool { return isFile(in.journal()) }

func (in *installation) clear() error {
	if in.interrupted() {
		return errors.New("an earlier update is not finished: start Hailstone again")
	}
	return errors.Join(os.RemoveAll(in.work), os.MkdirAll(in.work, 0o755))
}

func readList(path string) ([]string, error) {
	text, err := os.ReadFile(path)
	if err != nil {
		return nil, err
	}
	names := strings.Split(strings.TrimSuffix(string(text), "\n"), "\n")
	for _, name := range names {
		if !safeName(name) {
			return nil, fmt.Errorf("%s names no file of the folder: %q", path, name)
		}
	}
	return names, nil
}

func safeName(name string) bool {
	return fs.ValidPath(name) && name != "." && filepath.IsLocal(filepath.FromSlash(name)) && !strings.ContainsAny(name, "\\:\x00\r\n")
}

// unpack writes the package beside the installation and runs its program once, which only says its version: one for
// another system, or a broken one, never replaces a program that works.
func (in *installation) unpack(archive, version string) error {
	z, err := zip.OpenReader(archive)
	if err != nil {
		return err
	}
	defer z.Close()
	var names []string
	left := int64(unpackedBytes)
	for _, entry := range z.File {
		_, name, _ := strings.Cut(entry.Name, "/") // the package's one top folder
		if !safeName(name) || !entry.Mode().IsRegular() {
			return fmt.Errorf("the package has a file that is not one: %q", entry.Name)
		}
		if in.place(name) == "" {
			continue
		}
		if err := writeEntry(entry, in.unpacked(name), &left); err != nil {
			return err
		}
		names = append(names, name)
	}
	listed, err := readList(in.unpacked(in.list()))
	if err != nil {
		return err
	}
	listed = slices.DeleteFunc(listed, func(name string) bool { return in.place(name) == "" })
	slices.Sort(listed)
	slices.Sort(names)
	if !slices.Equal(listed, names) || !slices.Contains(names, in.shipped) || !slices.Contains(names, in.program+"/index.html") {
		return errors.New("the package is not whole")
	}
	ctx, cancel := context.WithTimeout(context.Background(), startsWithin)
	defer cancel()
	said, err := exec.CommandContext(ctx, in.unpacked(in.shipped), "--version").Output()
	if err != nil {
		return fmt.Errorf("the new version does not start on this computer: %w", err)
	}
	if got := strings.TrimSpace(string(said)); got != version {
		return fmt.Errorf("the package has version %q, not %s", got, version)
	}
	return nil
}

func writeEntry(entry *zip.File, to string, left *int64) error {
	if err := os.MkdirAll(filepath.Dir(to), 0o755); err != nil {
		return err
	}
	from, err := entry.Open()
	if err != nil {
		return err
	}
	defer from.Close()
	mode := fs.FileMode(0o644)
	if entry.Mode()&0o100 != 0 {
		mode = 0o755
	}
	file, err := os.OpenFile(to, os.O_WRONLY|os.O_CREATE|os.O_EXCL, mode) // twice the same name: refused
	if err != nil {
		return err
	}
	n, err := io.Copy(file, io.LimitReader(from, *left+1))
	if *left -= n; *left < 0 {
		err = errors.New("the package is too large")
	}
	return errors.Join(err, file.Sync(), file.Close())
}

// A move of the install. The whole plan is on the disk before the first of them, so any cut leaves it to undo.
type move struct {
	Name string `json:"name"`
	Had  bool   `json:"had"` // a file was there
	Gone bool   `json:"gone"`
}

type journal struct {
	Version string `json:"version"`
	Moves   []move `json:"moves"`
}

// swap puts the unpacked version in place. The program itself is last: until then the old one starts, and undoes the rest.
func (in *installation) swap(version string) error {
	names, err := readList(in.unpacked(in.list()))
	if err != nil {
		return err
	}
	old, err := readList(in.place(in.list()))
	if err != nil && !errors.Is(err, fs.ErrNotExist) {
		return err
	}
	plan := journal{Version: version}
	add := func(name string, gone bool) error {
		at := in.place(name)
		if at == "" {
			return nil
		}
		info, err := os.Stat(at)
		if err == nil && !info.Mode().IsRegular() {
			return errors.New("a folder is where the update has a file: " + at)
		}
		if err != nil && !errors.Is(err, fs.ErrNotExist) {
			return err
		}
		if had := err == nil; had || !gone {
			plan.Moves = append(plan.Moves, move{Name: name, Had: had, Gone: gone})
		}
		return nil
	}
	for _, name := range old {
		// Under another case it may be the same file still.
		same := slices.ContainsFunc(names, func(new string) bool {
			return new == name || strings.EqualFold(new, name) && sameFile(in.place(new), in.place(name))
		})
		if !same && name != in.shipped {
			if err := add(name, true); err != nil {
				return err
			}
		}
	}
	names = append(slices.DeleteFunc(names, func(name string) bool { return name == in.shipped }), in.shipped)
	for _, name := range names {
		if err := add(name, false); err != nil {
			return err
		}
	}
	text, _ := json.Marshal(plan)
	if err := writeWhole(in.journal(), text); err != nil {
		return err
	}
	for _, m := range plan.Moves {
		if err := in.do(m); err != nil {
			return errors.Join(err, in.undo())
		}
	}
	return nil
}

func sameFile(a, b string) bool {
	x, err := os.Stat(a)
	y, wrong := os.Stat(b)
	return err == nil && wrong == nil && os.SameFile(x, y)
}

func writeWhole(path string, text []byte) error {
	file, err := os.Create(path + ".new")
	if err != nil {
		return err
	}
	_, err = file.Write(text)
	if err := errors.Join(err, file.Sync(), file.Close()); err != nil {
		return err
	}
	return os.Rename(path+".new", path)
}

func (in *installation) do(m move) error {
	at, kept := in.place(m.Name), in.previous(m.Name)
	if m.Had {
		if err := os.MkdirAll(filepath.Dir(kept), 0o755); err != nil {
			return err
		}
		// With a second name for the old file its own is never without one. Windows does not replace a program that runs.
		if m.Gone || runtime.GOOS == "windows" || os.Link(at, kept) != nil {
			if err := os.Rename(at, kept); err != nil {
				return err
			}
		}
	}
	if m.Gone {
		return nil
	}
	if err := os.MkdirAll(filepath.Dir(at), 0o755); err != nil {
		return err
	}
	return os.Rename(in.unpacked(m.Name), at)
}

func (in *installation) undo() error {
	text, err := os.ReadFile(in.journal())
	if err != nil {
		return err
	}
	var plan journal
	if err := json.Unmarshal(text, &plan); err != nil {
		return err
	}
	for _, m := range slices.Backward(plan.Moves) {
		at := in.place(m.Name)
		if !safeName(m.Name) || at == "" {
			continue
		}
		if !m.Had {
			if e := os.Remove(at); e != nil && !errors.Is(e, fs.ErrNotExist) {
				err = errors.Join(err, e)
			}
		} else if kept := in.previous(m.Name); isFile(kept) {
			if runtime.GOOS == "windows" && isFile(at) { // it may run
				os.MkdirAll(filepath.Join(in.work, "refused"), 0o755)
				os.Rename(at, filepath.Join(in.work, "refused", fmt.Sprint(time.Now().UnixNano())))
			}
			err = errors.Join(err, os.Rename(kept, at))
		}
	}
	if err != nil {
		return fmt.Errorf("the old version could not be put back whole (its files are in %s): %w", in.work, err)
	}
	return os.Remove(in.journal())
}

// tidy ends what an earlier run left: an install that was cut off is undone, unless this program is the new one, which
// went in last.
func (in *installation) tidy(version string) error {
	if text, err := os.ReadFile(in.journal()); err == nil {
		var plan journal
		if json.Unmarshal(text, &plan) != nil || plan.Version != version {
			if err := in.undo(); err != nil {
				return err
			}
		}
	}
	in.finish()
	return nil
}

func (in *installation) finish() {
	os.Remove(in.journal())
	os.RemoveAll(in.work) // Windows keeps the program that still runs; the next start removes it
}

// handover is what a launcher gives the one that follows it: the page stays the same page.
type handover struct {
	Host    string `json:"host"`
	Session string `json:"session"`
	Error   string `json:"error"` // for the page: why the version is still the old one
}

func takeHandover() *handover {
	text := os.Getenv(handedOver)
	os.Unsetenv(handedOver) // not for the browser
	h := &handover{}
	if text == "" || json.Unmarshal([]byte(text), h) != nil {
		return nil
	}
	return h
}

// follow starts the program that is in place now, and waits until it serves. Where, it says in launcher.run, which other
// users of the computer cannot write: whoever else took the port gets no cookie and is not taken for it.
func (in *installation) follow(h handover, version, runFile string) error {
	if err := os.Remove(runFile); err != nil && !errors.Is(err, fs.ErrNotExist) {
		return err
	}
	text, _ := json.Marshal(h)
	c := exec.Command(in.exe, os.Args[1:]...)
	c.Env = append(os.Environ(), handedOver+"="+string(text))
	apart(c)
	if err := c.Start(); err != nil {
		return err
	}
	ended := make(chan error, 1)
	go func() { ended <- c.Wait() }()
	client := http.Client{Timeout: 2 * time.Second, Transport: &http.Transport{DisableKeepAlives: true}}
	for late := time.After(startsWithin); ; {
		run, _ := os.ReadFile(runFile)
		if host, _, whole := strings.Cut(string(run), " "); whole && strings.HasPrefix(host, "127.0.0.1:") {
			request, _ := http.NewRequest(http.MethodGet, "http://"+host+"/launcher/update", nil)
			request.AddCookie(&http.Cookie{Name: cookieName(host), Value: h.Session})
			request.Header.Set(pageHeader, "1")
			if answer, err := client.Do(request); err == nil {
				var state updateState
				err = json.NewDecoder(answer.Body).Decode(&state)
				answer.Body.Close()
				if err == nil && state.Version == version {
					return nil
				}
			}
		}
		select {
		case err := <-ended:
			return fmt.Errorf("it ended at once (%v)", err)
		case <-late:
			c.Process.Kill()
			<-ended
			return errors.New("it did not answer")
		case <-time.After(100 * time.Millisecond):
		}
	}
}
