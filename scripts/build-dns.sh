#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

set -eu
cd "$(dirname "$0")/.."
O=build/guest-dns
mkdir -p "$O"
xcrun -sdk iphoneos clang -arch arm64e -miphoneos-version-min=26.0 -O1 -Wall -fblocks \
  guest/dns/idroid-dns.c guest/dns/dnssd-socket.c -o "$O/idroid-dns"
codesign -f -s - "$O/idroid-dns"
