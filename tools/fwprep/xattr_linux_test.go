// SPDX-License-Identifier: GPL-3.0-or-later

//go:build linux

package main

import "golang.org/x/sys/unix"

func getXattrForTest(path, name string) ([]byte, error) {
	buf := make([]byte, 64)
	n, err := unix.Lgetxattr(path, name, buf)
	if err != nil {
		return nil, err
	}
	return buf[:n], nil
}
