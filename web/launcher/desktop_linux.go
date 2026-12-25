package main

import (
	"errors"
	"os"
	"os/exec"
	"strings"
	"syscall"
)

func startedByFinder(string) bool { return false }

// apart: Ctrl+C in the launcher's terminal does not reach the browser.
func apart(c *exec.Cmd) { c.SysProcAttr = &syscall.SysProcAttr{Setpgid: true} }

func appBrowsers() (found [][]string) {
	for _, name := range []string{"google-chrome-stable", "google-chrome", "microsoft-edge-stable", "microsoft-edge",
		"brave-browser", "brave", "chromium", "chromium-browser", "vivaldi-stable"} {
		if path, err := exec.LookPath(name); err == nil {
			found = append(found, []string{path})
		}
	}
	return
}

func browserAt(path, address string) []string { return []string{path, address} }

func defaultBrowser(address string) []string { return []string{"xdg-open", address} }

// dialogPrograms: the desktop's own first.
func dialogPrograms() []string {
	if strings.Contains(strings.ToUpper(os.Getenv("XDG_CURRENT_DESKTOP")), "KDE") {
		return []string{"kdialog", "zenity"}
	}
	return []string{"zenity", "kdialog"}
}

func pickFolder() (string, error) {
	home, _ := os.UserHomeDir()
	for _, name := range dialogPrograms() {
		path, err := exec.LookPath(name)
		if err != nil {
			continue
		}
		command := exec.Command(path, "--file-selection", "--directory", "--title="+pickTitle)
		if name == "kdialog" {
			command = exec.Command(path, "--title", pickTitle, "--getexistingdirectory", home)
		}
		out, err := command.Output()
		var ended *exec.ExitError
		if errors.As(err, &ended) && ended.ExitCode() == 1 {
			return "", nil // closed without a choice
		}
		if err == nil {
			return strings.TrimRight(string(out), "\n"), nil
		}
	}
	return "", errors.New("This desktop has no folder dialog (zenity or kdialog). Type the folder's path instead.")
}

func showError(text string) {
	for _, name := range dialogPrograms() {
		if path, err := exec.LookPath(name); err == nil && os.Getenv("DISPLAY")+os.Getenv("WAYLAND_DISPLAY") != "" {
			if name == "kdialog" {
				exec.Command(path, "--title", "Hailstone", "--error", text).Run()
			} else {
				exec.Command(path, "--error", "--no-markup", "--title=Hailstone", "--text="+text).Run()
			}
			return
		}
	}
}
