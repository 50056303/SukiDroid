// SPDX-License-Identifier: GPL-3.0-or-later

// Guest signals, as XNU's sendsig and sigreturn deliver them (bsd/dev/arm/unix_signal.c):
// handlers kept as sigaction sets them, a mask per thread (sigprocmask, pthread_sigmask),
// and signals posted to a process (proc.cpp: a child's exit is SIGCHLD to its parent)
// delivered to their handler where the guest makes a call. The thread's registers go into
// a Darwin signal frame on its stack, and it enters the handler's trampoline (_sigtramp),
// which calls the handler and then sigreturn, which takes them back. sigsuspend waits for
// one. A job-control shell waits for its children so (zsh printed no prompt without).
// A terminal's signals (^C, ^Z, a resize) and those processes send each other come as host
// signals: where the guest catches one, its host handler posts it (host_signal); where the
// guest ignores one, so does the host; else the host's default action is XNU's.
#pragma once
#include <signal.h>

#include <cstdint>

#include "trap.h"

namespace idroid::gsig {

trap::Sys sigaction(const uint64_t* a);
trap::Sys sigprocmask(trap::Ctx& c, int how, uint64_t set, uint64_t oset);
trap::Sys sigpending(const uint64_t* a);
// Waits for a signal the mask a[0] lets through and has a handler: EINTR, with the handler
// entered on the way out (Ctx::deliver_sig).
trap::Sys sigsuspend(trap::Ctx& c, const uint64_t* a);
// Takes back the registers a signal frame saved (sets Ctx::restored).
trap::Sys sigreturn(trap::Ctx& c, const uint64_t* a);

// At the end of a call, the result written: enters the handler of one pending signal the
// thread does not block, if any.
void deliver_pending(trap::Ctx& c);
// exec: caught signals go back to their default action; ignored ones stay ignored.
void on_exec();
// posix_spawn's child: POSIX_SPAWN_SETSIGDEF (0x4) and POSIX_SPAWN_SETSIGMASK (0x8).
void spawn_attrs(short flags, uint32_t sigdefault, uint32_t sigmask);

// Whether the guest catches or ignores a signal (Darwin's number): not its default action.
bool handles(int sig);
// A host signal whose host handler is the guest's (one the guest catches): host_signal,
// from the signal entry (async-signal-safe), posts it to this process.
bool forwarded(int host_sig);
void host_signal(int host_sig, const siginfo_t* si);
// Adds those host signals to a set: the kernel's own threads block them, so that one
// reaches a guest thread, whose call it ends (EINTR) as XNU's would.
void block_mirrored(sigset_t* set);

}  // namespace idroid::gsig
