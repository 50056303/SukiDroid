// SPDX-License-Identifier: GPL-3.0-or-later

// Terminals (kernel/tty.cpp): Darwin's terminal and pseudo-terminal ioctls on the host's
// terminals, kept apart from the arm64 trap layer so that tests/host can run them. A guest
// opens /dev/ptmx and the slave it names (/dev/pts/N) on the host; what differs is the
// ioctls (TIOCPTYGNAME for TIOCGPTN, ...) and struct termios, whose flag bits, control
// characters and speeds Darwin and Linux number differently.
#pragma once
#include <cstdint>

struct termios;

namespace idroid::tty {

// Darwin's struct termios on arm64: four 64-bit flag words, c_cc[NCCS 20], and the input
// and output speeds as baud rates.
struct DarwinTermios {
  uint64_t iflag, oflag, cflag, lflag;
  uint8_t cc[20];
  uint8_t pad[4];
  uint64_t ispeed, ospeed;
};
static_assert(sizeof(DarwinTermios) == 72, "Darwin's struct termios is 72 bytes");

void to_darwin(const termios& host, DarwinTermios* out);
void to_host(const DarwinTermios& guest, termios* out);

// A terminal ioctl of Darwin's (cmd) on a host descriptor, its argument at arg: true where
// cmd is one this answers, with *err 0 or the host's errno. The rest are the caller's,
// TIOCSPGRP and TIOCGPGRP among them (the foreground group is the guest's, proc.cpp).
bool ioctl(int fd, uint32_t cmd, void* arg, int* err);

// Which terminal a descriptor is, the same for a pseudo-terminal's master and its slave:
// 0 for no terminal. /dev/tty is the terminal behind it (TIOCGDEV), or kControlling where
// the host will not say: then it is the caller's controlling terminal (proc::ctty).
inline constexpr uint64_t kControlling = 1ull << 33;
uint64_t key(int fd);

}  // namespace idroid::tty
