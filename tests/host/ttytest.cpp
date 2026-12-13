// SPDX-License-Identifier: GPL-3.0-or-later

// Host test of tty.cpp (built for Android, run on the device or this machine): a guest's
// openpty(3) and forkpty(3) through Darwin's ioctls on a real pseudo-terminal (TIOCPTYGRANT,
// TIOCPTYUNLK, TIOCPTYGNAME), and its termios as Darwin's struct, flags, control characters
// and speeds, both ways (MTerminal threw "forkpty: 25: Inappropriate ioctl for device"), and
// the key by which a terminal's foreground group is kept.
//   scripts/test-host.sh
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "../../kernel/tty.h"

using idroid::tty::DarwinTermios;

static int failures;

static void check(const char* what, bool ok) {
  if (!ok) {
    fprintf(stderr, "FAIL %s\n", what);
    ++failures;
  }
}

// A Darwin ioctl through tty.cpp: 0 or the host's errno.
static int dioctl(int fd, uint32_t cmd, void* arg) {
  int err = -1;
  if (!idroid::tty::ioctl(fd, cmd, arg, &err)) return -1;
  return err;
}

int main() {
  int master = posix_openpt(O_RDWR | O_NOCTTY);
  if (master < 0) {
    printf("ttytest: no /dev/ptmx here: skipped\n");
    return 0;
  }
  // grantpt, unlockpt, ptsname: Darwin's libc asks them as ioctls of the master.
  check("TIOCPTYGRANT", dioctl(master, 0x20007454, nullptr) == 0);
  check("TIOCPTYUNLK", dioctl(master, 0x20007452, nullptr) == 0);
  char name[128] = {};
  check("TIOCPTYGNAME", dioctl(master, 0x40807453, name) == 0);
  check("the slave's name", !strncmp(name, "/dev/pts/", 9));
  int slave = open(name, O_RDWR | O_NOCTTY);
  check("the slave opens", slave >= 0);
  if (slave < 0) return 1;
  // TIOCPTYGRANT on a slave is no master's: an error, as on Darwin.
  check("TIOCPTYGRANT on the slave fails", dioctl(slave, 0x20007454, nullptr) != 0);

  // A new terminal: canonical, echoing, ^C interrupts and ^D ends a line.
  DarwinTermios t;
  memset(&t, 0, sizeof t);
  check("TIOCGETA", dioctl(slave, 0x40487413, &t) == 0);
  check("ICANON", t.lflag & 0x100);
  check("ECHO", t.lflag & 0x8);
  check("ISIG", t.lflag & 0x80);
  check("VINTR is ^C", t.cc[8] == 3);
  check("VEOF is ^D", t.cc[0] == 4);
  check("CS8", (t.cflag & 0x300) == 0x300);
  check("CREAD", t.cflag & 0x800);

  // Raw, as a terminal app makes it (cfmakeraw): the host's flags follow.
  t.lflag &= ~(0x100ull | 0x8 | 0x80 | 0x400);  // ICANON ECHO ISIG IEXTEN
  t.iflag &= ~(0x100ull | 0x200);              // ICRNL IXON
  t.oflag &= ~0x1ull;                          // OPOST
  t.cc[16] = 1;                                // VMIN
  t.cc[17] = 0;                                // VTIME
  t.cc[10] = 0xff;                             // VSUSP disabled (_POSIX_VDISABLE)
  t.ispeed = t.ospeed = 115200;
  check("TIOCSETAF", dioctl(slave, 0x80487416, &t) == 0);
  termios host;
  check("tcgetattr", tcgetattr(slave, &host) == 0);
  check("host: not ICANON", !(host.c_lflag & ICANON));
  check("host: not ECHO", !(host.c_lflag & ECHO));
  check("host: not ISIG", !(host.c_lflag & ISIG));
  check("host: not ICRNL", !(host.c_iflag & ICRNL));
  check("host: not IXON", !(host.c_iflag & IXON));
  check("host: not OPOST", !(host.c_oflag & OPOST));
  check("host: VMIN 1", host.c_cc[VMIN] == 1);
  check("host: VSUSP disabled", host.c_cc[VSUSP] == 0);
  check("host: VINTR kept", host.c_cc[VINTR] == 3);
  check("host: 115200", cfgetospeed(&host) == B115200);
  DarwinTermios back;
  check("TIOCGETA again", dioctl(slave, 0x40487413, &back) == 0);
  check("the same flags back", back.lflag == t.lflag && back.iflag == t.iflag && back.oflag == t.oflag);
  check("VSUSP disabled back", back.cc[10] == 0xff);
  check("115200 back", back.ospeed == 115200);

  // The window's size, as a terminal app sets it and a shell reads it.
  unsigned short ws[4] = {40, 120, 0, 0};
  check("TIOCSWINSZ", dioctl(master, 0x80087467, ws) == 0);
  unsigned short got[4] = {};
  check("TIOCGWINSZ", dioctl(slave, 0x40087468, got) == 0);
  check("40 x 120", got[0] == 40 && got[1] == 120);

  // Raw: a byte typed at the master reaches the slave as it is.
  check("typed", write(master, "\r", 1) == 1);
  pollfd p = {slave, POLLIN, 0};
  char c = 0;
  check("readable", poll(&p, 1, 2000) == 1 && read(slave, &c, 1) == 1 && c == '\r');

  // The foreground group is the guest's (bsd.cpp keeps it by the terminal's key, the same
  // for the master and its slave); a descriptor that is no terminal is ENOTTY.
  int group = 0;
  check("TIOCGPGRP is the caller's", !idroid::tty::ioctl(slave, 0x40047477, &group, &group));
  check("one key for the master and its slave",
        idroid::tty::key(master) && idroid::tty::key(master) == idroid::tty::key(slave));
  // /dev/tty is the terminal it stands for (dash keeps it open for its jobs; keyed as
  // itself, one shell's foreground group was every shell's): a child that takes the slave
  // as its controlling terminal finds the slave's key there, or kControlling where the
  // host will not say (bsd.cpp then asks proc::ctty).
  pid_t child = fork();
  if (child == 0) {
    if (setsid() < 0 || ioctl(slave, TIOCSCTTY, 0) < 0) _exit(2);
    int tty = open("/dev/tty", O_RDWR);
    if (tty < 0) _exit(3);
    const uint64_t k = idroid::tty::key(tty);
    _exit(k == idroid::tty::key(slave) || k == idroid::tty::kControlling ? 0 : 4);
  }
  int st = -1;
  check("fork", child > 0 && waitpid(child, &st, 0) == child);
  if (WIFEXITED(st) && WEXITSTATUS(st) == 2) printf("ttytest: no TIOCSCTTY here: /dev/tty skipped\n");
  else check("/dev/tty is its terminal's key", WIFEXITED(st) && WEXITSTATUS(st) == 0);

  int pipefd[2];
  check("pipe", pipe(pipefd) == 0);
  check("TIOCGETA on a pipe is ENOTTY", dioctl(pipefd[0], 0x40487413, &t) == ENOTTY);
  check("a pipe has no key", idroid::tty::key(pipefd[0]) == 0);
  check("not a terminal ioctl", !idroid::tty::ioctl(slave, 0x4004667f /* FIONREAD */, &group, &group));

  printf(failures ? "ttytest: %d FAILED\n" : "ttytest: ok\n", failures);
  return failures ? 1 : 0;
}
