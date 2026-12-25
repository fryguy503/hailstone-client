package main

// Looking for a newer release and fetching it (docs/web.md "Updates"). install.go puts it in place.

import (
	"context"
	"crypto/sha256"
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"time"
)

// The desktop client's feed (CMakeLists.txt HAILSTONE_UPDATE_FEED; a test holds them together).
const usualFeed = "https://github.com/projecthailstone/hailstone-client/releases/latest/download/hailstone-update.txt"

var updateKey string // the release key's public half: the linker's, from update-key.pub

// updateState is what the page shows.
type updateState struct {
	Version string `json:"version"` // the one that runs
	State   string `json:"state"`   // off, checking, current, behind, unknown, available, downloading, installing
	New     string `json:"new"`     // the release's
	Notes   string `json:"notes"`   // its page
	ByHand  string `json:"byHand"`  // why the launcher cannot install it itself, "" when it can
	Error   string `json:"error"`   // of the last try
	Done    int64  `json:"done"`
	Total   int64  `json:"total"`
}

type updater struct {
	key, platform string
	settings      *settings
	install       *installation
	client        *http.Client
	ready         chan string // a version is unpacked and tried: the launcher ends its page's service and installs it

	mutex sync.Mutex
	state updateState
	found *manifest
}

func newUpdater(version, key string, s *settings, in *installation) *updater {
	state := "checking" // from the first answer on: the page asks until there is another
	if key == "" || !versionText.MatchString(version) || s.get("update_check") == "0" {
		state = "off"
	}
	return &updater{key: key, platform: updatePlatform(), settings: s, install: in, client: &http.Client{},
		ready: make(chan string, 1), state: updateState{Version: version, State: state}}
}

func (u *updater) now() updateState {
	u.mutex.Lock()
	defer u.mutex.Unlock()
	return u.state
}

func (u *updater) change(f func(*updateState)) {
	u.mutex.Lock()
	defer u.mutex.Unlock()
	f(&u.state)
}

func (u *updater) feed() string {
	if feed := u.settings.get("update_feed"); feed != "" {
		return feed
	}
	return usualFeed
}

func (u *updater) check() {
	if u.now().State == "off" {
		return
	}
	m, err := u.look()
	u.mutex.Lock()
	defer u.mutex.Unlock()
	if err != nil {
		u.state.State = "unknown"
		if u.state.Error == "" { // why an update was taken back out says more
			u.state.Error = err.Error()
		}
		return
	}
	// A signed manifest older than one the same feed has shown: the feed went back (docs/updater.md).
	seen, of, _ := strings.Cut(u.settings.get("update_seen"), " ")
	if of == u.feed() && compareVersions(m.version, seen) < 0 {
		u.state.State, u.state.New = "behind", seen
		return
	}
	if of != u.feed() || seen != m.version {
		u.settings.set("update_seen", m.version+" "+u.feed()) // unsaved, only that defence is missing
	}
	if compareVersions(m.version, u.state.Version) <= 0 {
		u.state.State = "current"
		return
	}
	u.found = m
	u.state.State, u.state.New, u.state.Notes = "available", m.version, m.notes
	if m.pack == nil {
		u.state.ByHand = "It has no package for this system."
	} else if !u.install.writable() {
		u.state.ByHand = "Hailstone cannot change its own folder here."
	}
}

func (u *updater) look() (*manifest, error) {
	var text strings.Builder
	if err := u.get(u.feed(), manifestBytes, &text, nil); err != nil {
		return nil, err
	}
	return parseManifest(text.String(), u.key, u.platform)
}

// get stops at the limit, and after 30 s without a byte.
func (u *updater) get(address string, limit int64, to io.Writer, progress func(int64)) error {
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	silence := time.AfterFunc(fetchSilent, cancel)
	defer silence.Stop()
	request, err := http.NewRequestWithContext(ctx, http.MethodGet, address, nil)
	if err != nil {
		return err
	}
	request.Header.Set("User-Agent", "Hailstone/"+u.now().Version)
	answer, err := u.client.Do(request)
	if err != nil {
		var failed *url.Error
		if errors.As(err, &failed) { // without the address
			err = failed.Err
		}
		return err
	}
	defer answer.Body.Close()
	if answer.StatusCode != http.StatusOK {
		return errors.New("the server answered " + answer.Status)
	}
	buffer := make([]byte, 65536)
	for got := int64(0); ; {
		n, err := answer.Body.Read(buffer)
		silence.Reset(fetchSilent)
		if got += int64(n); got > limit {
			return errors.New("the file is larger than it should be")
		}
		if _, failed := to.Write(buffer[:n]); failed != nil {
			return failed
		}
		if progress != nil {
			progress(got)
		}
		if err == io.EOF {
			return nil
		}
		if err != nil {
			return err
		}
	}
}

// begin starts the update the page was shown, or looks again when that failed. An error: neither can be begun now.
func (u *updater) begin() error {
	u.mutex.Lock()
	defer u.mutex.Unlock()
	if u.state.State == "unknown" {
		u.state.State, u.state.Error = "checking", ""
		go u.check()
		return nil
	}
	if u.state.State != "available" || u.state.ByHand != "" {
		return errors.New("There is no update to install.")
	}
	u.state.State, u.state.Error, u.state.Done, u.state.Total = "downloading", "", 0, u.found.pack.size
	go func(m *manifest) {
		if err := u.prepare(m); err != nil {
			u.failed(err)
			return
		}
		u.change(func(s *updateState) { s.State = "installing" })
		u.ready <- m.version
	}(u.found)
	return nil
}

func (u *updater) failed(err error) {
	u.change(func(s *updateState) { s.State, s.Error = "available", err.Error() })
}

func (u *updater) prepare(m *manifest) error {
	feed, err := url.Parse(u.feed())
	if err != nil {
		return err
	}
	if err := u.install.clear(); err != nil {
		return err
	}
	archive := filepath.Join(u.install.work, "package.zip")
	file, err := os.Create(archive)
	if err != nil {
		return err
	}
	hash := sha256.New()
	err = u.get(feed.ResolveReference(&url.URL{Path: m.pack.file}).String(), m.pack.size, io.MultiWriter(file, hash), func(done int64) {
		u.change(func(s *updateState) { s.Done = done })
	})
	if err = errors.Join(err, file.Close()); err != nil {
		return fmt.Errorf("the download failed: %w", err)
	}
	if [sha256.Size]byte(hash.Sum(nil)) != m.pack.sha256 {
		return errors.New("the download is not the file the release names")
	}
	return u.install.unpack(archive, m.version)
}
