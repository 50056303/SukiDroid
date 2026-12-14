// SPDX-License-Identifier: GPL-3.0-or-later

// Logging that is safe to call from the trap handler: formats into a stack buffer and
// writes it with one write(2). No allocation.
#pragma once
#include <cstdarg>
#include <cstddef>
#include <cstdint>

namespace idroid {

enum class Log : uint32_t {
  kTrap = 1u << 0,     // every trap with arguments and result
  kMissing = 1u << 1,  // unimplemented traps, sysctls, MIG routines
  kLoad = 1u << 2,     // loader decisions
  kVm = 1u << 3,       // address space changes
  kPath = 1u << 4,     // guest path resolution
  kEnter = 1u << 5,    // every trap at entry (to see calls that block)
  kCaller = 1u << 6,   // with trap: the guest return address of each call
  kFrames = 1u << 7,   // the display: swaps a second (the GPU's and the CPU's pictures) and how
                       // long each waited for its picture;
                       // a moving finger's samples a second and how they were spaced
};

extern uint32_t g_log_mask;
// --only PROG,PROG: the detailed kinds (trap, enter, vm, path) only in these programs.
extern char g_log_only[256];
uint32_t g_log_full_mask();
// --oslog PROG,PROG: these programs' os_log in the kernel log. Each is started with
// OS_ACTIVITY_DT_MODE=1 (guest_env), which has libsystem_trace write every message to stderr
// as well, and what such a process writes to its stdout and stderr is logged ("[pid N name]
// ..."), wherever the descriptors lead (a launchd job's go to /dev/null).
extern char g_oslog_only[256];
// --oslog-level info|debug: those programs' info (or info and debug) messages as well, which
// libsystem_trace leaves out unless OS_ACTIVITY_MODE asks for them ("OS_ACTIVITY_MODE=info",
// or "" for the default messages only).
extern char g_oslog_level_env[40];
extern bool g_oslog_on;  // this process's program is one of them
bool program_listed(const char* list, const char* base);
// Logs what this process (guest pid `pid`) writes to fd 1 or 2 (`len` bytes at `text`)
// where g_oslog_on.
void oslog_write(int pid, int fd, const char* text, size_t len);
// Called when a process takes on a program: applies --only and --oslog.
void log_program(const char* base);
// The kernel's own log descriptor (a dup of the host stderr at a high number); the guest
// cannot close or replace it.
inline constexpr int kLogFd = 1000;
void log_init();
// True if fd / host path is the kernel log's file (the guest must not truncate it).
bool is_log_file(int fd, const char* path = nullptr);
inline bool log_on(Log l) { return (g_log_mask & static_cast<uint32_t>(l)) != 0; }

void logf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void vlogf(const char* fmt, va_list ap);
[[noreturn]] void fatal(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

}  // namespace idroid

#define ILOG(kind, ...)                                     \
  do {                                                      \
    if (::idroid::log_on(::idroid::Log::kind)) ::idroid::logf(__VA_ARGS__); \
  } while (0)
