// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"os"
	"path/filepath"
	"slices"
	"testing"
)

func TestRefreshDataCaches(t *testing.T) {
	root := t.TempDir()
	gestalt := filepath.Join(root, gestaltCache)
	ls := filepath.Join(root, "private/var/mobile/Containers/Data/InternalDaemon/D3494411-8E7F-48A2-8D7D-0AEF15407CE4/Library/Caches")
	csstore := filepath.Join(ls, "com.apple.LaunchServices-16777233-v2.csstore")
	settings := filepath.Join(ls, "com.apple.LaunchServices.SettingsStore.sql")
	put := func(files ...string) {
		for _, f := range files {
			if err := os.MkdirAll(filepath.Dir(f), 0o755); err != nil {
				t.Fatal(err)
			}
			if err := os.WriteFile(f, []byte("cache"), 0o644); err != nil {
				t.Fatal(err)
			}
		}
	}
	present := func(f string) bool { _, err := os.Stat(f); return err == nil }
	refresh := func(made bool, want ...string) {
		t.Helper()
		removed, err := refreshDataCaches(root, made)
		if err != nil || !slices.Equal(removed, want) {
			t.Fatalf("made %v: removed %q, err %v; want %q", made, removed, err, want)
		}
	}

	// No stamps: caches an older ikernel's answers made, removed; another file of lsd's kept.
	put(gestalt, csstore, settings)
	refresh(false, "MobileGestalt's cache", "LaunchServices' database")
	if present(gestalt) || present(csstore) || !present(settings) {
		t.Fatalf("after the first refresh: %v %v %v", present(gestalt), present(csstore), present(settings))
	}
	// Stamped: the caches the daemons make next are kept.
	put(gestalt, csstore)
	refresh(false)
	if !present(gestalt) || !present(csstore) {
		t.Fatal("a current cache was removed")
	}
	// The registry made again: MobileGestalt's cache, made from it, away; lsd's kept.
	refresh(true, "MobileGestalt's cache")
	if present(gestalt) || !present(csstore) {
		t.Fatalf("after a new registry: %v %v", present(gestalt), present(csstore))
	}
	for _, c := range dataCaches {
		if b, _ := os.ReadFile(filepath.Join(root, registryDir, c.stamp)); string(b) != c.version {
			t.Fatalf("%s: stamp %q", c.name, b)
		}
	}
	// An older LaunchServices stamp: lsd's database away again.
	if err := os.WriteFile(filepath.Join(root, registryDir, "launchservices.version"), []byte("l0\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	refresh(false, "LaunchServices' database")
}
