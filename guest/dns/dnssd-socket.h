// SPDX-License-Identifier: GPL-3.0-or-later

// DNS-SD's protocol on mDNSResponder's socket (dnssd-socket.c), for idroid-dns.
#ifndef IDROID_DNSSD_SOCKET_H
#define IDROID_DNSSD_SOCKET_H
#include <stddef.h>
#include <stdint.h>

// Serves one client's connection (a descriptor, as a pointer) until it hangs up, then closes
// it. A pthread's function.
void* dnssd_serve_client(void* fd);

// The IPv4 addresses of `host` (its length `host_len`) into `out`, at most `cap` bytes; how many
// bytes, 0 for none. idroid-dns asks Android's resolver (net.idroid.resolve4).
size_t dnssd_resolve4(const char* host, size_t host_len, uint32_t* out, size_t cap);

#endif
