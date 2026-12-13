// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"flag"
	"fmt"
	"io/fs"
	"os"
	"path/filepath"
	"strings"
)

// GiOS (Generic iOS): iPadOS 17.6.1 of an iPad (10th generation), run as an iPhone. What
// MobileGestalt answers comes from the registry (the device tree's root and its product node:
// model, board, artwork-device-idiom, the panel's subtype and scale) and from ikernel's
// identity (hw.machine, hw.model, the panel): writeRegistry makes both of the iPhone chosen,
// one of gestaltProfiles (iPhone XR to iPhone 15 Pro Max), the iPhone 14 Pro Max where none
// was chosen. Only GiOS's tree takes one: every other device is what its firmware is.
type gestaltProfile struct {
	model, name, board string // ProductType, the marketing name, the board (HWModelStr)
	width, height, ppi int    // the panel, in pixels and pixels an inch
	scale              uint32 // points to pixels
	island             bool   // a Dynamic Island in place of a notch
	homeButton         bool   // Touch ID and a home button, no notch
}

var gestaltProfiles = []gestaltProfile{
	{"iPhone11,8", "iPhone XR", "N841AP", 828, 1792, 326, 2, false, false},
	{"iPhone11,2", "iPhone XS", "D321AP", 1125, 2436, 458, 3, false, false},
	{"iPhone11,6", "iPhone XS Max", "D331pAP", 1242, 2688, 458, 3, false, false},
	{"iPhone12,1", "iPhone 11", "N104AP", 828, 1792, 326, 2, false, false},
	{"iPhone12,3", "iPhone 11 Pro", "D421AP", 1125, 2436, 458, 3, false, false},
	{"iPhone12,5", "iPhone 11 Pro Max", "D431AP", 1242, 2688, 458, 3, false, false},
	{"iPhone12,8", "iPhone SE (2nd generation)", "D79AP", 750, 1334, 326, 2, false, true},
	{"iPhone13,1", "iPhone 12 mini", "D52gAP", 1080, 2340, 476, 3, false, false},
	{"iPhone13,2", "iPhone 12", "D53gAP", 1170, 2532, 460, 3, false, false},
	{"iPhone13,3", "iPhone 12 Pro", "D53pAP", 1170, 2532, 460, 3, false, false},
	{"iPhone13,4", "iPhone 12 Pro Max", "D54pAP", 1284, 2778, 458, 3, false, false},
	{"iPhone14,4", "iPhone 13 mini", "D16AP", 1080, 2340, 476, 3, false, false},
	{"iPhone14,5", "iPhone 13", "D17AP", 1170, 2532, 460, 3, false, false},
	{"iPhone14,2", "iPhone 13 Pro", "D63AP", 1170, 2532, 460, 3, false, false},
	{"iPhone14,3", "iPhone 13 Pro Max", "D64AP", 1284, 2778, 458, 3, false, false},
	{"iPhone14,6", "iPhone SE (3rd generation)", "D49AP", 750, 1334, 326, 2, false, true},
	{"iPhone14,7", "iPhone 14", "D27AP", 1170, 2532, 460, 3, false, false},
	{"iPhone14,8", "iPhone 14 Plus", "D28AP", 1284, 2778, 458, 3, false, false},
	{"iPhone15,2", "iPhone 14 Pro", "D73AP", 1179, 2556, 460, 3, true, false},
	{"iPhone15,3", "iPhone 14 Pro Max", "D74AP", 1290, 2796, 460, 3, true, false},
	{"iPhone15,4", "iPhone 15", "D37AP", 1179, 2556, 460, 3, true, false},
	{"iPhone15,5", "iPhone 15 Plus", "D38AP", 1290, 2796, 460, 3, true, false},
	{"iPhone16,1", "iPhone 15 Pro", "D83AP", 1179, 2556, 460, 3, true, false},
	{"iPhone16,2", "iPhone 15 Pro Max", "D84AP", 1290, 2796, 460, 3, true, false},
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

// The chosen node's scale for the registry made last (buildRegistry's deviceAdded): the
// profile's, set by applyGestalt; 0 where the tree is not GiOS's.
var giosScale uint32

// applyGestalt makes GiOS's tree the iPhone p's: its root's model and board, and its product
// node's name, idiom, panel subtype and scale.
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
// for the iPad: each such name gets a link of the plain name to it, where there is none of
// that name (WallpaperKit, finding no Collections.plist, threw at every PosterBoard start).
// Under root's System volume only: the Data volume (private) is the user's.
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
		target := filepath.Join(filepath.Dir(path), plain)
		if _, err := os.Lstat(target); err == nil {
			return nil
		}
		if err := os.Symlink(name, target); err != nil {
			return fmt.Errorf("%s: %w", target, err)
		}
		n++
		return nil // a bundle's insides are walked too: its own ~ipad resources
	})
	return n, err
}
