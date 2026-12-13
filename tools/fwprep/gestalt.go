// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"encoding/hex"
	"flag"
	"fmt"
	"io/fs"
	"os"
	"path/filepath"
	"strings"

	"github.com/blacktop/go-plist"
)

// GiOS (Generic iOS): iPadOS 17.6.1 of an iPad (10th generation), run as an iPhone. What
// MobileGestalt answers comes from the registry (the device tree's root and its product node:
// model, board, artwork-device-idiom, the panel's subtype and scale) and from ikernel's
// identity (hw.machine, hw.model, the panel): writeRegistry makes both of the iPhone chosen,
// one of gestaltProfiles (iPhone XR to iPhone 15 Pro Max), the iPhone 14 Pro Max where none
// was chosen. Only GiOS's tree takes one: every other device is what its firmware is.
type gestaltProfile struct {
	model, name, board string    // ProductType, the marketing name, the board (HWModelStr)
	width, height, ppi int       // the panel, in pixels and pixels an inch
	scale              uint32    // points to pixels
	island             bool      // a Dynamic Island in place of a notch
	homeButton         bool      // Touch ID and a home button, no notch
	productID          string    // the product node's product-id, which MGIsDeviceOfType compares
	corner             [2]uint32 // display-corner-radius: points, as a fraction (none where 0)
	large              bool      // large-format-phone, as its device tree has it
	oled               bool      // an OLED panel (oled-display, supports-burnin-mitigation)
}

var gestaltProfiles = []gestaltProfile{
	{"iPhone11,8", "iPhone XR", "N841AP", 828, 1792, 326, 2, false, false, "5f77620e1b58b059cd4c6be0a3568d4e5f7d2492", [2]uint32{83, 2}, true, false},
	{"iPhone11,2", "iPhone XS", "D321AP", 1125, 2436, 458, 3, false, false, "5aaa8971a82e827670bed8a5a6e819d1996e25f2", [2]uint32{39, 1}, false, true},
	{"iPhone11,6", "iPhone XS Max", "D331pAP", 1242, 2688, 458, 3, false, false, "21419d3e868feba477deda86fe09715abd611158", [2]uint32{39, 1}, true, true},
	{"iPhone12,1", "iPhone 11", "N104AP", 828, 1792, 326, 2, false, false, "4e9bbf98c3d9b4e58450eb4d7a2cc2a4464418cf", [2]uint32{83, 2}, true, false},
	{"iPhone12,3", "iPhone 11 Pro", "D421AP", 1125, 2436, 458, 3, false, false, "fc9b492bd286df58e958cf073cbb0d97ab185dfc", [2]uint32{39, 1}, false, true},
	{"iPhone12,5", "iPhone 11 Pro Max", "D431AP", 1242, 2688, 458, 3, false, false, "db26827f74a26f71e1b75fe586ff403e56d4f7f1", [2]uint32{39, 1}, true, true},
	{"iPhone12,8", "iPhone SE (2nd generation)", "D79AP", 750, 1334, 326, 2, false, true, "c459fdb0eef455588dbc6f587c20a5372792bbf8", [2]uint32{0, 0}, false, false},
	{"iPhone13,1", "iPhone 12 mini", "D52gAP", 1080, 2340, 476, 3, false, false, "ddeeb91dc0e9cf1f146bff1f0289ec95d9c7e43f", [2]uint32{44, 1}, false, true},
	{"iPhone13,2", "iPhone 12", "D53gAP", 1170, 2532, 460, 3, false, false, "1297870ae430050765cdaff76c1998211f07221a", [2]uint32{142, 3}, false, true},
	{"iPhone13,3", "iPhone 12 Pro", "D53pAP", 1170, 2532, 460, 3, false, false, "80c4b6a6939b496300b06364e53cc0e5850b2fe9", [2]uint32{142, 3}, false, true},
	{"iPhone13,4", "iPhone 12 Pro Max", "D54pAP", 1284, 2778, 458, 3, false, false, "a1ff9324325843097f0e83afdb841592167ae25d", [2]uint32{160, 3}, true, true},
	{"iPhone14,4", "iPhone 13 mini", "D16AP", 1080, 2340, 476, 3, false, false, "e153ccb9f39350dfd963a37f6de50e33b9f05607", [2]uint32{44, 1}, false, true},
	{"iPhone14,5", "iPhone 13", "D17AP", 1170, 2532, 460, 3, false, false, "5372a3e8dacaa21c3b4ef319f8d37b32a90a9f28", [2]uint32{142, 3}, false, true},
	{"iPhone14,2", "iPhone 13 Pro", "D63AP", 1170, 2532, 460, 3, false, false, "1ee557dba0574cdd597fe5a73c6a7b25c332872a", [2]uint32{142, 3}, false, true},
	{"iPhone14,3", "iPhone 13 Pro Max", "D64AP", 1284, 2778, 458, 3, false, false, "e187b2b2dfa8f91c42089c199b6af4f1c633ae9e", [2]uint32{160, 3}, true, true},
	{"iPhone14,6", "iPhone SE (3rd generation)", "D49AP", 750, 1334, 326, 2, false, true, "3bcf064f8c14171ba8fcea074bd60aed79caa8aa", [2]uint32{0, 0}, false, false},
	{"iPhone14,7", "iPhone 14", "D27AP", 1170, 2532, 460, 3, false, false, "c495d34c5d5b2b33e0e978ef0aeed9ef9654cb1f", [2]uint32{142, 3}, false, true},
	{"iPhone14,8", "iPhone 14 Plus", "D28AP", 1284, 2778, 458, 3, false, false, "d2484c5800370d4dbf279bc608211742be2afb41", [2]uint32{160, 3}, true, true},
	{"iPhone15,2", "iPhone 14 Pro", "D73AP", 1179, 2556, 460, 3, true, false, "d3b5ffca33e4604460655adfd77fdfa4757e7e93", [2]uint32{55, 1}, false, true},
	{"iPhone15,3", "iPhone 14 Pro Max", "D74AP", 1290, 2796, 460, 3, true, false, "96c26ae5143d4462c09151ca85b7957d748d1cc8", [2]uint32{55, 1}, true, true},
	{"iPhone15,4", "iPhone 15", "D37AP", 1179, 2556, 460, 3, true, false, "97c20c842033f8450421fde63adf58f999b2aadb", [2]uint32{55, 1}, false, true},
	{"iPhone15,5", "iPhone 15 Plus", "D38AP", 1290, 2796, 460, 3, true, false, "2f7332dce3b75d5d7dc66131929e3ef12d12dccb", [2]uint32{55, 1}, true, true},
	{"iPhone16,1", "iPhone 15 Pro", "D83AP", 1179, 2556, 460, 3, true, false, "4f2b231e0de7fd321395ca8a6a1d67fd435ab76f", [2]uint32{55, 1}, false, true},
	{"iPhone16,2", "iPhone 15 Pro Max", "D84AP", 1290, 2796, 460, 3, true, false, "a67ab8192d314e67ef1b21f79aab0d9e45ee6dd1", [2]uint32{55, 1}, true, true},
}

// The iPhone GiOS is where none was chosen.
const defaultGestalt = "iPhone15,3"

// The model chosen, beside the registry (registryDir): one line, a profile's model.
const gestaltFile = "gestalt"

// giosTree says whether a device tree is GiOS's hardware's (an iPad (10th generation)).
func giosTree(dt *dtNode) bool {
	m, _ := dt.prop("model")
	return strings.HasPrefix(cstr(m), "iPad13,18") || strings.HasPrefix(cstr(m), "iPad13,19")
}

func gestaltProfileFor(model string) (gestaltProfile, bool) {
	for _, p := range gestaltProfiles {
		if p.model == model {
			return p, true
		}
	}
	return gestaltProfile{}, false
}

// chosenGestalt is the profile chosen in the registry's directory dir, the default where
// none (or an unknown one) is.
func chosenGestalt(dir string) gestaltProfile {
	if b, err := os.ReadFile(filepath.Join(dir, gestaltFile)); err == nil {
		if p, ok := gestaltProfileFor(strings.TrimSpace(string(b))); ok {
			return p
		}
	}
	p, _ := gestaltProfileFor(defaultGestalt)
	return p
}

// The product node's properties an iPad has and an iPhone has not (multitasking, Pencil,
// several users), and those that name the iPad (the app fallback, the simulator's chrome).
var giosPadOnly = []string{"multiuser-sessions", "ui-pip", "ui-pinned-app", "ui-floating-live-app",
	"ui-overlay-app", "supports-passive-pencil", "compatible-device-fallback", "chrome-identifier"}

func (n *dtNode) set(name string, value []byte) {
	for i := range n.props {
		if n.props[i].name == name {
			n.props[i].value, n.props[i].placeholder = value, false
			return
		}
	}
	n.props = append(n.props, dtProp{name: name, value: value})
}

func (n *dtNode) del(name string) {
	for i := range n.props {
		if n.props[i].name == name {
			n.props = append(n.props[:i], n.props[i+1:]...)
			return
		}
	}
}

func (n *dtNode) child(name string) *dtNode {
	for _, c := range n.children {
		if v, _ := c.prop("name"); cstr(v) == name {
			return c
		}
	}
	return nil
}

func cbytes(s ...string) []byte { return []byte(strings.Join(s, "\x00") + "\x00") }

func b2u(b bool) uint32 {
	if b {
		return 1
	}
	return 0
}

// The chosen node's scale for the registry made last (buildRegistry's deviceAdded): the
// profile's, set by applyGestalt; 0 where the tree is not GiOS's.
var giosScale uint32

// applyGestalt makes GiOS's tree the iPhone p's: its root's model and board, and its product
// node's name, idiom, panel subtype and scale, and what tells one iPhone from another. The
// product-id above all: MGIsDeviceOfType and MGIsDeviceOneOfType compare it, and with the
// iPad's locationd took itself for an iPad's, listened to a keyboard cover's Hall effect
// sensor there is none of, and crashed at every start.
func applyGestalt(dt *dtNode, p gestaltProfile) {
	target := strings.TrimSuffix(p.board, "AP")
	dt.set("model", cbytes(p.model))
	dt.set("compatible", cbytes(p.board, p.model, "AppleARM"))
	dt.set("target-type", cbytes(target))
	dt.set("target-sub-type", cbytes(p.board))
	if prod := dt.child("product"); prod != nil {
		prod.set("product-name", cbytes(p.name))
		prod.set("product-description", cbytes(p.name))
		prod.set("artwork-device-idiom", cbytes("phone"))
		prod.set("artwork-scale-factor", u32(p.scale))
		prod.set("artwork-device-subtype", u32(uint32(p.height)))
		prod.set("artwork-display-gamut", cbytes("P3"))
		if id, err := hex.DecodeString(p.productID); err == nil && len(id) == 20 {
			prod.set("product-id", id)
		}
		if p.corner[1] != 0 {
			prod.set("display-corner-radius", append(u32(p.corner[0]), u32(p.corner[1])...))
		} else {
			prod.del("display-corner-radius")
		}
		if p.island {
			prod.set("island-notch-location", u32(144))
		} else {
			prod.del("island-notch-location")
		}
		prod.set("ui-reachability", u32(1))
		prod.set("large-format-phone", u32(b2u(p.large)))
		prod.set("oled-display", u32(b2u(p.oled)))
		prod.set("supports-burnin-mitigation", u32(b2u(p.oled)))
		for _, k := range giosPadOnly {
			prod.del(k)
		}
	}
	giosScale = p.scale
}

// gestaltCmd: fwprep gestalt -root ROOT [-model MODEL] [-list]. Chooses the iPhone GiOS's root
// answers as (its registry and identity made again, MobileGestalt's cache away: the next boot
// takes it), or says which it is; -list prints every profile (model, name, width, height,
// pixels an inch, scale), one a line.
func gestaltCmd(args []string) error {
	fl := flag.NewFlagSet("gestalt", flag.ExitOnError)
	root := fl.String("root", "", "GiOS's root")
	model := fl.String("model", "", "the iPhone to answer as (a ProductType, as -list gives)")
	list := fl.Bool("list", false, "list the iPhones")
	fl.Parse(args)
	if *list {
		for _, p := range gestaltProfiles {
			fmt.Printf("%s\t%s\t%d\t%d\t%d\t%d\n", p.model, p.name, p.width, p.height, p.ppi, p.scale)
		}
		return nil
	}
	if *root == "" {
		usage()
	}
	dir := filepath.Join(*root, registryDir)
	if *model == "" {
		fmt.Println(chosenGestalt(dir).model)
		return nil
	}
	if _, ok := gestaltProfileFor(*model); !ok {
		return fmt.Errorf("no iPhone %s (fwprep gestalt -list)", *model)
	}
	dt, _, err := readDeviceTree(filepath.Join(dir, registryTree))
	if err != nil {
		return fmt.Errorf("the root's device tree: %w", err)
	}
	if !giosTree(dt) {
		return fmt.Errorf("not GiOS's root: only GiOS answers as another iPhone")
	}
	if err := writeFileAtomic(filepath.Join(dir, gestaltFile), []byte(*model+"\n")); err != nil {
		return err
	}
	if err := writeRegistry(dir, dt, nil); err != nil {
		return err
	}
	_, err = refreshDataCaches(*root, true)
	return err
}

// linkPadResources makes GiOS's iPad resources an iPhone's too. Bundles and files named for
// one idiom carry its modifier ("Collections~ipad.plist", "Lake~ipad.wallpaperCollection"); an
// iPhone looks for the "~iphone" name, then the plain one. The iPad's firmware has many only
// for the iPad: each such name gets links of the plain name and the "~iphone" one to it, where
// there is no plain one (WallpaperKit, finding no Collections.plist, threw at every PosterBoard
// start; and it reads the default wallpaper from DefaultWallpapers~iphone.plist alone, without
// which it drew a black one). Under root's System volume only: the Data volume (private) is
// the user's.
func linkPadResources(root string) (int, error) {
	n := 0
	err := filepath.WalkDir(root, func(path string, d fs.DirEntry, err error) error {
		if err != nil {
			return nil // unreadable: left as it is
		}
		rel, _ := filepath.Rel(root, path)
		if d.IsDir() && (rel == "private" || rel == "dev") {
			return filepath.SkipDir
		}
		name := d.Name()
		i := strings.Index(name, "~ipad")
		if i < 0 || d.Type()&fs.ModeSymlink != 0 {
			return nil
		}
		plain := name[:i] + name[i+len("~ipad"):]
		if plain == "" || strings.HasPrefix(plain, ".") {
			return nil
		}
		dir := filepath.Dir(path)
		if _, err := os.Lstat(filepath.Join(dir, plain)); err == nil {
			return nil // a resource of every idiom, which an iPhone takes
		}
		for _, link := range []string{plain, name[:i] + "~iphone" + name[i+len("~ipad"):]} {
			target := filepath.Join(dir, link)
			if _, err := os.Lstat(target); err == nil {
				continue
			}
			if err := os.Symlink(name, target); err != nil {
				return fmt.Errorf("%s: %w", target, err)
			}
			n++
		}
		return nil // a bundle's insides are walked too: its own ~ipad resources
	})
	return n, err
}

// The collection GiOS's default wallpaper is the first of: one of every idiom and size.
const giosWallpaperCollection = "Library/Wallpaper/Collections/Bokeh.wallpaperCollection"

// giosDefaultWallpaper makes GiOS's default wallpaper one an iPhone can show. WallpaperKit
// takes it from DefaultWallpapers~iphone.plist, and the iPad's (linkPadResources links it
// there) names iPadOS 17's, made for the iPad's 820 by 1180 points alone: finding no wallpaper
// of the iPhone's size, it drew a black one. The Bokeh collection's are drawn for any panel.
func giosDefaultWallpaper(root string) error {
	b, err := os.ReadFile(filepath.Join(root, giosWallpaperCollection, "WallpaperCollection.plist"))
	if err != nil {
		return err
	}
	var c map[string]any
	if _, err := plist.Unmarshal(b, &c); err != nil {
		return err
	}
	id, _ := c["identifier"].(string)
	order, _ := c["order"].([]any)
	if id == "" || len(order) == 0 {
		return fmt.Errorf("%s: no wallpaper", giosWallpaperCollection)
	}
	out, err := plist.Marshal(map[string]any{"default": map[string]any{
		"wallpaperIdentifier": order[0], "collectionIdentifier": id}}, plist.XMLFormat)
	if err != nil {
		return err
	}
	path := filepath.Join(root, "Library/Wallpaper/DefaultWallpapers~iphone.plist")
	os.Remove(path) // the link to the iPad's
	return os.WriteFile(path, out, 0o644)
}

// giosResources makes GiOS's iPad resources an iPhone's: links, and a default wallpaper.
func giosResources(root string) (int, error) {
	n, err := linkPadResources(root)
	if err != nil {
		return n, err
	}
	return n, giosDefaultWallpaper(root)
}
