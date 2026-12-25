package main

import (
	"errors"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"syscall"
)

const startedApart = "HAILSTONE_LAUNCHER_APART"

// startedByFinder starts the launcher again on its own when it runs as an app. macOS gives an app that runs already a
// message, not a second start, and this one has no window to answer it with; so the app itself ends at once.
func startedByFinder(exe string) bool {
	if !strings.Contains(exe, ".app/Contents/MacOS/") || os.Getenv(startedApart) != "" {
		return false
	}
	c := exec.Command(exe, os.Args[1:]...)
	c.Env = append(os.Environ(), startedApart+"=1")
	c.SysProcAttr = &syscall.SysProcAttr{Setsid: true}
	return c.Start() == nil
}

func apart(c *exec.Cmd) { c.SysProcAttr = &syscall.SysProcAttr{Setpgid: true} }

func appBrowsers() (found [][]string) {
	home, _ := os.UserHomeDir()
	for _, name := range []string{"Google Chrome", "Microsoft Edge", "Brave Browser", "Chromium", "Vivaldi"} {
		for _, dir := range []string{"/Applications", filepath.Join(home, "Applications")} {
			app := filepath.Join(dir, name+".app")
			if _, err := os.Stat(app); err == nil {
				found = append(found, []string{"/usr/bin/open", "-na", app, "--args"})
			}
		}
	}
	return
}

func browserAt(path, address string) []string {
	if strings.HasSuffix(strings.TrimRight(path, "/"), ".app") {
		return []string{"/usr/bin/open", "-a", path, address}
	}
	return []string{path, address}
}

func defaultBrowser(address string) []string { return []string{"/usr/bin/open", address} }

func pickFolder() (string, error) {
	out, err := exec.Command("/usr/bin/osascript", "-e", "activate", "-e",
		`POSIX path of (choose folder with prompt "`+pickTitle+`")`).Output()
	var ended *exec.ExitError
	if errors.As(err, &ended) {
		if strings.Contains(string(ended.Stderr), "-128") {
			return "", nil // closed without a choice
		}
		return "", errors.New("The folder dialog did not open. Type the folder's path instead.")
	}
	return strings.TrimRight(string(out), "\n"), err
}

func showError(text string) {
	exec.Command("/usr/bin/osascript", "-e", "on run argv", "-e", "activate", "-e",
		`display alert "Hailstone" message (item 1 of argv) as critical`, "-e", "end run", text).Run()
}
