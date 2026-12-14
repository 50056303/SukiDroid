// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"encoding/binary"
	"flag"
	"fmt"
	"io"
	"net/http"
	"os"
	"os/exec"
	"path/filepath"
	"syscall"
	"time"

	apfs "github.com/blacktop/go-apfs"
)

// GiOS's iPhone resources: files an iPhone's system has and an iPad's has not, which iOS asks
// for once it is an iPhone. The keyboard's: UIKit builds its keys from
// TextInputUI.framework/KBLayouts_<device class>.dat, and the iPad's firmware has the iPad's
// alone, so no keyboard opened ("LayoutStar keyboardName iPhone-Portrait-QWERTY resulted in
// (null)"). They are read out of the System volume of the iPhone 14 Pro Max's IPSW of GiOS's
// build (21G101) on Apple's server, by ranges, as the app downloads firmware: a few MB, and
// never in this repository.
var giosPhoneSource = struct {
	url, member  string
	header, size int64 // the member's local header in the ZIP, and its (stored) length
}{
	url: "https://updates.cdn-apple.com/2024SummerFCS/fullrestores/062-69693/20A4EFFB-B7D0-4040-AEF8-36BF177BD2BC/" +
		"iPhone15,3_17.6.1_21G101_Restore.ipsw",
	member: "090-93187-098.dmg",
	header: 1675095354,
	size:   6194714927,
}

var giosPhoneFiles = []string{
	"System/Library/PrivateFrameworks/TextInputUI.framework/KBLayouts_iPhone.dat",
}

// rangeReader reads a URL's bytes from base on, a request a read, as the image readers ask.
type rangeReader struct {
	client *http.Client
	url    string
	base   int64
}

func (r *rangeReader) ReadAt(p []byte, off int64) (int, error) {
	if len(p) == 0 {
		return 0, nil
	}
	var last error
	for attempt := 0; attempt < 4; attempt++ {
		req, err := http.NewRequest("GET", r.url, nil)
		if err != nil {
			return 0, err
		}
		req.Header.Set("Range", fmt.Sprintf("bytes=%d-%d", r.base+off, r.base+off+int64(len(p))-1))
		resp, err := r.client.Do(req)
		if err != nil {
			last = err
			continue
		}
		if resp.StatusCode != http.StatusPartialContent {
			resp.Body.Close()
			return 0, fmt.Errorf("%s: HTTP %d for a range", r.url, resp.StatusCode)
		}
		n, err := io.ReadFull(resp.Body, p)
		resp.Body.Close()
		if err == nil {
			return n, nil
		}
		last = err
	}
	return 0, last
}

// giosPhoneResources puts into GiOS's root those of giosPhoneFiles it lacks. Says how many it
// put there.
func giosPhoneResources(root string) (int, error) {
	var missing []string
	for _, f := range giosPhoneFiles {
		if _, err := os.Stat(filepath.Join(root, f)); err != nil {
			missing = append(missing, f)
		}
	}
	if len(missing) == 0 {
		return 0, nil
	}
	client := &http.Client{Timeout: 60 * time.Second}
	src := giosPhoneSource
	head := &rangeReader{client: client, url: src.url, base: src.header}
	local := make([]byte, 30)
	if _, err := head.ReadAt(local, 0); err != nil {
		return 0, err
	}
	nameLen, extraLen := int64(binary.LittleEndian.Uint16(local[26:])), int64(binary.LittleEndian.Uint16(local[28:]))
	name := make([]byte, nameLen)
	if _, err := head.ReadAt(name, 30); err != nil {
		return 0, err
	}
	if string(local[:4]) != "PK\x03\x04" || string(name) != src.member || binary.LittleEndian.Uint16(local[8:]) != 0 {
		return 0, fmt.Errorf("%s: no stored %s at %d", src.url, src.member, src.header)
	}
	data := &rangeReader{client: client, url: src.url, base: src.header + 30 + nameLen + extraLen}
	img, err := openImageSource(src.member, data, src.size)
	if err != nil {
		return 0, err
	}
	r, err := apfs.OpenReader(img.source, img.size)
	if err != nil {
		return 0, err
	}
	n := 0
	for _, f := range missing {
		node, err := r.Lookup(f)
		if err != nil {
			return n, fmt.Errorf("%s: %w", f, err)
		}
		file, err := r.OpenFileID(node.ID)
		if err != nil {
			return n, fmt.Errorf("%s: %w", f, err)
		}
		buf := make([]byte, file.Size)
		if _, err := file.ReadAt(buf, 0); err != nil && err != io.EOF {
			return n, fmt.Errorf("%s: %w", f, err)
		}
		dst := filepath.Join(root, f)
		if err := os.MkdirAll(filepath.Dir(dst), 0o755); err != nil {
			return n, err
		}
		if err := writeFileAtomic(dst, buf); err != nil {
			return n, err
		}
		n++
	}
	return n, nil
}

// refreshGiosPhoneResources gives a GiOS root the iPhone resources it lacks before a boot
// (`fwprep job`), where the network lets it. The download (some 9 MB in some 50 requests, the
// System volume's compressed blocks) is a process of its own (`fwprep phoneres`), which the job
// waits for a while: on a phone's network it took longer than the 30 s the app gives the job,
// which ended it, and the boot found no keyboard. Past phoneresWait the boot goes on and the
// download with it, its log in fwprep-phoneres.log beside the root; the next boot has the
// files. One that fails is tried again at the next boot.
func refreshGiosPhoneResources(root string) {
	if !giosPhoneMissing(root) {
		return
	}
	dt, _, err := readDeviceTree(filepath.Join(root, registryDir, registryTree))
	if err != nil || !giosTree(dt) {
		return
	}
	self, err := os.Executable()
	if err != nil {
		fmt.Fprintf(os.Stderr, "job: GiOS's iPhone resources: %v\n", err)
		return
	}
	logf, err := os.Create(filepath.Join(filepath.Dir(root), "fwprep-phoneres.log"))
	if err != nil {
		fmt.Fprintf(os.Stderr, "job: GiOS's iPhone resources: %v\n", err)
		return
	}
	defer logf.Close()
	cmd := exec.Command(self, "phoneres", "-root", root)
	cmd.Stdout, cmd.Stderr = logf, logf
	cmd.SysProcAttr = &syscall.SysProcAttr{Setsid: true} // not ended with the job
	if err := cmd.Start(); err != nil {
		fmt.Fprintf(os.Stderr, "job: GiOS's iPhone resources: %v\n", err)
		return
	}
	done := make(chan error, 1)
	go func() { done <- cmd.Wait() }()
	select {
	case err := <-done:
		if err != nil {
			fmt.Fprintf(os.Stderr, "job: GiOS's iPhone resources: %v (fwprep-phoneres.log)\n", err)
		} else if !giosPhoneMissing(root) {
			fmt.Println("job: GiOS has its iPhone resources")
		}
	case <-time.After(phoneresWait):
		fmt.Println("job: GiOS's iPhone resources are still downloading (fwprep-phoneres.log): for the next boot")
		cmd.Process.Release()
	}
}

// How long a boot waits for GiOS's iPhone resources.
const phoneresWait = 20 * time.Second

func giosPhoneMissing(root string) bool {
	for _, f := range giosPhoneFiles {
		if _, err := os.Stat(filepath.Join(root, f)); err != nil {
			return true
		}
	}
	return false
}

// phoneresCmd is `fwprep phoneres -root DIR`: giosPhoneResources, one at a time for a root (a
// second finds the first's lock and leaves it to it).
func phoneresCmd(args []string) error {
	fl := flag.NewFlagSet("phoneres", flag.ExitOnError)
	root := fl.String("root", "", "the GiOS root")
	fl.Parse(args)
	if *root == "" {
		usage()
	}
	lock, err := os.OpenFile(filepath.Join(*root, registryDir, "phoneres.lock"), os.O_CREATE|os.O_RDWR, 0o644)
	if err != nil {
		return err
	}
	defer lock.Close()
	if err := syscall.Flock(int(lock.Fd()), syscall.LOCK_EX|syscall.LOCK_NB); err != nil {
		fmt.Println("phoneres: another download is under way")
		return nil
	}
	start := time.Now()
	n, err := giosPhoneResources(*root)
	if err != nil {
		return err
	}
	fmt.Printf("phoneres: %d iPhone resources for GiOS in %.1f s\n", n, time.Since(start).Seconds())
	return nil
}
