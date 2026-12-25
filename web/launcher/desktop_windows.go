package main

import (
	"errors"
	"os"
	"os/exec"
	"path/filepath"
	"syscall"
	"unsafe"
)

func startedByFinder(string) bool { return false }

func apart(*exec.Cmd) {}

func appBrowsers() (found [][]string) {
	for _, name := range []string{`Google\Chrome\Application\chrome.exe`, `Microsoft\Edge\Application\msedge.exe`,
		`BraveSoftware\Brave-Browser\Application\brave.exe`, `Chromium\Application\chrome.exe`,
		`Vivaldi\Application\vivaldi.exe`} {
		for _, dir := range []string{"ProgramFiles", "ProgramFiles(x86)", "LocalAppData"} {
			if at := os.Getenv(dir); at != "" && isFile(filepath.Join(at, name)) {
				found = append(found, []string{filepath.Join(at, name)})
			}
		}
	}
	return
}

func browserAt(path, address string) []string { return []string{path, address} }

// system is a file of Windows itself, never one of the same name beside the launcher.
func system(name string) string { return filepath.Join(os.Getenv("SystemRoot"), "System32", name) }

func defaultBrowser(address string) []string {
	return []string{system("rundll32.exe"), "url.dll,FileProtocolHandler", address}
}

func pickFolder() (string, error) {
	c := exec.Command(system(`WindowsPowerShell\v1.0\powershell.exe`), "-NoProfile", "-STA", "-Command", `
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms
[Console]::OutputEncoding = New-Object System.Text.UTF8Encoding $false
$owner = New-Object System.Windows.Forms.Form -Property @{TopMost = $true}
$dialog = New-Object System.Windows.Forms.FolderBrowserDialog
$dialog.Description = '`+pickTitle+`'
if ($dialog.ShowDialog($owner) -eq 'OK') { [Console]::Write($dialog.SelectedPath) }`)
	c.SysProcAttr = &syscall.SysProcAttr{HideWindow: true}
	out, err := c.Output()
	if err != nil {
		return "", errors.New("The folder dialog did not open. Type the folder's path instead.")
	}
	return string(out), nil
}

func showError(text string) {
	title, _ := syscall.UTF16PtrFromString("Hailstone")
	message, err := syscall.UTF16PtrFromString(text)
	if err != nil {
		return
	}
	const iconError = 0x10
	syscall.NewLazyDLL("user32.dll").NewProc("MessageBoxW").Call(0, uintptr(unsafe.Pointer(message)),
		uintptr(unsafe.Pointer(title)), iconError)
}
