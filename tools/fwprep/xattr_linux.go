// SPDX-License-Identifier: GPL-3.0-or-later

//go:build linux

package main

import (
	"errors"

	"golang.org/x/sys/unix"
)

// setXattr sets an extended attribute of a file (not followed if a link). A file system
// without them keeps nothing, as ikernel's own writes there do (kernel/darwin.cpp).
func setXattr(path, name string, value []byte) error {
	err := unix.Lsetxattr(path, name, value, 0)
	if errors.Is(err, unix.ENOTSUP) || errors.Is(err, unix.EOPNOTSUPP) {
		return nil
	}
	return err
}

// created is when a file came into being, in seconds since 1970: its birth where the file
// system keeps one (exact), else its last change of status, which is no earlier.
func created(path string) (int64, bool) {
	var st unix.Statx_t
	if err := unix.Statx(unix.AT_FDCWD, path, unix.AT_SYMLINK_NOFOLLOW, unix.STATX_BTIME|unix.STATX_CTIME, &st); err != nil {
		return 0, false
	}
	if st.Mask&unix.STATX_BTIME != 0 {
		return st.Btime.Sec, true
	}
	return st.Ctime.Sec, false
}
