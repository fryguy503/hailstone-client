package main

// GET /fetch?url=: an add-on's file from GitHub, for the page (docs/web.md "Downloads"; web/serve.py does the same).

import (
	"context"
	"errors"
	"io"
	"net/http"
	"net/url"
	"regexp"
	"slices"
	"strconv"
	"strings"
	"time"
)

// The hosts of addon_download_allowed (src/core/addon_source.cpp), and nothing else. A test holds them together.
var fetchHosts = []string{
	"github.com",
	"raw.githubusercontent.com",
	"codeload.github.com",
	"objects.githubusercontent.com",
	"release-assets.githubusercontent.com",
}

const (
	fetchBytes  = 1 << 30
	fetchSilent = 30 * time.Second // without a byte
)

type fetcher struct {
	places chan struct{}
	allows func(string) bool
	client *http.Client
}

// No port, no user name and nothing a second parser could read another host from.
var plainAddress = regexp.MustCompile(`^https://([A-Za-z0-9.-]+)/[!-~]*$`)

func fromGitHub(address string) bool {
	m := plainAddress.FindStringSubmatch(address)
	return m != nil && slices.Contains(fetchHosts, strings.ToLower(m[1]))
}

func newFetcher(allows func(string) bool) *fetcher {
	transport := http.DefaultTransport.(*http.Transport).Clone()
	transport.DisableCompression = true
	return &fetcher{places: make(chan struct{}, 8), allows: allows, client: &http.Client{
		Transport: transport,
		CheckRedirect: func(next *http.Request, before []*http.Request) error {
			if len(before) >= 10 {
				return errors.New("too many redirects")
			}
			if !allows(next.URL.String()) {
				return errors.New("the download was sent to an address it may not come from")
			}
			return nil
		},
	}}
}

func fetchAnswer(w http.ResponseWriter, code, status int, address, length string) {
	w.Header().Set("X-Hailstone-Status", strconv.Itoa(status))
	w.Header().Set("X-Hailstone-Url", address)
	w.Header().Set("Content-Type", "application/octet-stream")
	if length != "" {
		w.Header().Set("Content-Length", length)
	}
	w.WriteHeader(code)
}

func (f *fetcher) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	refuse := func(why string) {
		fetchAnswer(w, http.StatusBadGateway, 0, "", "")
		io.WriteString(w, why)
	}
	select {
	case f.places <- struct{}{}:
		defer func() { <-f.places }()
	default:
		refuse("the launcher has too many downloads under way")
		return
	}
	address := r.URL.Query().Get("url")
	if !f.allows(address) {
		refuse("the launcher fetches from GitHub alone")
		return
	}
	ctx, cancel := context.WithCancel(r.Context())
	defer cancel()
	silence := time.AfterFunc(fetchSilent, cancel)
	defer silence.Stop()
	request, err := http.NewRequestWithContext(ctx, http.MethodGet, address, nil)
	if err != nil {
		refuse(err.Error())
		return
	}
	request.Header.Set("User-Agent", "Hailstone")
	answer, err := f.client.Do(request)
	if err != nil {
		var failed *url.Error
		if errors.As(err, &failed) {
			err = failed.Err
		}
		refuse("the launcher cannot fetch it: " + err.Error())
		return
	}
	defer answer.Body.Close()
	if answer.StatusCode != http.StatusOK {
		fetchAnswer(w, http.StatusBadGateway, answer.StatusCode, "", "0")
		return
	}
	if answer.ContentLength > fetchBytes {
		refuse("the file is too large")
		return
	}
	length := ""
	if answer.ContentLength >= 0 {
		length = strconv.FormatInt(answer.ContentLength, 10)
	}
	fetchAnswer(w, http.StatusOK, http.StatusOK, answer.Request.URL.String(), length)
	buffer := make([]byte, 65536)
	for sent := 0; ; {
		n, err := answer.Body.Read(buffer)
		silence.Reset(fetchSilent)
		if sent += n; sent > fetchBytes {
			panic(http.ErrAbortHandler)
		}
		if _, gone := w.Write(buffer[:n]); gone != nil {
			return
		}
		if err == io.EOF {
			return
		}
		if err != nil {
			panic(http.ErrAbortHandler) // cut short for the page too, never a short file that looks whole
		}
	}
}
