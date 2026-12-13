// SPDX-License-Identifier: GPL-3.0-or-later

// Terminals: Darwin's terminal ioctls on the host's terminals (tty.h).
#include "tty.h"

#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <termios.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>

#ifndef TIOCGDEV
#define TIOCGDEV _IOR('T', 0x32, unsigned int)
#endif

namespace idroid::tty {
namespace {

// A flag of Darwin's and the host's that means the same.
struct Flag {
  uint64_t darwin;
  tcflag_t host;
};

constexpr Flag kInput[] = {
    {0x1, IGNBRK}, {0x2, BRKINT}, {0x4, IGNPAR}, {0x8, PARMRK}, {0x10, INPCK},
    {0x20, ISTRIP}, {0x40, INLCR}, {0x80, IGNCR}, {0x100, ICRNL}, {0x200, IXON},
    {0x400, IXOFF}, {0x800, IXANY}, {0x2000, IMAXBEL}, {0x4000, IUTF8},
};
constexpr Flag kOutput[] = {
    {0x1, OPOST}, {0x2, ONLCR}, {0x4, TAB3} /* OXTABS */, {0x10, OCRNL}, {0x20, ONOCR},
    {0x40, ONLRET},
};
constexpr Flag kControl[] = {
    {0x400, CSTOPB}, {0x800, CREAD}, {0x1000, PARENB}, {0x2000, PARODD}, {0x4000, HUPCL},
    {0x8000, CLOCAL}, {0x30000, CRTSCTS} /* CCTS_OFLOW | CRTS_IFLOW */,
};
constexpr Flag kLocal[] = {
    {0x1, ECHOKE}, {0x2, ECHOE}, {0x4, ECHOK}, {0x8, ECHO}, {0x10, ECHONL},
    {0x20, ECHOPRT}, {0x40, ECHOCTL}, {0x80, ISIG}, {0x100, ICANON}, {0x400, IEXTEN},
    {0x800, EXTPROC}, {0x400000, TOSTOP}, {0x800000, FLUSHO}, {0x20000000, PENDIN},
    {0x80000000, NOFLSH},
};
constexpr uint64_t kDarwinCsize = 0x300;  // CS5 0, CS6 0x100, CS7 0x200, CS8 0x300

// c_cc: Darwin's index, the host's. VMIN and VTIME are counts; the rest are characters,
// which Darwin disables with 0xff (_POSIX_VDISABLE) and Linux with 0.
struct Char {
  int darwin, host;
  bool count;
};
constexpr Char kChars[] = {
    {0, VEOF, false},     {1, VEOL, false},      {2, VEOL2, false},  {3, VERASE, false},
    {4, VWERASE, false},  {5, VKILL, false},     {6, VREPRINT, false}, {8, VINTR, false},
    {9, VQUIT, false},    {10, VSUSP, false},    {12, VSTART, false}, {13, VSTOP, false},
    {14, VLNEXT, false},  {15, VDISCARD, false}, {16, VMIN, true},   {17, VTIME, true},
};
constexpr uint8_t kDarwinDisabled = 0xff;

struct Speed {
  uint64_t baud;
  speed_t host;
};
constexpr Speed kSpeeds[] = {
    {0, B0},         {50, B50},       {75, B75},       {110, B110},       {134, B134},
    {150, B150},     {200, B200},     {300, B300},     {600, B600},       {1200, B1200},
    {1800, B1800},   {2400, B2400},   {4800, B4800},   {9600, B9600},     {19200, B19200},
    {38400, B38400}, {57600, B57600}, {115200, B115200}, {230400, B230400},
};

template <size_t N>
uint64_t flags_to_darwin(tcflag_t host, const Flag (&table)[N]) {
  uint64_t out = 0;
  for (const Flag& f : table)
    if ((host & f.host) == f.host) out |= f.darwin;
  return out;
}

template <size_t N>
tcflag_t flags_to_host(uint64_t darwin, const Flag (&table)[N]) {
  tcflag_t out = 0;
  for (const Flag& f : table)
    if (darwin & f.darwin) out |= f.host;
  return out;
}

uint64_t baud_of(speed_t host) {
  for (const Speed& s : kSpeeds)
    if (s.host == host) return s.baud;
  return 38400;
}

speed_t host_speed(uint64_t baud) {
  for (const Speed& s : kSpeeds)
    if (s.baud == baud) return s.host;
  return B38400;
}

}  // namespace

void to_darwin(const termios& host, DarwinTermios* out) {
  DarwinTermios g{};
  g.iflag = flags_to_darwin(host.c_iflag, kInput);
  g.oflag = flags_to_darwin(host.c_oflag, kOutput);
  g.cflag = flags_to_darwin(host.c_cflag, kControl);
  switch (host.c_cflag & CSIZE) {
    case CS6: g.cflag |= 0x100; break;
    case CS7: g.cflag |= 0x200; break;
    case CS8: g.cflag |= 0x300; break;
    default: break;  // CS5
  }
  g.lflag = flags_to_darwin(host.c_lflag, kLocal);
  memset(g.cc, kDarwinDisabled, sizeof g.cc);
  for (const Char& c : kChars) {
    uint8_t v = host.c_cc[c.host];
    g.cc[c.darwin] = c.count || v ? v : kDarwinDisabled;
  }
  g.ispeed = baud_of(cfgetispeed(&host));
  g.ospeed = baud_of(cfgetospeed(&host));
  memcpy(out, &g, sizeof g);
}

void to_host(const DarwinTermios& guest, termios* out) {
  termios& t = *out;
  t.c_iflag = flags_to_host(guest.iflag, kInput);
  t.c_oflag = flags_to_host(guest.oflag, kOutput);
  t.c_cflag = flags_to_host(guest.cflag, kControl);
  switch (guest.cflag & kDarwinCsize) {
    case 0x100: t.c_cflag |= CS6; break;
    case 0x200: t.c_cflag |= CS7; break;
    case 0x300: t.c_cflag |= CS8; break;
    default: t.c_cflag |= CS5; break;
  }
  t.c_lflag = flags_to_host(guest.lflag, kLocal);
  for (const Char& c : kChars) {
    uint8_t v = guest.cc[c.darwin];
    t.c_cc[c.host] = c.count ? v : v == kDarwinDisabled ? 0 : v;
  }
  cfsetispeed(&t, host_speed(guest.ispeed));
  cfsetospeed(&t, host_speed(guest.ospeed));
}

bool ioctl(int fd, uint32_t cmd, void* arg, int* err) {
  *err = 0;
  auto result = [err](int r) {
    if (r < 0) *err = errno;
    return true;
  };
  switch (cmd) {
    case 0x20007454: {  // TIOCPTYGRANT (grantpt): devpts needs nothing, but it is a master's
      unsigned n;
      return result(::ioctl(fd, TIOCGPTN, &n));
    }
    case 0x20007452: {  // TIOCPTYUNLK (unlockpt)
      int lock = 0;
      return result(::ioctl(fd, TIOCSPTLCK, &lock));
    }
    case 0x40807453: {  // TIOCPTYGNAME (ptsname): the slave's name, into 128 bytes
      unsigned n;
      if (::ioctl(fd, TIOCGPTN, &n) < 0) return result(-1);
      char name[128];
      snprintf(name, sizeof name, "/dev/pts/%u", n);
      memcpy(arg, name, sizeof name);
      return true;
    }
    case 0x20007461: return result(::ioctl(fd, TIOCSCTTY, 0));  // TIOCSCTTY (login_tty)
    case 0x20007471: return result(::ioctl(fd, TIOCNOTTY));
    case 0x40487413: {  // TIOCGETA (tcgetattr, isatty)
      termios t;
      if (tcgetattr(fd, &t) < 0) return result(-1);
      DarwinTermios g;
      to_darwin(t, &g);
      memcpy(arg, &g, sizeof g);
      return true;
    }
    case 0x80487414: case 0x80487415: case 0x80487416: {  // TIOCSETA, TIOCSETAW, TIOCSETAF
      DarwinTermios g;
      memcpy(&g, arg, sizeof g);
      termios t;
      if (tcgetattr(fd, &t) < 0) return result(-1);
      to_host(g, &t);
      const int when = cmd == 0x80487414 ? TCSANOW : cmd == 0x80487415 ? TCSADRAIN : TCSAFLUSH;
      return result(tcsetattr(fd, when, &t));
    }
    case 0x40087468: return result(::ioctl(fd, TIOCGWINSZ, arg));  // struct winsize: alike
    case 0x80087467: return result(::ioctl(fd, TIOCSWINSZ, arg));
    case 0x80047410: {  // TIOCFLUSH: FREAD 1, FWRITE 2, both 0
      int which = 0;
      if (arg) memcpy(&which, arg, sizeof which);
      return result(tcflush(fd, which == 1 ? TCIFLUSH : which == 2 ? TCOFLUSH : TCIOFLUSH));
    }
    case 0x2000745e: return result(tcdrain(fd));                    // TIOCDRAIN
    case 0x40047473: return result(::ioctl(fd, TIOCOUTQ, arg));     // TIOCOUTQ
    case 0x80017472: return result(::ioctl(fd, TIOCSTI, arg));      // TIOCSTI
    case 0x2000746f: return result(tcflow(fd, TCOOFF));             // TIOCSTOP
    case 0x2000746e: return result(tcflow(fd, TCOON));              // TIOCSTART
    case 0x2000740d: return result(::ioctl(fd, TIOCEXCL));          // TIOCEXCL
    case 0x2000740e: return result(::ioctl(fd, TIOCNXCL));          // TIOCNXCL
  }
  return false;
}

uint64_t key(int fd) {
  if (!isatty(fd)) return 0;
  constexpr uint64_t kPty = 1ull << 32;
  unsigned n;
  if (::ioctl(fd, TIOCGPTN, &n) == 0) return kPty | n;  // a master: its slave's number
  struct stat st;
  if (fstat(fd, &st) != 0) return 0;
  dev_t dev = st.st_rdev;
  if (major(dev) == 5 && minor(dev) == 0) {  // /dev/tty: the caller's controlling terminal
    // (dash keeps one open for its jobs; keyed as itself, every shell's was the same)
    unsigned real;
    if (::ioctl(fd, TIOCGDEV, &real) != 0) return kControlling;
    dev = makedev(major(real), minor(real));
  }
  const unsigned maj = major(dev), min = minor(dev);
  if (maj >= 136 && maj <= 143) return kPty | ((maj - 136) * 256 + min);  // a slave, /dev/pts/N
  return dev;
}

}  // namespace idroid::tty
