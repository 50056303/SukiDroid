// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"archive/zip"
	"fmt"
	"io"
	"os"
)

type ipswMember struct {
	name   string
	size   uint64
	stored bool
}

type localIPSW struct {
	source  io.ReaderAt
	size    int64
	members map[string]*zip.File
	tree_   string // the device tree's member
}

func openLocalIPSW(f *os.File, fw firmwareSet) (*localIPSW, error) {
	size, err := f.Seek(0, io.SeekEnd)
	if err != nil {
		return nil, fmt.Errorf("local IPSW must be seekable: %w", err)
	}
	if size != fw.ipswSize {
		return nil, fmt.Errorf("wrong IPSW size: %d (expected %d)", size, fw.ipswSize)
	}
	return parseLocalIPSW(f, size, fw.members())
}
func parseLocalIPSW(source io.ReaderAt, size int64, members []ipswMember) (*localIPSW, error) {
	z, err := zip.NewReader(source, size)
	if err != nil {
		return nil, err
	}
	a := &localIPSW{source, size, map[string]*zip.File{}, members[0].name}
	for _, m := range members {
		for _, f := range z.File {
			if f.Name != m.name {
				continue
			}
			if a.members[m.name] != nil {
				return nil, fmt.Errorf("duplicate member %s", m.name)
			}
			a.members[m.name] = f
		}
		f := a.members[m.name]
		if f == nil || f.UncompressedSize64 != m.size {
			return nil, fmt.Errorf("missing or wrong-sized member %s", m.name)
		}
		if m.stored && (f.Method != zip.Store || f.CompressedSize64 != m.size) {
			return nil, fmt.Errorf("%s is compressed; direct reading requires ZIP Store", m.name)
		}
	}
	return a, nil
}
func (a *localIPSW) section(name string) (io.ReaderAt, int64, error) {
	f := a.members[name]
	if f == nil || f.Method != zip.Store {
		return nil, 0, fmt.Errorf("not a stored member: %s", name)
	}
	off, err := f.DataOffset()
	n := int64(f.UncompressedSize64)
	if err != nil || off < 0 || n < 0 || off > a.size || n > a.size-off {
		return nil, 0, fmt.Errorf("invalid member range: %s", name)
	}
	return io.NewSectionReader(a.source, off, n), n, nil
}

// stored says whether a member is stored, to be read in place.
func (a *localIPSW) stored(name string) bool {
	f := a.members[name]
	return f != nil && f.Method == zip.Store
}

// inflate writes a compressed member, inflated, to the file `to` (written aside and renamed,
// so that a file there is whole), saying how far it got as it goes.
func (a *localIPSW) inflate(name, to string, progress func(files, bytes int64)) error {
	f := a.members[name]
	if f == nil {
		return fmt.Errorf("no member %s", name)
	}
	r, err := f.Open()
	if err != nil {
		return err
	}
	defer r.Close()
	part := to + ".part"
	w, err := os.Create(part)
	if err != nil {
		return err
	}
	buf := make([]byte, 4<<20)
	var n int64
	for {
		k, rerr := r.Read(buf)
		if k > 0 {
			if _, err := w.Write(buf[:k]); err != nil {
				w.Close()
				os.Remove(part)
				return err
			}
			n += int64(k)
			if progress != nil && n%(256<<20) < int64(k) {
				progress(0, n)
			}
		}
		if rerr == io.EOF {
			break
		}
		if rerr != nil { // the archive's checksum, among others
			w.Close()
			os.Remove(part)
			return fmt.Errorf("%s: %w", name, rerr)
		}
	}
	if err := w.Close(); err != nil {
		os.Remove(part)
		return err
	}
	if uint64(n) != f.UncompressedSize64 {
		os.Remove(part)
		return fmt.Errorf("%s: %d bytes inflated, %d expected", name, n, f.UncompressedSize64)
	}
	return os.Rename(part, to)
}

func (a *localIPSW) tree() ([]byte, error) {
	f := a.members[a.tree_]
	r, err := f.Open()
	if err != nil {
		return nil, err
	}
	defer r.Close()
	b, err := io.ReadAll(io.LimitReader(r, int64(f.UncompressedSize64)+1))
	if err != nil {
		return nil, err
	}
	if uint64(len(b)) != f.UncompressedSize64 {
		return nil, fmt.Errorf("device tree size mismatch")
	}
	return b, nil
}
