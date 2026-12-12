// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"os"
	"path/filepath"
)

// Caches of the Data volume that keep what the system was told when they were made, for as
// long as the build is the same: one made from what an older ikernel (or registry) answered
// keeps those answers on a phone that has updated the app. Each has a stamp beside the
// registry naming the answers its contents came from; where the stamp is not the version
// here, or the cache is made from the registry and the registry was made again, the cache is
// removed, and the daemon that keeps it makes it again at the boot.
type dataCache struct {
	name     string // for the log
	stamp    string // the stamp's file, in registryDir
	version  string
	registry bool     // made from the registry: away whenever the registry is made again
	globs    []string // its files, from the root
}

const gestaltCache = "private/var/containers/Shared/SystemGroup/systemgroup.com.apple.mobilegestaltcache/Library/Caches/com.apple.MobileGestalt.plist"

var dataCaches = []dataCache{
	// MobileGestaltHelper's cache of MobileGestalt's answers, most of them taken from the
	// registry.
	//
	//	g1: IORegistryEntryPropertyKeys. Before it iOS 26's MobileGestalt found no property of
	//	    /chosen, and the cache said the fuse state was all 0: no hactivation, Unactivated,
	//	    and SpringBoard starting at Setup (a bricked device), the boot on the Apple logo.
	//	g2: an iPhone's panel takes that iPhone's artwork-device-subtype (ikernel's
	//	    panel_artwork). A cache made before it kept the firmware's ArtworkTraits, whose
	//	    corners and notch no status bar of iOS 26 has for the panel: the red rdar:45025538
	//	    bar, though a fresh boot showed the right one.
	{"MobileGestalt's cache", "gestalt-cache.version", "g2\n", true, []string{gestaltCache}},
	// lsd's database: every app's registration, with whether MobileInstallation found an
	// architecture of its executable that this machine runs (MIExecutableBundle
	// compatibilityState).
	//
	//	l1: kern.grade_cputype. Before it iOS 26's MobileInstallation graded every executable 0
	//	    ("Failed to find matching arch"), the database had every app incompatible, and
	//	    SpringBoard answered a tap on one with "Needs to Be Updated".
	{"LaunchServices' database", "launchservices.version", "l1\n", false,
		[]string{"private/var/mobile/Containers/Data/InternalDaemon/*/Library/Caches/com.apple.LaunchServices-*.csstore"}},
}

// refreshDataCaches removes the root's dataCaches whose answers are stale (registryMade: the
// registry was made again) and stamps them. Returns the names of those it removed files of.
func refreshDataCaches(root string, registryMade bool) ([]string, error) {
	var removed []string
	for _, c := range dataCaches {
		stamp := filepath.Join(root, registryDir, c.stamp)
		if b, err := os.ReadFile(stamp); err == nil && string(b) == c.version && !(c.registry && registryMade) {
			continue
		}
		found := false
		for _, g := range c.globs {
			files, err := filepath.Glob(filepath.Join(root, g))
			if err != nil {
				return removed, err
			}
			for _, f := range files {
				if err := os.Remove(f); err != nil && !os.IsNotExist(err) {
					return removed, err
				}
				found = true
			}
		}
		if found {
			removed = append(removed, c.name)
		}
		if err := os.MkdirAll(filepath.Dir(stamp), 0o755); err != nil {
			return removed, err
		}
		if err := writeFileAtomic(stamp, []byte(c.version)); err != nil {
			return removed, err
		}
	}
	return removed, nil
}
