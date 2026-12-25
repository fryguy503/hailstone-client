package main

import (
	"errors"
	"io/fs"
	"os"
	"strings"
	"sync"
)

// settings are launcher.ini: "name=value" lines. Lines it does not know stay.
type settings struct {
	path  string
	mutex sync.Mutex
	lines []string
}

const newSettings = `# Hailstone's launcher (docs/web.md "The launcher").
# browser=auto takes an installed Chrome, Edge, Brave or Chromium and opens a window of its own.
# browser=default takes the system's default browser. A browser's full path works too.
browser=auto
# update_check=0 looks for no new version at the start.
update_check=1
`

func openSettings(path string) (*settings, error) {
	text, err := os.ReadFile(path)
	if errors.Is(err, fs.ErrNotExist) {
		text = []byte(newSettings)
		err = os.WriteFile(path, text, 0o600)
	}
	if err != nil {
		return nil, err
	}
	clean := strings.TrimRight(strings.ReplaceAll(strings.TrimPrefix(string(text), "\ufeff"), "\r\n", "\n"), "\n")
	return &settings{path: path, lines: strings.Split(clean, "\n")}, nil
}

func (s *settings) find(name string) (int, string) {
	for i, line := range s.lines {
		if key, value, ok := strings.Cut(line, "="); ok && strings.TrimSpace(key) == name {
			return i, strings.TrimSpace(value)
		}
	}
	return -1, ""
}

func (s *settings) get(name string) string {
	s.mutex.Lock()
	defer s.mutex.Unlock()
	_, value := s.find(name)
	return value
}

func (s *settings) set(name, value string) error {
	if strings.ContainsAny(value, "\r\n") {
		return errors.New("a line break in the value")
	}
	s.mutex.Lock()
	defer s.mutex.Unlock()
	line := name + "=" + value
	if at, _ := s.find(name); at >= 0 {
		s.lines[at] = line
	} else {
		s.lines = append(s.lines, line)
	}
	temporary := s.path + ".new"
	if err := os.WriteFile(temporary, []byte(strings.Join(s.lines, "\n")+"\n"), 0o600); err != nil {
		return err
	}
	return os.Rename(temporary, s.path)
}
