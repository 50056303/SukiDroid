// SPDX-License-Identifier: GPL-3.0-or-later

#include "dnssd-socket.h"

#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

// ---- mDNSResponder's socket ----
//
// DNS-SD's client library (libsystem_dnssd) speaks to mDNSResponder over the UNIX socket
// /var/run/mDNSResponder: a message is a 28-byte header (version 1, the length of what follows,
// IPC flags, the operation, an 8-byte context the client takes the answers back by, a record
// index) and the operation's fields, every number big-endian. getaddrinfo(3) makes a connection
// (connection_request), then asks for each address family on it (query_request); a request on
// such a connection begins with an empty string and sends a socket of the client's along with
// its last byte (SCM_RIGHTS), on which the request's error code goes back. The first request on
// a connection of its own has its error code back on the connection. Each answer is a message of
// the reply's operation: flags, interface, error, the name, type, class, data's length, data and
// TTL. A addresses come from Android's resolver (as for Network.framework); other types, AAAA
// among them, have none (kDNSServiceErr_NoSuchRecord), as there.

enum {
  kConnectionRequest = 1, kQueryRequest = 8, kAddrinfoRequest = 15, kCancelRequest = 63,
  kQueryReply = 68, kAddrinfoReply = 72,
  kIpcFlagsNoErrsd = 1 << 2,
  kFlagsAdd = 0x2,
  kErrNoSuchRecord = -65554, kErrUnsupported = -65544, kErrBadParam = -65540,
  kTypeA = 1, kTypeAAAA = 28,
};

struct Header {
  uint32_t version, datalen, ipc_flags, op;
  uint8_t context[8];
  uint32_t reg_index;
} __attribute__((packed));

static int read_all(int fd, void* buf, size_t len) {
  uint8_t* p = buf;
  while (len) {
    ssize_t n = read(fd, p, len);
    if (n <= 0) return -1;
    p += n, len -= (size_t)n;
  }
  return 0;
}

static int write_all(int fd, const void* buf, size_t len) {
  const uint8_t* p = buf;
  while (len) {
    ssize_t n = write(fd, p, len);
    if (n <= 0) return -1;
    p += n, len -= (size_t)n;
  }
  return 0;
}

// Reads `len` bytes of a message's body, and the descriptor that comes with them, if any.
static int read_body(int fd, uint8_t* buf, size_t len, int* passed) {
  *passed = -1;
  while (len) {
    struct iovec vec = {buf, len};
    char control[CMSG_SPACE(4 * sizeof(int))];
    struct msghdr msg = {.msg_iov = &vec, .msg_iovlen = 1, .msg_control = control, .msg_controllen = sizeof control};
    ssize_t n = recvmsg(fd, &msg, 0);
    if (n <= 0) return -1;
    for (struct cmsghdr* c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c))
      if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS && c->cmsg_len >= CMSG_LEN(sizeof(int))) {
        int got;
        memcpy(&got, CMSG_DATA(c), sizeof got);
        if (*passed >= 0) close(*passed);
        *passed = got;
      }
    buf += n, len -= (size_t)n;
  }
  return 0;
}

struct Reader {
  const uint8_t *at, *end;
  int bad;
};

static uint32_t get32(struct Reader* r) {
  if (r->end - r->at < 4) { r->bad = 1; return 0; }
  uint32_t v;
  memcpy(&v, r->at, 4);
  r->at += 4;
  return ntohl(v);
}

static uint16_t get16(struct Reader* r) {
  if (r->end - r->at < 2) { r->bad = 1; return 0; }
  uint16_t v;
  memcpy(&v, r->at, 2);
  r->at += 2;
  return ntohs(v);
}

static const char* getstr(struct Reader* r) {
  const uint8_t* nul = r->at < r->end ? memchr(r->at, 0, (size_t)(r->end - r->at)) : NULL;
  if (!nul) { r->bad = 1; return ""; }
  const char* s = (const char*)r->at;
  r->at = nul + 1;
  return s;
}

static void put32(uint8_t** p, uint32_t v) { v = htonl(v); memcpy(*p, &v, 4); *p += 4; }
static void put16(uint8_t** p, uint16_t v) { v = htons(v); memcpy(*p, &v, 2); *p += 2; }

static void send_error(int fd, int32_t err) {
  uint32_t v = htonl((uint32_t)err);
  write_all(fd, &v, sizeof v);
}

// One answer: an address of `type` (rdata, 4 or 0 bytes) or the error that there is none.
static int send_answer(int fd, const uint8_t context[8], uint32_t op, const char* name, uint16_t type,
                       const uint8_t* rdata, uint16_t rdlen, int32_t err) {
  size_t name_len = strlen(name) + 1;
  size_t body = 4 + 4 + 4 + name_len + 2 + 2 + 2 + rdlen + 4;
  uint8_t* msg = malloc(sizeof(struct Header) + body);
  if (!msg) return -1;
  struct Header h = {htonl(1), htonl((uint32_t)body), 0, htonl(op), {0}, 0};
  memcpy(h.context, context, 8);
  memcpy(msg, &h, sizeof h);
  uint8_t* p = msg + sizeof h;
  put32(&p, kFlagsAdd);
  put32(&p, 0);  // interface: any
  put32(&p, (uint32_t)err);
  memcpy(p, name, name_len), p += name_len;
  put16(&p, type);
  put16(&p, 1);  // class IN
  put16(&p, rdlen);
  if (rdlen) memcpy(p, rdata, rdlen), p += rdlen;
  put32(&p, 60);  // TTL
  int r = write_all(fd, msg, sizeof(struct Header) + body);
  free(msg);
  return r;
}

// The answers to a lookup of `host` for `type` (A or AAAA; any other has none).
static int answer_lookup(int fd, const uint8_t context[8], uint32_t op, const char* host, uint16_t type) {
  char name[256];
  size_t host_len = strlen(host);
  if (!host_len || host_len > 254) return send_answer(fd, context, op, host, type, NULL, 0, kErrNoSuchRecord);
  snprintf(name, sizeof name, "%s%s", host, host[host_len - 1] == '.' ? "" : ".");
  uint32_t addresses[16] = {0};
  size_t len = type == kTypeA ? dnssd_resolve4(host, host_len, addresses, sizeof addresses) : 0;
  if (len < 4) return send_answer(fd, context, op, name, type, NULL, 0, kErrNoSuchRecord);
  for (size_t i = 0; i < len / 4; ++i)
    if (send_answer(fd, context, op, name, kTypeA, (const uint8_t*)&addresses[i], 4, 0)) return -1;
  return 0;
}

// A client's connection: its requests one at a time, each answered in full before the next is
// read (getaddrinfo waits on all its queries together, and an answer takes a resolver's time).
void* dnssd_serve_client(void* arg) {
  int fd = (int)(intptr_t)arg;
  int shared = 0;  // a connection_request came: later requests bring their own error socket
  for (;;) {
    struct Header h;
    if (read_all(fd, &h, sizeof h)) break;
    uint32_t datalen = ntohl(h.datalen), op = ntohl(h.op), flags = ntohl(h.ipc_flags);
    if (ntohl(h.version) != 1 || datalen > 4096) break;
    uint8_t* data = malloc(datalen + 1);
    int errsd = -1;
    if (!data || (datalen && read_body(fd, data, datalen, &errsd))) {
      free(data);
      if (errsd >= 0) close(errsd);
      break;
    }
    struct Reader r = {data, data + datalen, 0};
    int reply_fd = fd;
    if (shared && op != kCancelRequest && !(flags & kIpcFlagsNoErrsd)) {
      getstr(&r);  // the empty string in place of an error socket's path
      if (errsd >= 0) reply_fd = errsd;
    }
    int keep = 1;
    if (op == kConnectionRequest) {
      send_error(reply_fd, 0);
      shared = 1;
    } else if (op == kCancelRequest) {
      // Every answer was given when the request came: nothing goes on.
    } else if (op == kQueryRequest || op == kAddrinfoRequest) {
      get32(&r);  // flags
      get32(&r);  // interface
      uint32_t protocols = op == kAddrinfoRequest ? get32(&r) : 0;
      const char* name = getstr(&r);
      uint16_t type = op == kQueryRequest ? get16(&r) : 0;
      if (op == kQueryRequest) get16(&r);  // class; what follows are attributes (TLVs)
      send_error(reply_fd, r.bad ? kErrBadParam : 0);
      if (reply_fd != fd) close(reply_fd), errsd = -1;
      if (!r.bad) {
        if (op == kQueryRequest) keep = !answer_lookup(fd, h.context, kQueryReply, name, type);
        else {
          if (protocols == 0) protocols = 3;  // neither asked for: both
          if (protocols & 1) keep = !answer_lookup(fd, h.context, kAddrinfoReply, name, kTypeA);
          if (keep && (protocols & 2)) keep = !answer_lookup(fd, h.context, kAddrinfoReply, name, kTypeAAAA);
        }
      }
    } else {
      send_error(reply_fd, kErrUnsupported);
    }
    if (errsd >= 0) close(errsd);
    free(data);
    if (!keep) break;
  }
  close(fd);
  return NULL;
}
