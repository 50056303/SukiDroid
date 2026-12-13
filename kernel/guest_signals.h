// SPDX-License-Identifier: GPL-3.0-or-later

// Guest signals, as XNU's sendsig and sigreturn deliver them (bsd/dev/arm/unix_signal.c):
// handlers kept as sigaction sets them, a mask per thread (sigprocmask, pthread_sigmask),
// and signals posted to a process (proc.cpp: a child's exit is SIGCHLD to its parent)
// delivered to their handler where the guest makes a call. The thread's registers go into
// a Darwin signal frame on its stack, and it enters the handler's trampoline (_sigtramp),
// which calls the handler and then sigreturn, which takes them back. sigsuspend waits for
// one. A job-control shell waits for its children so (zsh printed no prompt without).
// Host signals (^C at a terminal) keep the host's action.
#pragma once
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

}  // namespace idroid::gsig
