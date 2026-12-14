// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"bytes"
	"flag"
	"fmt"
	"os"
	"path/filepath"

	"github.com/blacktop/go-plist"
)

// The IPSW and the members of it the app downloads, with their sizes unpacked: as in
// FirmwareDownload.java, which changes with them (it has the device tree's packed size).
const (
	ipswSize       = 11435790353
	systemImage    = "141-10327-223.dmg.aea"
	systemSize     = 8388608000
	cryptexImage   = "141-09773-235.dmg.aea"
	cryptexSize    = 2415919104
	deviceTree     = "DeviceTree.d27ap.im4p"
	deviceTreeDir  = "Firmware/all_flash/" // in the IPSW; the download keeps the base name
	deviceTreeSize = 51568
)

// A device's firmware: its build, its IPSW and the members of it install reads. A watch has
// no OS cryptex: its shared cache is on the System volume.
type firmwareSet struct {
	build          string
	ipswSize       int64
	systemImage    string
	systemSize     uint64
	cryptexImage   string // "" when the firmware has none
	cryptexSize    uint64
	deviceTree     string
	deviceTreeSize uint64
	// The cryptex is deflated in the IPSW (iPadOS 17's): the app inflates it as it downloads
	// it, and a local IPSW's is inflated beside the others first (it is read in place otherwise).
	cryptexDeflated bool
}

const phoneDevice = "iPhone14,7"

// GiOS's hardware: an iPad (10th generation, Wi-Fi), whose iPadOS 17.6.1 (21G101) it runs as
// an iPhone (gestalt.go). Its System volume is a UDIF image (udif.go), stored in the IPSW.
const giosDevice = "iPad13,18"

// The phone's firmware where nothing says otherwise.
const phoneBuild = "24B156"

// The firmwares install knows, by device, the first of each its own unless -build names
// another. The phone's are iOS 27.2.1 (24B156) and iOS 26.0 beta 1 (23A5260n, the developer
// seed of June 2025); the watch's is watchOS 27.2 (24S118). The app's Device.java has the same
// members.
var firmwares = map[string][]firmwareSet{
	phoneDevice: {
		{phoneBuild, ipswSize, systemImage, systemSize, cryptexImage, cryptexSize, deviceTree, deviceTreeSize, false},
		{"23A5260n", 9779458836, "044-45174-078.dmg.aea", 7381975040, "044-45461-079.dmg.aea", 1845493760, deviceTree, 51139, false},
	},
	"Watch7,1": {{"24S118", 5578255034, "141-08453-168.dmg.aea", 5033164800, "", 0, "DeviceTree.n207sap.im4p", 39613, false}},
	giosDevice: {{build: "21G101", ipswSize: 7640754121, systemImage: "090-92854-098.dmg", systemSize: 5782624807,
		cryptexImage: "090-92647-102.dmg", cryptexSize: 3542089728, deviceTree: "DeviceTree.j271ap.im4p",
		deviceTreeSize: 37947, cryptexDeflated: true}},
}

// firmwareFor is the device's firmware of the build, or its first where build is "".
func firmwareFor(device, build string) (firmwareSet, error) {
	sets, ok := firmwares[device]
	if !ok {
		return firmwareSet{}, fmt.Errorf("no firmware known for %s", device)
	}
	if build == "" {
		return sets[0], nil
	}
	for _, f := range sets {
		if f.build == build {
			return f, nil
		}
	}
	return firmwareSet{}, fmt.Errorf("no firmware %s known for %s", build, device)
}

// members are what install reads of the firmware's IPSW, the device tree first; the
// images are read in place, so they must be stored, not compressed.
func (f firmwareSet) members() []ipswMember {
	m := []ipswMember{{deviceTreeDir + f.deviceTree, f.deviceTreeSize, false}}
	if f.cryptexImage != "" {
		m = append(m, ipswMember{f.cryptexImage, f.cryptexSize, !f.cryptexDeflated})
	}
	return append(m, ipswMember{f.systemImage, f.systemSize, true})
}

// install makes a root ikernel boots out of the downloaded members, in `root`, which must
// not exist yet or be what an interrupted install left (it is started over).
func install(args []string) error {
	fl := flag.NewFlagSet("install", flag.ExitOnError)
	firmware := fl.String("firmware", "", "directory of the downloaded members")
	root := fl.String("root", "", "the root to make")
	ikernel := fl.String("ikernel", "", "ikernel, which runs the firmware's newfs_apfs for the disk")
	local := fl.Bool("local-ipsw", false, "read a seekable IPSW on stdin or a passed descriptor")
	socket := fl.String("local-ipsw-socket", "", "private Unix socket for IPSW descriptor")
	keep := fl.Bool("keep", false, "keep the images afterwards")
	device := fl.String("device", phoneDevice, "the device the firmware is for")
	build := fl.String("build", "", "the firmware's build, where the device has more than one (default: its first)")
	fl.Parse(args)
	if *firmware == "" || *root == "" || *ikernel == "" {
		usage()
	}
	fw, err := firmwareFor(*device, *build)
	if err != nil {
		return err
	}
	img := func(name string) string { return filepath.Join(*firmware, name) }
	open := func(name string) (*image, error) { return openImage(img(name)) }
	if *local {
		if err := os.MkdirAll(*firmware, 0700); err != nil {
			return err
		}
		source := os.Stdin
		if *socket != "" {
			var err error
			source, err = receiveFirmwareFD(*socket)
			if err != nil {
				return err
			}
			defer source.Close()
		}
		archive, err := openLocalIPSW(source, fw)
		if err != nil {
			return err
		}
		tree, err := archive.tree()
		if err != nil {
			return err
		}
		// Keep the tiny device tree separate; large AEA members are never copied.
		if err := os.WriteFile(img(fw.deviceTree)+".local", tree, 0600); err != nil {
			return err
		}
		defer os.Remove(img(fw.deviceTree) + ".local")
		open = func(name string) (*image, error) {
			if !archive.stored(name) {
				// A deflated member (GiOS's cryptex) cannot be read in place: inflated beside
				// the others first, and removed once it is extracted (below).
				if err := archive.inflate(name, img(name), progressBytes); err != nil {
					return nil, err
				}
				return openImage(img(name))
			}
			r, size, err := archive.section(name)
			if err != nil {
				return nil, err
			}
			return openImageSource(img(name), r, size)
		}
	}
	if err := os.RemoveAll(*root); err != nil {
		return err
	}

	// The System volume, with what restore leaves of the Data volume under private/var.
	step("system")
	im, err := open(fw.systemImage)
	if err != nil {
		return err
	}
	// The volume's root has a .file (a placeholder of the APFS driver's) no root has.
	err = extract(im, "", *root, func(rel string) bool { return rel == ".file" }, progressBytes)
	im.Close()
	if err != nil {
		return fmt.Errorf("system volume: %w", err)
	}

	// The OS cryptex, where the System volume's System/Cryptexes/OS points, and the shared
	// cache in it; without one the cache is on the System volume.
	cacheDir := filepath.Join(*root, "System/Library/Caches/com.apple.dyld")
	if fw.cryptexImage != "" {
		step("cryptex")
		im, err = open(fw.cryptexImage)
		if err != nil {
			return err
		}
		err = extract(im, "", filepath.Join(*root, "private/preboot/Cryptexes/OS"), nil, progressBytes)
		im.Close()
		if err != nil {
			return fmt.Errorf("OS cryptex: %w", err)
		}
		cacheDir = filepath.Join(*root, "private/preboot/Cryptexes/OS/System/Library/Caches/com.apple.dyld")
	}

	if *device == giosDevice {
		// GiOS answers as an iPhone: the iPad's resources are an iPhone's too.
		n, err := giosResources(*root)
		if err != nil {
			return fmt.Errorf("GiOS's resources: %w", err)
		}
		fmt.Printf("GiOS: %d iPad resources linked for an iPhone\n", n)
		// The iPhone's own (its keyboard's layouts), from the iPhone's IPSW; where the network
		// fails now, the next boot's fwprep job tries again.
		if n, err := giosPhoneResources(*root); err != nil {
			fmt.Fprintf(os.Stderr, "GiOS: the iPhone's resources: %v\n", err)
		} else {
			fmt.Printf("GiOS: %d iPhone resources\n", n)
		}
	}

	step("cache")
	if err := prepareCache(cacheDir, HostOptions(),
		func(done, total int) { fmt.Printf("progress %d %d\n", done, total) }); err != nil {
		return fmt.Errorf("shared cache: %w", err)
	}

	step("registry")
	treePath := img(fw.deviceTree)
	if *local {
		treePath += ".local"
	}
	if err := installRegistry(*root, treePath); err != nil {
		return fmt.Errorf("registry: %w", err)
	}

	step("data")
	if err := prepareData(*root, *ikernel, false); err != nil {
		return fmt.Errorf("data volume: %w", err)
	}

	// What scripts/demo.sh marks a root it installed with.
	for _, f := range []string{".system-volume", "private/var/.data-volume"} {
		if err := os.WriteFile(filepath.Join(*root, f), nil, 0o644); err != nil {
			return err
		}
	}
	if !*keep && (!*local || fw.cryptexDeflated) {
		for _, name := range []string{fw.systemImage, fw.cryptexImage} {
			if name == "" {
				continue
			}
			os.Remove(img(name))
			os.Remove(img(name) + ".key")
		}
	}
	step("done")
	return nil
}

func step(name string) { fmt.Println("step", name) }

func progressBytes(files, bytes int64) { fmt.Printf("progress %d %d\n", bytes, files) }

func writePlist(path string, v any) error {
	b, err := plist.Marshal(v, plist.BinaryFormat)
	if err != nil {
		return err
	}
	return os.WriteFile(path, b, 0o644)
}

func lastLines(b []byte, n int) string {
	lines := bytes.Split(bytes.TrimSpace(b), []byte("\n"))
	if len(lines) > n {
		lines = lines[len(lines)-n:]
	}
	return string(bytes.Join(lines, []byte("\n")))
}
