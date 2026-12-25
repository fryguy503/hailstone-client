// Hailstone's launcher: it serves the browser build to a browser on this computer, opens the game's UDP sockets for it
// and keeps its files in the Hailstone folder (docs/web.md "The launcher").
//
// SPDX-License-Identifier: GPL-2.0-only
package main

import (
	"errors"
	"flag"
	"fmt"
	"io"
	"log"
	"net"
	"net/http"
	"os"
	"os/signal"
	"path/filepath"
	"strings"
	"syscall"
	"time"
)

var version = "development" // the linker's (tools/package_web.py)

const usualPort = 8768 // the page's own memory (the full screen tick) belongs to its port

// The launcher's own names in the Hailstone folder. The program's file joins them.
var ownNames = []string{"program", "launcher.ini", "launcher.ini.new", "launcher.run", "launcher.update"}

type places struct {
	program string // the page's files
	data    string // the Hailstone folder
}

func isFile(path string) bool {
	info, err := os.Stat(path)
	return err == nil && info.Mode().IsRegular()
}

// findPlaces: everything is beside the program, as with the desktop client (docs/layout.md). In a macOS app the page's
// files are inside it, and the Hailstone folder is the one that holds the app when it came with the rest of the
// package. An app moved out of it, or one macOS runs from a hidden copy (a download not yet cleared), uses the user's
// Library folder.
func findPlaces(exe, userConfig string) places {
	dir := filepath.Dir(exe)
	contents := filepath.Dir(dir)
	if filepath.Base(dir) != "MacOS" || filepath.Base(contents) != "Contents" {
		return places{filepath.Join(dir, "program"), dir}
	}
	beside := filepath.Dir(filepath.Dir(contents))
	p := places{filepath.Join(contents, "Resources", "program"), filepath.Join(userConfig, "Hailstone")}
	if isFile(filepath.Join(beside, "ui", "modern", "ui.ini")) && writable(beside) {
		p.data = beside
	}
	return p
}

func writable(dir string) bool {
	probe, err := os.CreateTemp(dir, ".hailstone-write-test-")
	if err != nil {
		return false
	}
	probe.Close()
	return os.Remove(probe.Name()) == nil
}

func isEverQuestFolder(dir string) bool {
	entries, _ := os.ReadDir(dir)
	for _, e := range entries {
		switch strings.ToLower(e.Name()) {
		case "eqgame.exe", "spells_us.txt", "eqclient.ini":
			return true
		}
	}
	return false
}

func run() error {
	exe, err := os.Executable()
	if err != nil {
		return err
	}
	if real, err := filepath.EvalSymlinks(exe); err == nil {
		exe = real
	}
	config, _ := os.UserConfigDir()
	where := findPlaces(exe, config)
	if env := os.Getenv("HAILSTONE_DATA_DIR"); env != "" {
		where.data = env
	}
	data := flag.String("data", where.data, "the Hailstone folder: settings, servers and logs")
	program := flag.String("program", where.program, "the folder with the page's files")
	port := flag.Int("port", 0, fmt.Sprintf("the page's port (default %d, or any that is free)", usualPort))
	noBrowser := flag.Bool("no-browser", false, "print the page's address and open nothing")
	verbose := flag.Bool("verbose", false, "print every request and how long it took")
	showVersion := flag.Bool("version", false, "print the version")
	flag.Parse()
	if *showVersion {
		fmt.Println(version)
		return nil
	}
	if startedByFinder(exe) {
		return nil
	}

	before := takeHandover() // of the launcher this one follows, after an update
	install := newInstallation(exe)
	if !isFile(filepath.Join(*program, "index.html")) && !install.interrupted() {
		return fmt.Errorf("The folder %s is missing or incomplete. Unpack the whole Hailstone folder and start it from there.", *program)
	}
	dir, err := filepath.Abs(*data)
	if err != nil {
		return err
	}
	if isEverQuestFolder(dir) {
		return fmt.Errorf("Hailstone is in an EverQuest folder (%s), which it only reads. Move the Hailstone folder "+
			"somewhere of its own, for example your Documents folder, and start it again.", dir)
	}
	if err := os.MkdirAll(dir, 0o755); err != nil || !writable(dir) {
		return fmt.Errorf("Hailstone keeps all its settings in its own folder, and it cannot write to %s. Move the "+
			"Hailstone folder somewhere you can write to, for example your Documents folder, and start it again.", dir)
	}

	var listener net.Listener
	if before != nil {
		listener = listenAgain(before.Host)
	}
	samePage := listener != nil // else someone took the port: a new page is opened
	if listener == nil && *port == 0 {
		listener, _ = net.Listen("tcp4", fmt.Sprintf("127.0.0.1:%d", usualPort))
	}
	if listener == nil {
		if listener, err = net.Listen("tcp4", fmt.Sprintf("127.0.0.1:%d", *port)); err != nil {
			return err
		}
	}
	defer listener.Close()

	own := append([]string{filepath.Base(exe)}, ownNames...)
	if bundle := filepath.Dir(filepath.Dir(filepath.Dir(exe))); strings.HasSuffix(bundle, ".app") {
		own = append(own, filepath.Base(bundle))
	}
	folder, err := openDataFolder(dir, own)
	if err != nil {
		return err
	}
	s, err := openSettings(filepath.Join(dir, "launcher.ini"))
	if err != nil {
		return err
	}
	server := newServer(listener.Addr().String(), *program, s, folder)
	server.updates = newUpdater(version, updateKey, s, install)
	if before != nil {
		server.session = before.Session
		server.updates.state.Error = before.Error
	}
	if samePage {
		server.pages.quiet.Reset(nextPageWithin)
	}
	server.open = func(address string) error {
		if *noBrowser {
			fmt.Println(address)
			return nil
		}
		return openBrowser(s.get("browser"), address)
	}

	// Listening goes first: whoever finds launcher.run can ask at once.
	var handler http.Handler = server
	if *verbose {
		handler = http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			begun := time.Now()
			server.ServeHTTP(w, r)
			if r.URL.Path != "/open" { // its key
				log.Printf("%s %s %v", r.Method, r.URL.RequestURI(), time.Since(begun))
			}
		})
	}
	web := &http.Server{Handler: handler, ReadHeaderTimeout: 10 * time.Second, ErrorLog: log.New(io.Discard, "", 0)}
	failed := make(chan error, 1)
	go func() { failed <- web.Serve(listener) }()
	runFile := filepath.Join(dir, "launcher.run")
	running, err := handOver(runFile, server.host, server.again)
	if running || err != nil {
		return err
	}
	followed := false
	defer func() {
		if !followed { // it is the next one's by then
			os.Remove(runFile)
		}
	}()
	if before == nil { // else the launcher before this one still needs what is there
		if err := install.tidy(version); err != nil {
			return err
		}
	}
	if !samePage {
		if err := server.open(server.address()); err != nil {
			return err
		}
	}
	go server.updates.check()
	ended := make(chan os.Signal, 1)
	signal.Notify(ended, os.Interrupt, syscall.SIGTERM)
	for {
		select {
		case err := <-failed:
			return err
		case <-ended:
			return nil
		case <-server.pages.done:
			return nil
		case next := <-server.updates.ready:
			if err := install.swap(next); err != nil {
				server.updates.failed(err)
				continue
			}
			web.Close()
			server.pages.closeAll()
			followed = true
			page := handover{Host: server.host, Session: server.session}
			err := install.follow(page, next, runFile)
			if err == nil {
				install.finish()
				return nil
			}
			page.Error = fmt.Sprintf("Hailstone %s did not start (%v). This is the version before it.", next, err)
			if err := install.undo(); err != nil {
				return err
			}
			return install.follow(page, version, runFile)
		}
	}
}

// listenAgain takes the port of the launcher before this one, which may take a moment to let go of it.
func listenAgain(host string) net.Listener {
	for range 50 {
		if listener, err := net.Listen("tcp4", host); err == nil {
			return listener
		}
		time.Sleep(100 * time.Millisecond)
	}
	return nil
}

func main() {
	if err := run(); err != nil && !errors.Is(err, flag.ErrHelp) {
		fmt.Fprintln(os.Stderr, "Hailstone:", err)
		showError(err.Error())
		os.Exit(1)
	}
}
