// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"encoding/hex"
	"fmt"
	"os"
	"path/filepath"
	"regexp"
	"testing"

	"github.com/blacktop/go-plist"
)

// GiOS's tree becomes the iPhone's: root, product node, iPad-only properties gone.
func TestApplyGestalt(t *testing.T) {
	prod := &dtNode{props: []dtProp{{name: "name", value: cbytes("product")},
		{name: "artwork-device-idiom", value: cbytes("pad")}, {name: "multiuser-sessions", value: u32(1)},
		{name: "artwork-device-subtype", value: u32(2360)}}}
	dt := &dtNode{props: []dtProp{{name: "model", value: cbytes("iPad13,18")}}, children: []*dtNode{prod}}
	if !giosTree(dt) {
		t.Fatal("not GiOS's tree")
	}
	p, _ := gestaltProfileFor(defaultGestalt)
	applyGestalt(dt, p)
	if m, _ := dt.prop("model"); cstr(m) != "iPhone15,3" {
		t.Errorf("model %q", cstr(m))
	}
	if c, _ := dt.prop("compatible"); string(c) != "D74AP\x00iPhone15,3\x00AppleARM\x00" {
		t.Errorf("compatible %q", c)
	}
	if v, _ := prod.prop("artwork-device-idiom"); cstr(v) != "phone" {
		t.Errorf("idiom %q", cstr(v))
	}
	if v, _ := prod.prop("artwork-device-subtype"); le.Uint32(v) != 2796 {
		t.Errorf("subtype %d", le.Uint32(v))
	}
	if _, ok := prod.prop("multiuser-sessions"); ok {
		t.Error("an iPad's property left")
	}
	if v, _ := prod.prop("product-id"); hex.EncodeToString(v) != p.productID || len(v) != 20 {
		t.Errorf("product-id %x", v)
	}
	if v, _ := prod.prop("display-corner-radius"); len(v) != 8 || le.Uint32(v) != 55 || le.Uint32(v[4:]) != 1 {
		t.Errorf("corner radius %x", v)
	}
	if v, _ := prod.prop("island-notch-location"); len(v) != 4 || le.Uint32(v) != 144 {
		t.Errorf("island %x", v)
	}
	if giosScale != 3 {
		t.Errorf("scale %d", giosScale)
	}
	// An iPhone with a Home button: no rounded corners, no island.
	se, _ := gestaltProfileFor("iPhone14,6")
	applyGestalt(dt, se)
	_, corner := prod.prop("display-corner-radius")
	_, island := prod.prop("island-notch-location")
	if corner || island {
		t.Errorf("the SE's corners %t, island %t", corner, island)
	}
	if v, _ := prod.prop("product-id"); hex.EncodeToString(v) != se.productID {
		t.Errorf("the SE's product-id %x", v)
	}
	giosScale = 0
}

// The app's list (Gestalt.java) is this one: the same models, in the same order.
func TestGestaltMatchesApp(t *testing.T) {
	b, err := os.ReadFile(filepath.Join("..", "..", "app", "src", "io", "github", "castorifet", "sukidroid", "Gestalt.java"))
	if err != nil {
		t.Skip("no app source here")
	}
	var app []string
	for _, m := range regexp.MustCompile(`new Model\("(iPhone[0-9]+,[0-9]+)"`).FindAllStringSubmatch(string(b), -1) {
		app = append(app, m[1])
	}
	if len(app) != len(gestaltProfiles) {
		t.Fatalf("the app has %d iPhones, fwprep %d", len(app), len(gestaltProfiles))
	}
	for i, p := range gestaltProfiles {
		if app[i] != p.model {
			t.Errorf("iPhone %d: the app's %s, fwprep's %s", i, app[i], p.model)
		}
	}
}

// An iPad's resource gets the plain and ~iphone names, unless a plain one is there; the Data
// volume is left.
func TestLinkPadResources(t *testing.T) {
	root := t.TempDir()
	mk := func(rel string) {
		p := filepath.Join(root, rel)
		os.MkdirAll(filepath.Dir(p), 0o755)
		os.WriteFile(p, []byte(rel), 0o644)
	}
	mk("Library/Wallpaper/Collections/Collections~ipad.plist")
	mk("Library/Wallpaper/Collections/Lake~ipad.wallpaperCollection/Info.plist")
	mk("System/Library/Foo/Both~ipad.png")
	mk("System/Library/Foo/Both.png")
	mk("private/var/mobile/Thing~ipad.plist")
	n, err := linkPadResources(root)
	if err != nil || n != 4 {
		t.Fatalf("%d linked, %v", n, err)
	}
	if b, err := os.ReadFile(filepath.Join(root, "Library/Wallpaper/Collections/Collections~iphone.plist")); err != nil ||
		string(b) != "Library/Wallpaper/Collections/Collections~ipad.plist" {
		t.Errorf("Collections~iphone.plist: %q %v", b, err)
	}
	if _, err := os.Lstat(filepath.Join(root, "System/Library/Foo/Both~iphone.png")); err == nil {
		t.Error("an ~iphone name made where the plain one is every idiom's")
	}
	if b, err := os.ReadFile(filepath.Join(root, "Library/Wallpaper/Collections/Collections.plist")); err != nil ||
		string(b) != "Library/Wallpaper/Collections/Collections~ipad.plist" {
		t.Errorf("Collections.plist: %q %v", b, err)
	}
	if _, err := os.Stat(filepath.Join(root, "Library/Wallpaper/Collections/Lake.wallpaperCollection/Info.plist")); err != nil {
		t.Error(err)
	}
	if b, _ := os.ReadFile(filepath.Join(root, "System/Library/Foo/Both.png")); string(b) != "System/Library/Foo/Both.png" {
		t.Error("an existing plain name replaced")
	}
	if _, err := os.Lstat(filepath.Join(root, "private/var/mobile/Thing.plist")); err == nil {
		t.Error("the Data volume touched")
	}
}

// Every profile names a device of its own: a product-id of 20 bytes, none twice.
func TestGestaltProductIDs(t *testing.T) {
	seen := map[string]string{}
	for _, p := range gestaltProfiles {
		if id, err := hex.DecodeString(p.productID); err != nil || len(id) != 20 {
			t.Errorf("%s: product-id %q", p.model, p.productID)
		}
		if other, ok := seen[p.productID]; ok {
			t.Errorf("%s and %s: one product-id", p.model, other)
		}
		seen[p.productID] = p.model
		if p.homeButton && (p.island || p.corner[1] != 0) {
			t.Errorf("%s: a Home button, and rounded corners or an island", p.model)
		}
	}
}

// GiOS's default wallpaper is the Bokeh collection's first, in place of the link to the iPad's.
func TestGiosDefaultWallpaper(t *testing.T) {
	root := t.TempDir()
	coll := filepath.Join(root, giosWallpaperCollection)
	os.MkdirAll(coll, 0o755)
	os.WriteFile(filepath.Join(coll, "WallpaperCollection.plist"), []byte(`<?xml version="1.0" encoding="UTF-8"?>
<plist version="1.0"><dict><key>identifier</key><string>BOKEH-ID</string>
<key>order</key><array><integer>5010</integer><integer>5020</integer></array></dict></plist>`), 0o644)
	w := filepath.Join(root, "Library/Wallpaper")
	os.WriteFile(filepath.Join(w, "DefaultWallpapers~ipad.plist"), []byte("ipad"), 0o644)
	if n, err := giosResources(root); err != nil || n != 2 {
		t.Fatalf("%d linked, %v", n, err)
	}
	var d map[string]map[string]any
	b, err := os.ReadFile(filepath.Join(w, "DefaultWallpapers~iphone.plist"))
	if err != nil {
		t.Fatal(err)
	}
	if _, err := plist.Unmarshal(b, &d); err != nil || fmt.Sprint(d["default"]["wallpaperIdentifier"]) != "5010" ||
		d["default"]["collectionIdentifier"] != "BOKEH-ID" {
		t.Errorf("default wallpaper %v, %v", d, err)
	}
	if fi, _ := os.Lstat(filepath.Join(w, "DefaultWallpapers~iphone.plist")); fi.Mode()&os.ModeSymlink != 0 {
		t.Error("still the link to the iPad's")
	}
	if b, _ := os.ReadFile(filepath.Join(w, "DefaultWallpapers~ipad.plist")); string(b) != "ipad" {
		t.Error("the iPad's own changed")
	}
}
