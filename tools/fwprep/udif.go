// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"bytes"
	"compress/zlib"
	"encoding/binary"
	"fmt"
	"io"
	"sort"
	"strings"

	"github.com/blacktop/go-plist"
	"github.com/blacktop/lzfse-cgo"
	lru "github.com/hashicorp/golang-lru/v2"
)

// UDIF, Apple's disk image format, as the System volume's image of an iPadOS 17 IPSW is (GiOS):
// a "koly" trailer in the last 512 bytes points at an XML property list whose resource fork
// has a block table ("mish") for each partition; a table's runs of sectors are each stored
// raw, zero-filled, or compressed (zlib, LZFSE). udifReader reads the APFS partition's
// sectors, a run decompressed when it is first read and kept for the next reads.
type udifRun struct {
	sector, count  uint64 // in 512-byte sectors, from the partition's start
	offset, length uint64 // in the file
	kind           uint32
}

type udifReader struct {
	src   io.ReaderAt
	runs  []udifRun
	size  int64
	cache *lru.Cache[int, []byte] // runs decompressed, by index
}

const (
	udifZero    = 0x00000000
	udifRaw     = 0x00000001
	udifIgnore  = 0x00000002
	udifZlib    = 0x80000005
	udifLzfse   = 0x80000007
	udifComment = 0x7FFFFFFE
	udifEnd     = 0xFFFFFFFF
)

// isUDIF says whether the image of size bytes at src ends in a UDIF trailer.
func isUDIF(src io.ReaderAt, size int64) bool {
	if size < 512 {
		return false
	}
	magic := make([]byte, 4)
	_, err := src.ReadAt(magic, size-512)
	return err == nil && string(magic) == "koly"
}

// openUDIF is the APFS partition of the UDIF image of size bytes at src.
func openUDIF(src io.ReaderAt, size int64) (*udifReader, error) {
	koly := make([]byte, 512)
	if _, err := src.ReadAt(koly, size-512); err != nil {
		return nil, err
	}
	be := binary.BigEndian
	dataFork := be.Uint64(koly[0x18:])
	xmlOff, xmlLen := be.Uint64(koly[0xD8:]), be.Uint64(koly[0xE0:])
	if xmlLen == 0 || xmlLen > 64<<20 || xmlOff > uint64(size) || xmlLen > uint64(size)-xmlOff {
		return nil, fmt.Errorf("UDIF: no property list")
	}
	xml := make([]byte, xmlLen)
	if _, err := src.ReadAt(xml, int64(xmlOff)); err != nil {
		return nil, err
	}
	var doc map[string]any
	if _, err := plist.Unmarshal(xml, &doc); err != nil {
		return nil, fmt.Errorf("UDIF property list: %w", err)
	}
	fork, _ := doc["resource-fork"].(map[string]any)
	blkx, _ := fork["blkx"].([]any)
	r := &udifReader{src: src}
	for _, e := range blkx {
		b, _ := e.(map[string]any)
		name, _ := b["Name"].(string)
		d, _ := b["Data"].([]byte)
		if !strings.Contains(name, "Apple_APFS") {
			continue
		}
		if len(d) < 204 || string(d[:4]) != "mish" {
			return nil, fmt.Errorf("UDIF: bad block table for %s", name)
		}
		base := dataFork + be.Uint64(d[24:])
		n := be.Uint32(d[200:])
		if uint64(len(d)) < 204+uint64(n)*40 {
			return nil, fmt.Errorf("UDIF: short block table for %s", name)
		}
		for i := uint32(0); i < n; i++ {
			c := d[204+i*40:]
			run := udifRun{kind: be.Uint32(c), sector: be.Uint64(c[8:]), count: be.Uint64(c[16:]),
				offset: base + be.Uint64(c[24:]), length: be.Uint64(c[32:])}
			switch run.kind {
			case udifComment, udifEnd:
				continue
			case udifZero, udifRaw, udifIgnore, udifZlib, udifLzfse:
			default:
				return nil, fmt.Errorf("UDIF: run of kind %#x not handled", run.kind)
			}
			r.runs = append(r.runs, run)
			if end := int64(run.sector+run.count) * 512; end > r.size {
				r.size = end
			}
		}
		break
	}
	if len(r.runs) == 0 {
		return nil, fmt.Errorf("UDIF: no APFS partition")
	}
	sort.Slice(r.runs, func(i, j int) bool { return r.runs[i].sector < r.runs[j].sector })
	// A run is a megabyte or so: enough for each of the extraction's readers to keep its own.
	cache, err := lru.New[int, []byte](workers*8 + 32)
	if err != nil {
		return nil, err
	}
	r.cache = cache
	return r, nil
}

func (r *udifReader) Size() int64 { return r.size }

// run is the decompressed contents of run i.
func (r *udifReader) run(i int) ([]byte, error) {
	if b, ok := r.cache.Get(i); ok {
		return b, nil
	}
	run := r.runs[i]
	out := make([]byte, run.count*512)
	switch run.kind {
	case udifZero, udifIgnore:
	case udifRaw:
		if _, err := r.src.ReadAt(out, int64(run.offset)); err != nil && err != io.EOF {
			return nil, err
		}
	default:
		packed := make([]byte, run.length)
		if _, err := r.src.ReadAt(packed, int64(run.offset)); err != nil && err != io.EOF {
			return nil, err
		}
		var plain []byte
		if run.kind == udifLzfse {
			plain = lzfse.DecodeBuffer(packed)
		} else {
			z, err := zlib.NewReader(bytes.NewReader(packed))
			if err != nil {
				return nil, fmt.Errorf("UDIF run at sector %d: %w", run.sector, err)
			}
			plain, err = io.ReadAll(io.LimitReader(z, int64(len(out))))
			if err != nil {
				return nil, fmt.Errorf("UDIF run at sector %d: %w", run.sector, err)
			}
		}
		if len(plain) < len(out) {
			return nil, fmt.Errorf("UDIF run at sector %d: %d bytes, %d expected", run.sector, len(plain), len(out))
		}
		copy(out, plain)
	}
	r.cache.Add(i, out)
	return out, nil
}

func (r *udifReader) ReadAt(p []byte, off int64) (int, error) {
	n := 0
	for n < len(p) {
		at := off + int64(n)
		if at >= r.size {
			return n, io.EOF
		}
		sector := uint64(at / 512)
		i := sort.Search(len(r.runs), func(i int) bool { return r.runs[i].sector+r.runs[i].count > sector })
		if i == len(r.runs) || r.runs[i].sector > sector {
			// Not in any run: zeros, up to the next run.
			end := r.size
			if i < len(r.runs) {
				end = int64(r.runs[i].sector) * 512
			}
			k := min(int64(len(p)-n), end-at)
			clear(p[n : n+int(k)])
			n += int(k)
			continue
		}
		b, err := r.run(i)
		if err != nil {
			return n, err
		}
		from := at - int64(r.runs[i].sector)*512
		n += copy(p[n:], b[from:])
	}
	return n, nil
}
