// SPDX-License-Identifier: GPL-3.0-or-later

// fwprep prepares the iOS firmware for iDroid: from the IPSW's members the app downloaded
// (app/src/.../FirmwareDownload.java) to the root ikernel boots. It is the one place each
// step is done, on the device and on a computer alike:
//
//	fwprep install -firmware DIR -root DIR -ikernel PATH [-device MODEL]   all of it (what the app runs)
//	fwprep cache [-from SRC | -patch-only] [-ldar] [-nopauth] DIR      the shared cache (cache.go)
//	fwprep registry DEVICETREE OUT.bin                       the IOKit registry (registry.go)
//	fwprep registry -root DIR [DEVICETREE]                   the root's, again if an older fwprep
//	                                                         made it, and caches made from stale
//	                                                         answers away (caches.go; what the app
//	                                                         runs at boot)
//	fwprep gestalt -root DIR [-model MODEL] | -list          GiOS's iPhone (gestalt.go)
//	fwprep data -root DIR -ikernel PATH [-lockscreen]        the Data volume's restore leftovers
//	                                                         (data.go; scripts/prepare-data.sh)
//	fwprep job -root DIR                                      iDroid's own daemons into launchd's
//	                                                         job cache (launchd.go)
//	fwprep jailbreak -root DIR -bootstrap FILE.tar.zst       a rootful jailbreak: Procursus's
//	                 [-password FILE] [-packages "A B"]      bootstrap into the root (jailbreak.go)
//	fwprep jailbreak -root DIR -remove | -status
//	fwprep featureflag -root DIR -domain D -feature F        a feature flag of the firmware's
//	                   [-enabled true|false|default]         (featureflag.go: Solarium)
//	fwprep ls IMAGE.aea [PATH], extract, decrypt              looking into the images
//
// Progress goes to stdout, one line at a time, for the app to show:
//
//	step NAME          a step begins
//	progress N TOTAL   how far it is, in the step's own units
package main

import (
	"fmt"
	"os"
)

func main() {
	if len(os.Args) < 2 {
		usage()
	}
	var err error
	switch os.Args[1] {
	case "install":
		err = install(os.Args[2:])
	case "ls":
		err = ls(os.Args[2:])
	case "extract":
		err = extractCmd(os.Args[2:])
	case "cache":
		err = cacheCmd(os.Args[2:])
	case "camera":
		err = cameraCmd(os.Args[2:])
	case "registry":
		err = registryCmd(os.Args[2:])
	case "gestalt":
		err = gestaltCmd(os.Args[2:])
	case "data":
		err = dataCmd(os.Args[2:])
	case "decrypt":
		err = decryptCmd(os.Args[2:])
	case "job":
		err = jobCmd(os.Args[2:])
	case "jailbreak":
		err = jailbreakCmd(os.Args[2:])
	case "featureflag":
		err = featureFlagCmd(os.Args[2:])
	case "phoneres":
		err = phoneresCmd(os.Args[2:])
	default:
		usage()
	}
	if err != nil {
		fmt.Fprintln(os.Stderr, "fwprep:", err)
		fmt.Println("error", err)
		os.Exit(1)
	}
}

func usage() {
	fmt.Fprintln(os.Stderr, `usage: fwprep install -firmware DIR -root DIR -ikernel PATH [-device MODEL]
       fwprep ls IMAGE [PATH]
       fwprep extract IMAGE DEST [PATH]
       fwprep decrypt IMAGE.aea OUT
       fwprep cache [-from SRC | -patch-only] [-ldar] [-nopauth] DIR
       fwprep camera ROOT PROVIDER CAPABILITIES.json
       fwprep registry DEVICETREE OUT.bin
       fwprep registry -root DIR [DEVICETREE]
       fwprep gestalt -root DIR [-model MODEL] | -list
       fwprep data -root DIR -ikernel PATH [-lockscreen]
       fwprep job -root DIR
       fwprep phoneres -root DIR
       fwprep jailbreak -root DIR -bootstrap FILE.tar.zst [-password FILE] [-packages "A B"]
       fwprep jailbreak -root DIR [-password FILE] [-packages "A B"] | -remove | -status
       fwprep featureflag -root DIR -domain DOMAIN -feature FEATURE [-enabled true|false|default]`)
	os.Exit(2)
}
