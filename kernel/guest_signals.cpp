// SPDX-License-Identifier: GPL-3.0-or-later

// Guest signals (guest_signals.h).
#include "guest_signals.h"

#include <sys/wait.h>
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

namespace idroid::gsig {
namespace {

namespace d = idroid::darwin;
using trap::Ctx;
using trap::Sys;

constexpr int kSigKill = 9, kSigStop = 17, kSigChld = 20;
constexpr uint32_t kUnblockable = (1u << (kSigKill - 1)) | (1u << (kSigStop - 1));
constexpr uint64_t kSigDfl = 0, kSigIgn = 1;
constexpr int32_t kSaResethand = 0x4, kSaNodefer = 0x10, kSaSiginfo = 0x40;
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

// Whether a child of this process has ended and can be reaped. XNU raises SIGCHLD then; a
// child posts it as it exits, a moment before its host process is gone, and a handler that
// reaped too soon found nothing and waited for good (zsh after `( clear )`).
bool child_reapable() {
  siginfo_t si;
  memset(&si, 0, sizeof si);
  return waitid(P_ALL, 0, &si, WEXITED | WNOHANG | WNOWAIT) == 0 && si.si_pid != 0;
}

// A pending signal the mask lets through that has a handler (0: none); SIGCHLD only once a
// child can be reaped (*early: it is pending, not yet). Pending signals whose action is to
// ignore them (SIG_IGN, or SIGCHLD's default) are dropped on the way.
int ready(uint32_t mask, bool* early = nullptr) {
  uint32_t pending = proc::pending_signals() & ~mask;
  while (pending) {
    const int sig = __builtin_ctz(pending) + 1;
    pending &= pending - 1;
    if (caught(sig) && sig == kSigChld && !child_reapable()) {
      if (early) *early = true;
      continue;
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
  }
  return Sys::ok();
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
  int early_waits = 0;
  for (;;) {
    std::atomic<uint32_t>* word = proc::pending_word();
    const uint32_t seen = word->load(std::memory_order_acquire);
    bool early = false;
    int sig = ready(mask, &early);
    // A SIGCHLD whose child is still going: wait a moment for it to be gone (2 ms at a time),
    // and after a second give it to the handler all the same.
    if (!sig && early && ++early_waits > 500 && caught(kSigChld)) sig = kSigChld;
    if (sig && c.th && proc::take_signal(sig)) {
      c.th->sigmask = saved;
      c.deliver_sig = sig;
      return Sys::fail(d::EINTR_);
    }
    // Nothing to enter yet: wait for a signal to be posted (with no handler at all, as a
    // dispatch_main thread, that is for good).
    shm::wait(word, seen, early ? 2000000 : -1);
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
      if (sigdefault & (1u << (sig - 1))) g_actions[sig] = Action{};
  if (flags & 0x8)
    if (ThreadHost* th = current_thread()) th->sigmask = sigmask & ~kUnblockable;
}

void on_exec() {
  for (Action& a : g_actions) {
    if (a.handler == kSigIgn) continue;
    a = Action{};
  }
}

}  // namespace idroid::gsig
