// SPDX-License-Identifier: GPL-3.0-or-later

//go:build !linux

package main

import "errors"

func getXattrForTest(path, name string) ([]byte, error) {
	return nil, errors.New("not kept off Linux")
}
