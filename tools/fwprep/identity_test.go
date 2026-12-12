// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"os"
	"path/filepath"
	"strings"
	"testing"
)

// A root of the phone's 27.2.1 has no identity: ikernel answers as it always has. The
// phone's other builds have one, with their system's version and their kernel's.
func TestPhoneIdentityByBuild(t *testing.T) {
	tree := &dtNode{props: []dtProp{
		{name: "model", value: []byte("iPhone14,7\x00")},
		{name: "compatible", value: []byte("D27AP\x00iPhone14,7\x00AppleARM\x00")},
		{name: "target-type", value: []byte("D27\x00")},
	}}
	identity := func(version, build string) (string, bool) {
		root := t.TempDir()
		dir := filepath.Join(root, "System/Library/Caches/idroid")
		cs := filepath.Join(root, "System/Library/CoreServices")
		for _, d := range []string{dir, cs} {
			if err := os.MkdirAll(d, 0o755); err != nil {
				t.Fatal(err)
			}
		}
		plist := `<?xml version="1.0" encoding="UTF-8"?>
<plist version="1.0"><dict>
<key>ProductBuildVersion</key><string>` + build + `</string>
<key>ProductName</key><string>iPhone OS</string>
<key>ProductVersion</key><string>` + version + `</string>
</dict></plist>
`
		if err := os.WriteFile(filepath.Join(cs, "SystemVersion.plist"), []byte(plist), 0o644); err != nil {
			t.Fatal(err)
		}
		if err := writeIdentity(dir, tree); err != nil {
			t.Fatal(err)
		}
		b, err := os.ReadFile(filepath.Join(dir, identityFile))
		return string(b), err == nil
	}
	if _, ok := identity("27.2.1", phoneBuild); ok {
		t.Error("27.2.1: an identity was written")
	}
	got, ok := identity("26.0", "23A5260n")
	if !ok {
		t.Fatal("26.0 beta 1: no identity")
	}
	for _, want := range []string{"machine=iPhone14,7\n", "board=D27AP\n", "os_version=26.0\n",
		"os_build=23A5260n\n", "os_release=25.0.0\n", "kern_version=Darwin Kernel Version 25.0.0: "} {
		if !strings.Contains(got, want) {
			t.Errorf("26.0 beta 1: identity has no %q:\n%s", want, got)
		}
	}
	if strings.Contains(got, "hostname=") {
		t.Errorf("26.0 beta 1: a hostname that is not the phone's:\n%s", got)
	}
}
