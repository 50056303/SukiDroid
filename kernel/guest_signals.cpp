// SPDX-License-Identifier: GPL-3.0-or-later

// Guest signals (guest_signals.h).
#include "guest_signals.h"

#include <signal.h>
#include <ucontext.h>

#include <atomic>
#include <cstddef>
#include <cstring>

#include "darwin.h"
#include "log.h"
#include "proc.h"
#include "shm.h"
#include "signals.h"
#include "vm.h"

extern "C" void idroid_signal_entry(int, siginfo_t*, void*);

namespace idroid::gsig {
namespace {

namespace d = idroid::darwin;
using trap::Ctx;
using trap::Sys;

constexpr int kSigKill = 9, kSigStop = 17, kSigChld = 20;
constexpr uint32_t kUnblockable = (1u << (kSigKill - 1)) | (1u << (kSigStop - 1));
constexpr uint64_t kSigDfl = 0, kSigIgn = 1;
constexpr int32_t kSaRestart = 0x2, kSaResethand = 0x4, kSaNodefer = 0x10, kSaSiginfo = 0x40;
constexpr uint64_t kUcTrad = 1, kUcFlavor = 30;  // _sigtramp's infostyle

// struct __sigaction as the guest's sigaction gives it: the handler, the trampoline
// (_sigtramp) the kernel enters, the mask during the handler, the flags. Per process: fork
// keeps them, exec resets them (on_exec).
struct Action {
  uint64_t handler, tramp;
  uint32_t mask;
  int32_t flags;
};
Action g_actions[32];

bool caught(int sig) { return g_actions[sig].handler > kSigIgn && g_actions[sig].tramp; }

// Signals whose guest action the host keeps too: those a terminal sends (^C, ^\, ^Z, a
// resize, a hangup) and those processes send each other (kill, which goes through the
// host). Their host handler posts them as guest signals (host_signal); where the guest
// ignores one, so does the host. Others keep the host's action (SIGPIPE: ignored, bsd.cpp).
constexpr int kMirrored[] = {1, 2, 3, 15, 18, 21, 22, 28, 30, 31};  // HUP INT QUIT TERM TSTP TTIN TTOU WINCH USR1 USR2

bool mirrored(int sig) {
  for (int m : kMirrored)
    if (m == sig) return true;
  return false;
}

void mirror(int sig) {
  if (!mirrored(sig)) return;
  struct sigaction sa;
  memset(&sa, 0, sizeof sa);
  sigemptyset(&sa.sa_mask);
  if (caught(sig)) {
    sa.sa_sigaction = idroid_signal_entry;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | ((g_actions[sig].flags & kSaRestart) ? SA_RESTART : 0);
  } else {
    sa.sa_handler = g_actions[sig].handler == kSigIgn ? SIG_IGN : SIG_DFL;
  }
  ::sigaction(proc::darwin_signal_to_linux(sig), &sa, nullptr);
}

// Signals the terminal sent (si_code SI_KERNEL): the host sends them to every process of
// the terminal's session, XNU to its foreground group only (ready drops the others).
std::atomic<uint32_t> g_from_tty;

// A Darwin signal frame (XNU's user_sigframe64): siginfo, ucontext, mcontext.
struct SigInfo {  // user64_siginfo_t, 104 bytes
  int32_t signo, err, code, pid;
  uint32_t uid;
  int32_t status;
  uint64_t addr, value, band;
  uint64_t pad[7];
};
struct UContext {  // user_ucontext64, 56 bytes
  int32_t onstack;
  uint32_t sigmask;
  uint64_t ss_sp, ss_size;
  int32_t ss_flags, pad;
  uint64_t link, mcsize, mcontext;
};
struct MContext {  // mcontext64: exception state, thread state, NEON state (816 bytes)
  uint64_t far;
  uint32_t esr, exception;
  uint64_t x[29], fp, lr, sp, pc;
  uint32_t cpsr, flags;
  __uint128_t v[32];
  uint32_t fpsr, fpcr;
  uint64_t pad;
};
static_assert(sizeof(SigInfo) == 104 && sizeof(UContext) == 56 && sizeof(MContext) == 816);
struct Frame {
  SigInfo info;
  UContext uctx;
  MContext mctx;
};
static_assert(offsetof(Frame, mctx) % 16 == 0);

// A function pointer without its pointer-authentication signature, as a pc: XPACLRI, a
// hint (no pauth target needed to build it, a no-op on a core without), strips x30's.
uint64_t strip(uint64_t p) {
  register uint64_t lr asm("x30") = p;
  asm volatile("hint #7" : "+r"(lr));
  return lr;
}

// Enters the handler of sig: the registers as the call leaves them go into a frame below
// the guest's stack (and Apple's 128-byte red zone), and the thread goes to the trampoline
// with XNU's arguments. The frame keeps restore as the mask for sigreturn to put back.
void enter(Ctx& c, int sig, uint32_t restore) {
  const Action a = g_actions[sig];
  auto& m = c.uc->uc_mcontext;
  const uint64_t frame = (m.sp - 128 - sizeof(Frame)) & ~15ull;
  if (!vm::range_in_guest(frame, sizeof(Frame))) {
    ILOG(kMissing, "signal %d: no room for its frame below sp %#llx", sig, (unsigned long long)m.sp);
    return;
  }
  Frame f;
  memset(&f, 0, sizeof f);
  f.info.signo = sig;
  if (sig == kSigChld) f.info.code = 1;  // CLD_EXITED
  f.uctx.sigmask = restore;
  f.uctx.mcsize = sizeof(MContext);
  f.uctx.mcontext = frame + offsetof(Frame, mctx);
  for (int i = 0; i < 29; ++i) f.mctx.x[i] = m.regs[i];
  f.mctx.fp = m.regs[29];
  f.mctx.lr = m.regs[30];
  f.mctx.sp = m.sp;
  f.mctx.pc = m.pc;
  f.mctx.cpsr = static_cast<uint32_t>(m.pstate);
  memcpy(reinterpret_cast<void*>(frame), &f, sizeof f);

  c.th->sigmask = (restore | a.mask | ((a.flags & kSaNodefer) ? 0 : 1u << (sig - 1))) & ~kUnblockable;
  if (a.flags & kSaResethand) g_actions[sig] = Action{};
  m.regs[0] = a.handler;
  m.regs[1] = (a.flags & kSaSiginfo) ? kUcFlavor : kUcTrad;
  m.regs[2] = static_cast<uint64_t>(sig);
  m.regs[3] = frame + offsetof(Frame, info);
  m.regs[4] = frame + offsetof(Frame, uctx);
  m.regs[5] = frame + offsetof(Frame, uctx);  // the token sigreturn is given back
  m.sp = frame;
  m.pc = strip(a.tramp);
  ILOG(kTrap, "  signal %d: handler %#llx through %#llx, frame %#llx", sig, (unsigned long long)a.handler,
       (unsigned long long)m.pc, (unsigned long long)frame);
}

// A pending signal the mask lets through that has a handler (0: none). Pending signals
// whose action is to ignore them (SIG_IGN, or SIGCHLD's default) are dropped on the way.
int ready(uint32_t mask) {
  uint32_t pending = proc::pending_signals() & ~mask;
  while (pending) {
    const int sig = __builtin_ctz(pending) + 1;
    pending &= pending - 1;
    const uint32_t bit = 1u << (sig - 1);
    if (caught(sig) && (g_from_tty.fetch_and(~bit, std::memory_order_acq_rel) & bit)) {
      const uint64_t tty = proc::ctty();
      const int32_t fg = tty ? proc::tty_pgrp(tty) : 0;
      if (fg && fg != proc::pgid_of(0)) {  // a background group's: not this process's
        proc::take_signal(sig);
        continue;
      }
    }
    if (caught(sig)) return sig;
    if (g_actions[sig].handler == kSigIgn || (g_actions[sig].handler == kSigDfl && sig == kSigChld))
      proc::take_signal(sig);
  }
  return 0;
}

}  // namespace

Sys sigaction(const uint64_t* a) {
  const int sig = static_cast<int>(a[0]);
  if (sig <= 0 || sig >= 32) return Sys::fail(d::EINVAL_);
  if (a[2]) {  // struct sigaction: handler, mask, flags
    struct { uint64_t handler; uint32_t mask; int32_t flags; } old = {g_actions[sig].handler, g_actions[sig].mask,
                                                                      g_actions[sig].flags};
    if (!trap::copy_out(a[2], &old, sizeof old)) return Sys::fail(d::EFAULT_);
  }
  if (a[1]) {  // struct __sigaction: handler, trampoline, mask, flags
    if (sig == kSigKill || sig == kSigStop) return Sys::fail(d::EINVAL_);
    Action n;
    if (!trap::copy_in(&n, a[1], sizeof n)) return Sys::fail(d::EFAULT_);
    n.mask &= ~kUnblockable;
    g_actions[sig] = n;
    mirror(sig);
  }
  return Sys::ok();
}

bool handles(int sig) { return sig > 0 && sig < 32 && (g_actions[sig].handler == kSigIgn || caught(sig)); }

bool forwarded(int host_sig) {
  const int sig = proc::linux_signal_to_darwin(host_sig);  // (Linux's own come back as they are)
  return sig > 0 && sig < 32 && mirrored(sig) && proc::darwin_signal_to_linux(sig) == host_sig;
}

void host_signal(int host_sig, const siginfo_t* si) {
  const int sig = proc::linux_signal_to_darwin(host_sig);
  const uint32_t bit = 1u << (sig - 1);
  if (si && si->si_code == SI_KERNEL) g_from_tty.fetch_or(bit, std::memory_order_acq_rel);
  else g_from_tty.fetch_and(~bit, std::memory_order_acq_rel);
  proc::post_own_signal(sig);
}

void block_mirrored(sigset_t* set) {
  for (int m : kMirrored) sigaddset(set, proc::darwin_signal_to_linux(m));
}

Sys sigprocmask(Ctx& c, int how, uint64_t set, uint64_t oset) {
  if (!c.th) return Sys::ok();
  const uint32_t old = c.th->sigmask;
  if (set) {
    uint32_t s;
    if (!trap::copy_in(&s, set, sizeof s)) return Sys::fail(d::EFAULT_);
    switch (how) {
      case 1: c.th->sigmask |= s; break;   // SIG_BLOCK
      case 2: c.th->sigmask &= ~s; break;  // SIG_UNBLOCK
      case 3: c.th->sigmask = s; break;    // SIG_SETMASK
      default: return Sys::fail(d::EINVAL_);
    }
    c.th->sigmask &= ~kUnblockable;
  }
  if (oset && !trap::copy_out(oset, &old, sizeof old)) return Sys::fail(d::EFAULT_);
  return Sys::ok();
}

Sys sigpending(const uint64_t* a) {
  const uint32_t pending = proc::pending_signals();
  if (a[0] && !trap::copy_out(a[0], &pending, sizeof pending)) return Sys::fail(d::EFAULT_);
  return Sys::ok();
}

Sys sigsuspend(Ctx& c, const uint64_t* a) {
  const uint32_t mask = static_cast<uint32_t>(a[0]) & ~kUnblockable;
  const uint32_t saved = c.th ? c.th->sigmask : 0;
  if (c.th) c.th->sigmask = mask;
  for (;;) {
    std::atomic<uint32_t>* word = proc::pending_word();
    const uint32_t seen = word->load(std::memory_order_acquire);
    if (const int sig = ready(mask); sig && c.th && proc::take_signal(sig)) {
      c.th->sigmask = saved;
      c.deliver_sig = sig;
      return Sys::fail(d::EINTR_);
    }
    // Nothing to enter yet: wait for a signal to be posted (with no handler at all, as a
    // dispatch_main thread, that is for good). A child a host signal ended (^C at a
    // terminal) says nothing itself: while there are children, look for such ones now and
    // then (poll_children posts their SIGCHLD), or a shell waits for good on a job ^C ended.
    shm::wait(word, seen, proc::poll_children() ? 100000000 : -1);
  }
}

Sys sigreturn(Ctx& c, const uint64_t* a) {
  UContext u;
  MContext mc;
  if (!a[0] || !trap::copy_in(&u, a[0], sizeof u) || !u.mcontext ||
      !trap::copy_in(&mc, u.mcontext, offsetof(MContext, v)))
    return Sys::fail(d::EINVAL_);
  auto& m = c.uc->uc_mcontext;
  for (int i = 0; i < 29; ++i) m.regs[i] = mc.x[i];
  m.regs[29] = mc.fp;
  m.regs[30] = mc.lr;
  m.sp = mc.sp;
  m.pc = mc.pc;
  constexpr uint64_t kNzcv = 0xF0000000ull;
  m.pstate = (m.pstate & ~kNzcv) | (mc.cpsr & kNzcv);
  if (c.th) c.th->sigmask = u.sigmask & ~kUnblockable;
  c.restored = true;
  return Sys::ok();
}

void deliver_pending(Ctx& c) {
  if (!c.th) return;
  if (c.deliver_sig) {  // taken by the call (sigsuspend), whose mask the frame restores
    enter(c, c.deliver_sig, c.th->sigmask);
    return;
  }
  if (!proc::pending_signals()) return;
  const int sig = ready(c.th->sigmask);
  if (sig && proc::take_signal(sig)) enter(c, sig, c.th->sigmask);
}

void spawn_attrs(short flags, uint32_t sigdefault, uint32_t sigmask) {
  if (flags & 0x4)
    for (int sig = 1; sig < 32; ++sig)
      if (sigdefault & (1u << (sig - 1))) g_actions[sig] = Action{}, mirror(sig);
  if (flags & 0x8)
    if (ThreadHost* th = current_thread()) th->sigmask = sigmask & ~kUnblockable;
}

void on_exec() {
  for (Action& a : g_actions) {
    if (a.handler == kSigIgn) continue;
    a = Action{};
  }
  for (int m : kMirrored) mirror(m);
}

}  // namespace idroid::gsig
