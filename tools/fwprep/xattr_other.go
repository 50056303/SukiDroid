// SPDX-License-Identifier: GPL-3.0-or-later

//go:build !linux

package main

import "os"

// setXattr: ikernel runs on Linux alone, where the guest's owners and modes are kept in
// extended attributes (xattr_linux.go); a root unpacked elsewhere keeps this machine's.
func setXattr(path, name string, value []byte) error { return nil }

// created is when a file last changed, which is no earlier than when it came into being.
func created(path string) (int64, bool) {
	fi, err := os.Lstat(path)
	if err != nil {
		return 0, false
	}
	return fi.ModTime().Unix(), false
}
