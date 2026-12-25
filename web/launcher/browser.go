package main

import (
	"errors"
	"os"
	"os/exec"
)

const pickTitle = "Choose your EverQuest folder"

// openBrowser shows the address in the browser the settings name. A Chromium one gets a window without tabs and an
// address bar (--app); it is also the kind the client is tested in.
func openBrowser(which, address string) error {
	switch which {
	case "", "auto":
		for _, command := range appBrowsers() {
			if start(append(command, "--app="+address)...) == nil {
				return nil
			}
		}
	case "default":
	default:
		if _, err := os.Stat(which); err != nil {
			return errors.New("The browser that launcher.ini names is not there: " + which)
		}
		return start(browserAt(which, address)...)
	}
	if err := start(defaultBrowser(address)...); err != nil {
		return errors.New("No browser could be opened. Install Chrome or Edge, or name yours in launcher.ini (browser=).")
	}
	return nil
}

// start runs a program that goes on by itself.
func start(command ...string) error {
	c := exec.Command(command[0], command[1:]...)
	apart(c)
	if err := c.Start(); err != nil {
		return err
	}
	go c.Wait()
	return nil
}
