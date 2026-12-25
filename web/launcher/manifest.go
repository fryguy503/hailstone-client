package main

// The release's signed manifest (src/core/update_manifest.h has the format, docs/updater.md the rest): the desktop client's
// own, with a package for each system the launcher runs on.

import (
	"cmp"
	"crypto/ed25519"
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"fmt"
	"regexp"
	"runtime"
	"strconv"
	"strings"
)

const manifestBytes = 64 << 10

// The package's name in the manifest (tools/package_web.py writes it).
func updatePlatform() string {
	if runtime.GOOS == "darwin" {
		return "web-macos" // for both processors
	}
	return "web-" + runtime.GOOS + "-" + strings.Replace(runtime.GOARCH, "amd64", "x64", 1)
}

type updatePackage struct {
	size   int64
	sha256 [sha256.Size]byte
	file   string // an asset of the same release
}

type manifest struct {
	version, notes string
	pack           *updatePackage // nil: none for this system
}

const versionField = `(?:0|[1-9]\d*|\d*[A-Za-z-][0-9A-Za-z-]*)`

var (
	versionText = regexp.MustCompile(`^(0|[1-9]\d{0,8})\.(0|[1-9]\d{0,8})\.(0|[1-9]\d{0,8})(?:-(` + versionField + `(?:\.` + versionField + `)*))?$`)
	assetName   = regexp.MustCompile(`^[A-Za-z0-9_-][A-Za-z0-9._-]{0,199}$`)
	webAddress  = regexp.MustCompile(`^https?://[!-~]{1,490}$`)
)

func parseManifest(text, key, platform string) (*manifest, error) {
	public, err := hex.DecodeString(key)
	if err != nil || len(public) != ed25519.PublicKeySize {
		return nil, errors.New("this build has no release key")
	}
	at := strings.Index("\n"+text, "\nsignature ")
	if at < 0 {
		return nil, errors.New("the update manifest is not signed")
	}
	signed := text[:at]
	// The one line that ends the file.
	signature, err := hex.DecodeString(strings.TrimSuffix(strings.TrimSuffix(text[at+len("signature "):], "\n"), "\r"))
	if err != nil || !ed25519.Verify(public, []byte(signed), signature) {
		return nil, errors.New("the update manifest's signature does not match the release key")
	}
	lines := strings.Split(strings.ReplaceAll(signed, "\r\n", "\n"), "\n")
	if lines[0] != "hailstone-update 1" {
		return nil, errors.New("the update manifest is of a newer kind: download the new version by hand")
	}
	m := &manifest{}
	for i, line := range lines[1:] {
		f := strings.Fields(line)
		bad := fmt.Errorf("line %d of the update manifest cannot be read", i+2)
		switch {
		case len(f) == 0:
		case f[0] == "version":
			if len(f) != 2 || !versionText.MatchString(f[1]) || m.version != "" {
				return nil, bad
			}
			m.version = f[1]
		case f[0] == "notes":
			if len(f) != 2 || !webAddress.MatchString(f[1]) {
				return nil, bad
			}
			m.notes = f[1]
		case f[0] == "package" && len(f) > 1 && f[1] == platform:
			if len(f) != 6 || f[2] != "core" || !assetName.MatchString(f[5]) || m.pack != nil {
				return nil, bad
			}
			p := &updatePackage{file: f[5]}
			hash, err := hex.DecodeString(f[4])
			if p.size, _ = strconv.ParseInt(f[3], 10, 64); err != nil || len(hash) != len(p.sha256) || p.size <= 0 {
				return nil, bad
			}
			copy(p.sha256[:], hash)
			m.pack = p
		}
	}
	if m.version == "" {
		return nil, errors.New("the update manifest has no version")
	}
	return m, nil
}

// compareVersions by SemVer's precedence (src/core/version.h). Both have versionText's form.
func compareVersions(a, b string) int {
	x, y := versionText.FindStringSubmatch(a), versionText.FindStringSubmatch(b)
	if x == nil || y == nil {
		return 0
	}
	for i := 1; i <= 3; i++ {
		if c := compareNumbers(x[i], y[i]); c != 0 {
			return c
		}
	}
	if x[4] == "" || y[4] == "" { // a release comes after what led to it
		return cmp.Compare(len(y[4]), len(x[4]))
	}
	p, q := strings.Split(x[4], "."), strings.Split(y[4], ".")
	for i := range min(len(p), len(q)) {
		if c := compareFields(p[i], q[i]); c != 0 {
			return c
		}
	}
	return cmp.Compare(len(p), len(q))
}

func compareNumbers(a, b string) int { // without leading zeros, of any length
	return cmp.Or(cmp.Compare(len(a), len(b)), cmp.Compare(a, b))
}

func compareFields(a, b string) int {
	number := func(s string) bool { return strings.Trim(s, "0123456789") == "" }
	switch {
	case number(a) && number(b):
		return compareNumbers(a, b)
	case number(a):
		return -1
	case number(b):
		return 1
	}
	return cmp.Compare(a, b)
}
