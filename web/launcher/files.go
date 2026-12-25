package main

// The two folders the page may use: Hailstone's own, which the client writes, and the game's, which it only reads.

import (
	"errors"
	"fmt"
	"io"
	"io/fs"
	"net/http"
	"net/url"
	"os"
	"path"
	"path/filepath"
	"runtime"
	"slices"
	"strconv"
	"strings"
	"syscall"
)

const maxPiece = 64 << 20 // of one read or write; the client asks for less (src/platform/web/launcher_folder.cpp)

// dataFolder answers POST /data?op=. The answer is always 200, with the error's name in X-Hailstone-Error ("" for none).
type dataFolder struct {
	root *os.Root
	own  []string // names in the folder that are the launcher's: the page reads them, and never changes them
}

func openDataFolder(dir string, own []string) (*dataFolder, error) {
	root, err := os.OpenRoot(dir)
	if err != nil {
		return nil, err
	}
	return &dataFolder{root: root, own: own}, nil
}

var (
	errInvalid    = errors.New("invalid")
	errNotAllowed = errors.New("not allowed")
)

func errorName(err error) string {
	var number syscall.Errno
	errors.As(err, &number)
	windows := runtime.GOOS == "windows"
	switch {
	case err == nil:
		return ""
	case errors.Is(err, errInvalid):
		return "EINVAL"
	case errors.Is(err, errNotAllowed):
		return "EPERM"
	case number == syscall.ENOTEMPTY || windows && number == 145:
		return "ENOTEMPTY"
	case number == syscall.ENOSPC || windows && number == 112:
		return "ENOSPC"
	case number == syscall.ENOTDIR || windows && number == 267:
		return "ENOTDIR"
	case number == syscall.EISDIR:
		return "EISDIR"
	case errors.Is(err, fs.ErrNotExist):
		return "ENOENT"
	case errors.Is(err, fs.ErrExist):
		return "EEXIST"
	case errors.Is(err, fs.ErrPermission):
		return "EACCES"
	}
	return "EIO"
}

func validPath(name string) bool {
	if !fs.ValidPath(name) || strings.ContainsRune(name, 0) {
		return false
	}
	// A backslash is another separator there, and a colon names a drive or a file's second stream.
	return runtime.GOOS != "windows" || !strings.ContainsAny(name, `\:`)
}

// Something a system or its player would run from the folder. The client has no business making these at its top.
var programs = []string{".exe", ".dll", ".com", ".scr", ".bat", ".cmd", ".ps1", ".vbs", ".js", ".lnk", ".url", ".msi", ".local",
	".manifest", ".app", ".command", ".desktop", ".sh"}

// mayChange keeps the launcher and the page's own program out of the page's reach. The names are compared as files:
// a system may know one by several (its case, a short name).
func (d *dataFolder) mayChange(name string) error {
	if name == "." {
		return errNotAllowed
	}
	first, rest, _ := strings.Cut(name, "/")
	if rest == "" && slices.Contains(programs, strings.ToLower(path.Ext(strings.TrimRight(first, ". ")))) {
		return errNotAllowed
	}
	for _, own := range d.own {
		if strings.EqualFold(first, own) {
			return errNotAllowed
		}
	}
	info, err := d.root.Stat(first)
	if err != nil {
		return nil // not there: nothing of ours. What is wrong with it the operation itself says.
	}
	for _, own := range d.own {
		if it, err := d.root.Stat(own); err == nil && os.SameFile(info, it) {
			return errNotAllowed
		}
	}
	return nil
}

func describe(info fs.FileInfo) (string, bool) {
	switch {
	case info.IsDir():
		return fmt.Sprintf("d\t0\t%d", info.ModTime().UnixMilli()), true
	case info.Mode().IsRegular():
		return fmt.Sprintf("f\t%d\t%d", info.Size(), info.ModTime().UnixMilli()), true
	}
	return "", false
}

func number(q url.Values, name string) (int64, error) {
	n, err := strconv.ParseInt(q.Get(name), 10, 64)
	if err != nil || n < 0 {
		return 0, errInvalid
	}
	return n, nil
}

func (d *dataFolder) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	var answer []byte
	var err error
	body, err := io.ReadAll(http.MaxBytesReader(w, r.Body, maxPiece))
	if err == nil {
		answer, err = d.do(r.URL.Query(), body)
	}
	name := errorName(err)
	if name == "ENOTDIR" { // what Windows says of a folder that is not there, too
		if _, missing := d.root.Stat(filepath.Dir(filepath.FromSlash(r.URL.Query().Get("path")))); errors.Is(missing, fs.ErrNotExist) {
			name = "ENOENT"
		}
	}
	w.Header().Set("Content-Type", "application/octet-stream")
	w.Header().Set("Content-Length", strconv.Itoa(len(answer)))
	w.Header().Set("X-Hailstone-Error", name)
	w.Write(answer)
}

func (d *dataFolder) do(q url.Values, body []byte) ([]byte, error) {
	name := q.Get("path")
	if !validPath(name) {
		return nil, errInvalid
	}
	local := filepath.FromSlash(name)
	op := q.Get("op")
	switch op {
	case "stat":
		info, err := d.root.Stat(local)
		if err != nil {
			return nil, err
		}
		line, usable := describe(info)
		if !usable {
			return nil, fs.ErrNotExist
		}
		return []byte(line), nil
	case "list":
		return d.list(local)
	case "read":
		return d.read(local, q)
	}

	if err := d.mayChange(name); err != nil {
		return nil, err
	}
	switch op {
	case "create", "mkdir":
		mode, err := strconv.ParseUint(q.Get("mode"), 8, 32)
		if err != nil {
			return nil, errInvalid
		}
		if op == "mkdir" {
			return nil, d.root.Mkdir(local, fs.FileMode(mode&0o777|0o700))
		}
		file, err := d.root.OpenFile(local, os.O_RDWR|os.O_CREATE|os.O_EXCL, fs.FileMode(mode&0o666|0o600))
		if err != nil {
			return nil, err
		}
		return nil, file.Close()
	case "write", "resize", "sync":
		file, err := d.root.OpenFile(local, os.O_WRONLY, 0)
		if err != nil {
			return nil, err
		}
		switch op {
		case "write":
			var at int64
			if at, err = number(q, "at"); err == nil {
				_, err = file.WriteAt(body, at)
			}
		case "resize":
			var size int64
			if size, err = number(q, "size"); err == nil {
				err = file.Truncate(size)
			}
		case "sync":
			err = file.Sync()
		}
		return nil, errors.Join(err, file.Close())
	case "remove":
		return nil, d.root.Remove(local)
	case "rename":
		to := q.Get("to")
		if !validPath(to) {
			return nil, errInvalid
		}
		if err := d.mayChange(to); err != nil {
			return nil, err
		}
		return nil, d.root.Rename(local, filepath.FromSlash(to))
	}
	return nil, errInvalid
}

func (d *dataFolder) list(name string) ([]byte, error) {
	dir, err := d.root.Open(name)
	if err != nil {
		return nil, err
	}
	defer dir.Close()
	entries, err := dir.ReadDir(-1)
	if err != nil {
		return nil, err
	}
	var out strings.Builder
	for _, entry := range entries {
		if !validPath(entry.Name()) || strings.ContainsAny(entry.Name(), "\n\t") {
			continue
		}
		info, err := entry.Info() // the listing's own on Windows, where asking for each file is slow
		if err == nil && !info.IsDir() && !info.Mode().IsRegular() {
			info, err = d.root.Stat(filepath.Join(name, entry.Name())) // what a link points to, inside the folder
		}
		if err != nil {
			continue
		}
		if line, usable := describe(info); usable {
			fmt.Fprintf(&out, "%s\t%s\n", line, entry.Name())
		}
	}
	return []byte(out.String()), nil
}

func (d *dataFolder) read(name string, q url.Values) ([]byte, error) {
	at, err := number(q, "at")
	if err != nil {
		return nil, err
	}
	size, err := number(q, "size")
	if err != nil || size > maxPiece {
		return nil, errInvalid
	}
	file, err := d.root.Open(name)
	if err != nil {
		return nil, err
	}
	defer file.Close()
	info, err := file.Stat()
	if err != nil {
		return nil, err
	}
	if info.IsDir() {
		return nil, syscall.EISDIR
	}
	piece := make([]byte, max(0, min(size, info.Size()-at)))
	n, err := file.ReadAt(piece, at)
	if err == io.EOF {
		err = nil
	}
	return piece[:n], err
}

// isGameFolder: it has the game's program or its archives. The page may name a folder to read only when it has.
func isGameFolder(dir string) bool {
	entries, err := os.ReadDir(dir)
	return err == nil && slices.ContainsFunc(entries, func(e os.DirEntry) bool {
		name := strings.ToLower(e.Name())
		return name == "eqgame.exe" || strings.HasSuffix(name, ".s3d")
	})
}

type gameFile struct {
	Path string `json:"path"`
	Size int64  `json:"size"`
}

// listGame has every file under the folder. Links are followed: players put parts of the game on other disks.
func listGame(dir string) []gameFile {
	files := []gameFile{}
	var walk func(rel string, above []fs.FileInfo)
	walk = func(rel string, above []fs.FileInfo) {
		full := filepath.Join(dir, filepath.FromSlash(rel))
		here, err := os.Stat(full)
		if err != nil || slices.ContainsFunc(above, func(a fs.FileInfo) bool { return os.SameFile(a, here) }) {
			return // a link back up
		}
		above = append(above, here)
		entries, _ := os.ReadDir(full)
		for _, entry := range entries {
			child := path.Join(rel, entry.Name())
			info, err := os.Stat(filepath.Join(full, entry.Name()))
			switch {
			case err != nil || !validPath(child):
			case info.IsDir():
				walk(child, slices.Clip(above))
			case info.Mode().IsRegular():
				files = append(files, gameFile{child, info.Size()})
			}
		}
	}
	walk("", nil)
	return files
}

// serveGame answers GET /game?path=, a whole file or the Range asked for.
func serveGame(w http.ResponseWriter, r *http.Request, dir string) {
	name := r.URL.Query().Get("path")
	if dir == "" || !validPath(name) {
		http.NotFound(w, r)
		return
	}
	file, err := os.Open(filepath.Join(dir, filepath.FromSlash(name)))
	if err != nil {
		http.NotFound(w, r)
		return
	}
	defer file.Close()
	info, err := file.Stat()
	if err != nil || !info.Mode().IsRegular() {
		http.NotFound(w, r)
		return
	}
	w.Header().Set("Content-Type", "application/octet-stream")
	http.ServeContent(w, r, "", info.ModTime(), file)
}
