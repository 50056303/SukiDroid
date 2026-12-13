// SPDX-License-Identifier: GPL-3.0-or-later

#include "proc.h"

#include "battery.h"
#include "gpu.h"
#include "hostlink.h"
#include "identity.h"
#include "iokit.h"
#include "iosurface.h"

#include <fcntl.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "commpage.h"
#include "darwin.h"
#include "guest_signals.h"
#include "ipc.h"
#include "kevent.h"
#include "loader.h"
#include "log.h"
#include "path.h"
#include "shm.h"
#include "signals.h"
#include "threads.h"
#include "vm.h"

namespace idroid {
extern char g_exe_path[1024];
}

namespace idroid::proc {
const char* g_guest_env[16];
int g_nguest_env = 0;
const char* g_panel_env = nullptr;
namespace {

namespace d = idroid::darwin;
constexpr int kMaxProcs = 512;

pid_t fork_guest() {
  battery::before_fork();
  hostlink::battery_before_fork();
  hostlink::volume_before_fork();
  pid_t child = ::fork();
  const int saved_errno = errno;
  hostlink::volume_after_fork(child == 0);
  hostlink::battery_after_fork(child == 0);
  battery::after_fork(child == 0);
  errno = saved_errno;
  return child;
}

struct Proc {
  bool used;
  bool exited;
  int32_t pid;
  int32_t ppid;
  int32_t host_pid;
  int32_t task;
  int32_t status;
  int32_t suspend_count;          // > 0: held before entering guest code
  std::atomic<uint32_t> suspend_seq;
  uint32_t execs;                 // EVFILT_PROC: images entered (NOTE_EXEC)
  uint32_t forks;                 // children created (NOTE_FORK)
  char path[256];
  ExecImage image;                // the file the executable was mapped from (see proc.h)
  uint64_t dyld_info, dyld_info_size;  // dyld_all_image_infos (set_dyld_info)
  char comm[17];                  // the executable's name (p_comm, MAXCOMLEN), from its full path
  Cred cred;                      // inherited by spawned children
  uint32_t persona;               // kNoPersona, or the persona it was spawned into (inherited)
  bool task_gone;                 // its task (port space) has been destroyed
  bool sandboxed;                 // a sandbox profile was applied to it (inherited); see set_sandboxed
  int32_t pgid, sid;              // process group and session (inherited; 0 is kProcessGroup)
  uint64_t ctty;                  // controlling terminal, a tty.cpp key (inherited; 0: none)
  std::atomic<uint32_t> pending;  // guest signals posted to it (bit sig - 1), not yet taken
  char container[512];            // sandbox data container path, if containerized
};

struct Table {
  shm::Lock lock;
  std::atomic<uint32_t> events;  // bumped on every exec, fork and exit (EVFILT_PROC)
  void* slots[8];                // shared kernel objects other modules keep (by name below)
  int32_t next_pid;
  Proc procs[kMaxProcs];  // a slot stays taken until the process is reaped
  struct { uint64_t tty; int32_t pgrp; } ttys[32];  // terminals' foreground groups (tcsetpgrp)
};

Table* g;
int g_self = 0;  // slot (== task) of this process

Proc& self() { return g->procs[g_self]; }

// This process's host descriptor on its executable (ExecImage::fd), at a number the guest
// does not reach (its descriptors stay below 1024). A fork's child inherits it with the image.
constexpr int kImageFdFloor = 2000;
int g_image_fd = -1;

// At exec: holds the executable at guest path `gpath` open and records which file it is,
// for csops to read its signature from that file for as long as the process runs.
void hold_image(const char* gpath) {
  ExecImage img = {};
  img.host_pid = getpid();
  img.fd = -1;
  char hp[path::kMax];
  int fd = path::resolve(gpath, true, hp) == 0 ? open(hp, O_RDONLY | O_CLOEXEC) : -1;
  struct stat st;
  if (fd >= 0 && fstat(fd, &st) == 0) {
    img.dev = st.st_dev;
    img.ino = st.st_ino;
    img.size = static_cast<uint64_t>(st.st_size);
    img.mtime_ns = static_cast<int64_t>(st.st_mtim.tv_sec) * 1000000000 + st.st_mtim.tv_nsec;
    img.fd = fcntl(fd, F_DUPFD_CLOEXEC, kImageFdFloor);
  }
  if (fd >= 0) close(fd);
  if (g_image_fd >= 0) close(g_image_fd);
  g_image_fd = img.fd;
  shm::Hold h(g->lock);
  self().image = img;
}

// p_comm as XNU sets it at exec: the last component of the full path, before `path` may
// cut it off.
void set_comm(Proc& p, const char* full_path) {
  const char* base = strrchr(full_path, '/');
  snprintf(p.comm, sizeof p.comm, "%s", base ? base + 1 : full_path);
}

// An exec of a running process (not a spawned child's first image): NOTE_EXEC.
void note_exec() {
  {
    shm::Hold h(g->lock);
    self().execs++;
  }
  shm::wake_all(&g->events);
}

Proc* by_pid(int32_t pid) {
  for (auto& p : g->procs)
    if (p.used && p.pid == pid) return &p;
  return nullptr;
}

// posix_spawn's persona attributes (_posix_spawn_persona_info: id, flags, uid, gid): the
// process enters the persona, with the ids the flags name (POSIX_SPAWN_PERSONA_UID/GID).
void adopt_persona(Proc& p, const uint32_t* info) {
  p.persona = info[0];
  if (info[1] & 0x10000) p.cred.ruid = p.cred.euid = p.cred.svuid = info[2];
  if (info[1] & 0x20000) p.cred.rgid = p.cred.egid = p.cred.svgid = info[3];
}

Proc* by_host_pid(int32_t hp) {
  for (auto& p : g->procs)
    if (p.used && p.host_pid == hp) return &p;
  return nullptr;
}

// Copies a NULL-terminated guest string array into the host heap.
// True when --only names this program (or is not given).
bool only_matches(const char* gpath) {
  if (!g_log_only[0]) return true;
  const char* base = strrchr(gpath, '/');
  base = base ? base + 1 : gpath;
  size_t n = strlen(base);
  for (const char* p = g_log_only; *p;) {
    const char* e = strchr(p, ',');
    size_t len = e ? static_cast<size_t>(e - p) : strlen(p);
    if (len == n && strncmp(p, base, n) == 0) return true;
    p += len + (e ? 1 : 0);
  }
  return false;
}

// The strings added to a program's environment, into `out` (room for kGuestEnvMax): the
// --guest-env ones, or none of them when --only names other programs (some daemons do not
// survive a changed environment), the panel's, which every program gets, and os_log on
// stderr (at --oslog-level's level) for the programs --oslog names. Returns how many.
int guest_env(const char* gpath, const char** out) {
  int n = 0;
  {
    const char* base = strrchr(gpath, '/');
    if (g_oslog_only[0] && program_listed(g_oslog_only, base ? base + 1 : gpath)) {
      out[n++] = "OS_ACTIVITY_DT_MODE=1";
      if (g_oslog_level_env[0]) out[n++] = g_oslog_level_env;
    }
  }
  if (only_matches(gpath))
    for (int i = 0; i < g_nguest_env; ++i) {
      // A later --guest-env of the same name replaces this one (ikernel.args, which follows
      // the app's options, overrides them): a guest's getenv finds the first of a name.
      const char* eq = strchr(g_guest_env[i], '=');
      size_t len = eq ? static_cast<size_t>(eq - g_guest_env[i]) + 1 : strlen(g_guest_env[i]) + 1;
      bool replaced = false;
      for (int j = i + 1; j < g_nguest_env && !replaced; ++j)
        replaced = strncmp(g_guest_env[i], g_guest_env[j], len) == 0;
      if (!replaced) out[n++] = g_guest_env[i];
    }
  if (g_panel_env) out[n++] = g_panel_env;
  return n;
}

// `extra`: strings appended to the copy (--guest-env, for every program's environment).
char** copy_strings(uint64_t arr, const char* const* extra = nullptr, int nextra = 0) {
  const uint64_t* v = reinterpret_cast<const uint64_t*>(arr);
  size_t n = 0;
  while (v && v[n]) ++n;
  char** r = static_cast<char**>(calloc(n + nextra + 1, sizeof(char*)));
  for (size_t i = 0; i < n; ++i) r[i] = strdup(reinterpret_cast<const char*>(v[i]));
  for (int i = 0; i < nextra; ++i) r[n + i] = strdup(extra[i]);
  return r;
}

const int kSigMap[][2] = {  // Darwin, Linux (those that differ)
    {7, 0} /*SIGEMT*/, {10, SIGBUS}, {12, SIGSYS}, {16, SIGURG}, {17, SIGSTOP}, {18, SIGTSTP},
    {19, SIGCONT}, {20, SIGCHLD}, {23, SIGIO}, {29, 0} /*SIGINFO*/, {30, SIGUSR1}, {31, SIGUSR2},
    {21, SIGTTIN}, {22, SIGTTOU}, {24, SIGXCPU}, {25, SIGXFSZ}, {26, SIGVTALRM}, {27, SIGPROF},
    {28, SIGWINCH}};

int wait_status_to_darwin(int st) {
  if (WIFSIGNALED(st)) return (st & ~0x7f) | (linux_signal_to_darwin(WTERMSIG(st)) & 0x7f);
  if (WIFSTOPPED(st)) return (linux_signal_to_darwin(WSTOPSIG(st)) << 8) | 0x7f;
  return st;
}

}  // namespace

int darwin_signal_to_linux(int sig) {
  for (auto& m : kSigMap)
    if (m[0] == sig) return m[1];
  return sig;
}

int linux_signal_to_darwin(int sig) {
  for (auto& m : kSigMap)
    if (m[1] == sig && m[1]) return m[0];
  return sig;
}

namespace {
const char* const kSlotNames[8] = {"personas", "fileports"};
}

void* shared_slot(const char* name, size_t size) {
  for (int i = 0; i < 8; ++i)
    if (kSlotNames[i] && strcmp(kSlotNames[i], name) == 0) {
      // Made by the first process (before any fork), so every process has the same pointer.
      if (!g->slots[i]) g->slots[i] = shm::alloc(size);
      return g->slots[i];
    }
  return nullptr;
}

void init_first(int32_t pid) {
  g = shm::make<Table>();
  g->next_pid = pid + 1;
  shared_slot("personas", 32 * 1024);
  shared_slot("fileports", 64 * 1024);
  Proc& p = g->procs[0];
  p.used = true;
  p.pid = pid;
  p.ppid = 0;
  p.pgid = p.sid = pid;
  p.host_pid = getpid();
  p.task = 0;
  p.persona = kNoPersona;
  g_self = 0;
}

int32_t self_pid() { return self().pid; }

std::atomic<uint32_t>* events_word() { return g ? &g->events : nullptr; }

bool event_state(int32_t pid, uint32_t* execs, uint32_t* forks, bool* exited, int32_t* status) {
  shm::Hold h(g->lock);
  Proc* p = by_pid(pid);
  if (!p) return false;
  *execs = p->execs;
  *forks = p->forks;
  *exited = p->exited;
  *status = p->status;
  return true;
}

int task_of_pid(int32_t pid) {
  Proc* p = by_pid(pid);
  return p && !p->exited ? p->task : -1;
}

// A file that begins with "#!" and its first line: the interpreter that line names and the one
// argument it gives it (the rest of the line, its spaces trimmed), as XNU's exec reads a script
// (imgact_shell, a line within the first 512 bytes). False for any other file.
static bool script_interpreter(const char* host_path, std::string* interp, std::string* arg) {
  int fd = open(host_path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return false;
  char line[513];
  ssize_t n = read(fd, line, 512);
  close(fd);
  if (n < 3 || line[0] != '#' || line[1] != '!') return false;
  char* end = static_cast<char*>(memchr(line, '\n', static_cast<size_t>(n)));
  if (!end) return false;
  *end = 0;
  const char* p = line + 2;
  while (*p == ' ' || *p == '\t') ++p;
  const char* q = p;
  while (*q && *q != ' ' && *q != '\t') ++q;
  if (q == p) return false;
  interp->assign(p, static_cast<size_t>(q - p));
  while (*q == ' ' || *q == '\t') ++q;
  const char* e = q + strlen(q);
  while (e > q && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r')) --e;
  arg->assign(q, static_cast<size_t>(e - q));
  return true;
}

// Whether a file is an image exec loads: a Mach-O, thin or fat.
static bool macho_file(const char* host_path) {
  int fd = open(host_path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return false;
  uint8_t m[4] = {};
  ssize_t n = read(fd, m, 4);
  close(fd);
  if (n != 4) return false;
  uint32_t le = static_cast<uint32_t>(m[0]) | m[1] << 8 | m[2] << 16 | static_cast<uint32_t>(m[3]) << 24;
  return le == 0xfeedfacf || le == 0xfeedface || le == 0xbebafeca || le == 0xbfbafeca;  // MH_MAGIC(_64), FAT(_64)
}

// What exec answers for a file before it replaces anything (execve, posix_spawn): 0 for a Mach-O
// or a script whose interpreter is one; ENOEXEC for anything else, as XNU does (a shell then
// runs the file itself), and the interpreter's own error where it cannot be found.
static int exec_format(const char* host_path) {
  if (macho_file(host_path)) return 0;
  std::string interp, arg;
  if (!script_interpreter(host_path, &interp, &arg)) return d::ENOEXEC_;
  char hp[path::kMax];
  if (int e = path::resolve(interp.c_str(), true, hp)) return e;
  if (access(hp, X_OK) != 0) return d::err(errno);
  return macho_file(hp) ? 0 : d::ENOEXEC_;  // an interpreter is no script (XNU's are not either)
}

void exec_image(const char* path_in, const char* const* argv_in, const char* const* envp_in) {
  // Copy everything that may live in the old image first.
  char path_buf[1024];
  snprintf(path_buf, sizeof path_buf, "%s", path_in);
  int argc = 0, nenv = 0;
  while (argv_in && argv_in[argc]) ++argc;
  while (envp_in && envp_in[nenv]) ++nenv;
  char** argv = static_cast<char**>(calloc(argc + 1, sizeof(char*)));
  char** envp = static_cast<char**>(calloc(nenv + 1, sizeof(char*)));
  for (int i = 0; i < argc; ++i) argv[i] = strdup(argv_in[i]);
  for (int i = 0; i < nenv; ++i) envp[i] = strdup(envp_in[i]);
  {
    // A script runs as its interpreter, given the interpreter's argument (if the line has one),
    // the script's path and the arguments after the first: XNU's exec of a script.
    char hp[path::kMax];
    std::string interp, arg;
    if (path::resolve(path_buf, true, hp) == 0 && !macho_file(hp) && script_interpreter(hp, &interp, &arg)) {
      std::vector<char*> args{strdup(interp.c_str())};
      if (!arg.empty()) args.push_back(strdup(arg.c_str()));
      args.push_back(strdup(path_buf));
      for (int i = 1; i < argc; ++i) args.push_back(argv[i]);
      if (argc > 0) free(argv[0]);
      free(argv);
      argc = static_cast<int>(args.size());
      argv = static_cast<char**>(calloc(argc + 1, sizeof(char*)));
      for (int i = 0; i < argc; ++i) argv[i] = args[i];
      snprintf(path_buf, sizeof path_buf, "%s", interp.c_str());
    }
  }

  snprintf(g_exe_path, 1024, "%s", path_buf);
  snprintf(self().path, sizeof self().path, "%s", path_buf);
  set_comm(self(), path_buf);
  hold_image(path_buf);
  {
    // The host thread name shows the guest program in ps/top (15 characters).
    const char* base = strrchr(path_buf, '/');
    prctl(PR_SET_NAME, base ? base + 1 : path_buf, 0, 0, 0);
    log_program(base ? base + 1 : path_buf);
  }

  ILOG(kLoad, "exec %s: fd0 %s", path_buf, fcntl(0, F_GETFD) >= 0 ? "open" : "closed");
  gsig::on_exec();
  iosurface::reset();
  gpu::reset();
  loader::reset_and_map_shared_cache(loader::shared_cache_dir());
  commpage::install();
  loader::Image exe;
  if (int e = loader::map_executable(path_buf, &exe)) {
    logf("ikernel: cannot load %s: errno %d", path_buf, e);
    on_exit(127 << 8);
    _exit(127);
  }
  // The Sandbox policy puts a program into a sandbox as it is entered when its signature
  // names a profile, or when it is an app (those run in containers). "temporary-sandbox"
  // is the profile of daemons that have none of their own yet: it restricts nothing, and
  // such a process does not count as sandboxed (LaunchServices lets it map its database).
  static const char* const kProfileKeys[] = {"com.apple.private.sandbox.profile:embedded",
                                             "com.apple.private.sandbox.profile", "seatbelt-profiles"};
  bool profile = strstr(path_buf, "/var/containers/Bundle/Application/") != nullptr;
  char value[128];
  for (const char* key : kProfileKeys)
    if (trap::entitlement(path_buf, key, value, sizeof value) && strcmp(value, "temporary-sandbox")) profile = true;
  if (trap::entitlement(path_buf, "com.apple.private.security.container-required", value, sizeof value)) profile = true;
  if (profile) set_sandboxed();
  probes_enable(only_matches(path_buf));
  ThreadHost* th = current_thread();
  if (!th) th = thread_prepare();
  th->host_tid = static_cast<int32_t>(gettid());
  th->thread_port = ipc::kobject_port(mig::Kobj::kThread, 0);
  th->reply_port = 0;
  // An execve's call does not return to the old image: the thread is in no call.
  th->in_call = nullptr;
  th->call_state = 0;
  th->suspend_count = 0;
  th->stopped = 0;

  uint64_t lo, hi;
  uint64_t sp = loader::build_stack(exe, path_buf, argc, argv, envp, &lo, &hi, th->thread_port);
  loader::Image dyld;
  if (int e = loader::map_dylinker("/usr/lib/dyld", &dyld)) fatal("cannot load dyld: errno %d", e);
  set_dyld_info(dyld.all_image_info, dyld.all_image_info_size);

  // posix_spawn with START_SUSPENDED: hold until task_resume/pid_resume.
  while (true) {
    uint32_t seq = self().suspend_seq.load();
    if (__atomic_load_n(&self().suspend_count, __ATOMIC_ACQUIRE) <= 0) break;
    shm::wait(&self().suspend_seq, seq, -1);
  }

  ILOG(kLoad, "exec %s: dyld %#llx sp %#llx", path_buf, (unsigned long long)dyld.entry,
       (unsigned long long)sp);
  threads::GuestRegs r{};
  r.pc = dyld.entry;
  r.sp = sp;
  idroid_enter_guest_regs(&r.x[0]);
}

void on_exit(int status) {
  if (!g) return;
  if (self().pid == 1 || log_on(Log::kLoad))
    logf("ikernel: pid %d (%s) exits, status %#x", self().pid, self().path, status);
  int32_t parent;
  {
    shm::Hold h(g->lock);
    self().status = status;
    self().exited = true;  // its task slot may be reused; the entry waits for the reaper
    parent = self().ppid;
  }
  shm::wake_all(&g->events);
  if (parent > 0) post_signal(parent, 20);  // SIGCHLD
  ipc::task_destroy(self().task);
  self().task_gone = true;
}

// A process that is killed (SIGKILL from another guest, from Android, a crash inside the
// kernel) never gets to say so. Its parent finds out here: called from time to time in
// every process that has children, it marks those that have died exited (EVFILT_PROC
// then tells the guest, which reaps them) and ends their tasks. Returns whether this
// process has children that run.
bool poll_children() {
  struct Child { int slot; pid_t host; };
  static thread_local Child kids[kMaxProcs];
  int n = 0;
  {
    shm::Hold h(g->lock);
    for (int k = 0; k < kMaxProcs; ++k) {
      Proc& p = g->procs[k];
      if (!p.used || p.exited || p.ppid != self().pid || p.host_pid <= 0) continue;
      kids[n++] = {k, p.host_pid};
    }
  }
  bool running = false;
  for (int i = 0; i < n; ++i) {
    siginfo_t si{};
    // WNOWAIT: the guest's wait4 collects it.
    if (waitid(P_PID, static_cast<id_t>(kids[i].host), &si, WEXITED | WNOHANG | WNOWAIT) != 0 || si.si_pid == 0) {
      running = true;
      continue;
    }
    int task = -1;
    {
      shm::Hold h(g->lock);
      Proc& p = g->procs[kids[i].slot];
      if (!p.used || p.exited || p.host_pid != kids[i].host) continue;  // said so itself meanwhile
      // It ended without saying so: by a signal of the host's (the guest's own faults and
      // exits are reported by the process itself).
      logf("ikernel: pid %d (%s, host %d) ended without notice: %s %d", p.pid, p.path, kids[i].host,
           si.si_code == CLD_EXITED ? "exit status" : "host signal", si.si_status);
      p.status = si.si_code == CLD_EXITED ? (si.si_status & 0xff) << 8 : linux_signal_to_darwin(si.si_status) & 0x7f;
      p.exited = true;
      if (!p.task_gone) { task = p.task; p.task_gone = true; }
    }
    if (task >= 0) ipc::task_destroy(task);
    shm::wake_all(&g->events);
    post_signal(self().pid, 20);  // SIGCHLD
  }
  return running;
}

// posix_spawn(pid_t* pid, const char* path, struct _posix_spawn_args_desc* adesc,
//             char** argv, char** envp)
trap::Sys posix_spawn(trap::Ctx& c, const uint64_t* a) {
  char hpath[path::kMax];
  const char* gpath = reinterpret_cast<const char*>(a[1]);
  if (int e = path::resolve(gpath, true, hpath)) return trap::Sys::fail(e);
  if (access(hpath, X_OK) != 0) return trap::Sys::fail(d::err(errno));
  if (int e = exec_format(hpath)) return trap::Sys::fail(e);

  short flags = 0;
  int32_t spawn_pgroup = 0;
  uint64_t fa = 0, pa = 0;
  uint32_t sigdefault = 0, sigmask = 0;
  uint32_t persona[4] = {};
  bool have_persona = false;
  bool spawn_sandbox = false;
  char spawn_container[512] = {};
  if (a[2]) {
    const uint64_t* desc = reinterpret_cast<const uint64_t*>(a[2]);
    uint64_t attr = desc[1];
    fa = desc[3];
    pa = desc[5];
    if (desc[6] >= 8 && desc[7]) {
      // _posix_spawn_mac_policy_extensions: {alloc, count, {policy name[128], data, length}...}.
      // Data for the "Sandbox" policy is sandbox_spawnattrs_t: container length at +0x0c and
      // null-terminated container path at +0x50 (_sandbox_spawnattrs_setcontainer).
      const uint8_t* mx = reinterpret_cast<const uint8_t*>(desc[7]);
      int32_t count;
      memcpy(&count, mx + 4, 4);
      for (int32_t i = 0; i < count && 8 + (i + 1) * 144ull <= desc[6]; ++i) {
        const uint8_t* ent = mx + 8 + i * 144ull;
        if (!strncmp(reinterpret_cast<const char*>(ent), "Sandbox", 128)) {
          spawn_sandbox = true;
          uint64_t sdata = 0, slen = 0;
          memcpy(&sdata, ent + 128, 8);
          memcpy(&slen, ent + 136, 8);
          if (sdata && slen > 0x50 && vm::range_in_guest(sdata, 0x51)) {
            uint32_t clen = 0;
            memcpy(&clen, reinterpret_cast<const void*>(sdata + 0x0c), 4);
            if (clen > 0 && clen < sizeof(spawn_container) && 0x50ull + clen <= slen &&
                vm::range_in_guest(sdata + 0x50, clen)) {
              memcpy(spawn_container, reinterpret_cast<const void*>(sdata + 0x50), clen);
              spawn_container[clen] = 0;
            } else {
              const char* cp = reinterpret_cast<const char*>(sdata + 0x50);
              if (cp[0] == '/') {
                uint64_t maxn = slen - 0x50;
                if (maxn >= sizeof(spawn_container)) maxn = sizeof(spawn_container) - 1;
                size_t n = strnlen(cp, static_cast<size_t>(maxn));
                memcpy(spawn_container, cp, n);
                spawn_container[n] = 0;
              }
            }
          }
        }
      }
    }
    if (desc[10] >= 16 && desc[11]) {
      // _posix_spawn_persona_info: id, flags, uid, gid, ...
      memcpy(persona, reinterpret_cast<void*>(desc[11]), 16);
      have_persona = true;
      ILOG(kLoad, "posix_spawn %s: persona id %u flags %#x uid %u gid %u", gpath, persona[0], persona[1],
           persona[2], persona[3]);
    }
    if (attr) {
      // _posix_spawnattr: psa_flags, padding, psa_sigdefault, psa_sigmask, psa_pgroup, ...
      memcpy(&flags, reinterpret_cast<void*>(attr), 2);
      memcpy(&sigdefault, reinterpret_cast<uint8_t*>(attr) + 4, 4);
      memcpy(&sigmask, reinterpret_cast<uint8_t*>(attr) + 8, 4);
      memcpy(&spawn_pgroup, reinterpret_cast<uint8_t*>(attr) + 12, 4);
    }
  }
  bool setexec = flags & 0x40;
  char** argv = copy_strings(a[3]);
  const char* added[kGuestEnvMax];
  const int nadded = guest_env(gpath, added);
  char** envp = copy_strings(a[4], added, nadded);
  if (!spawn_container[0] && envp) {
    // Fallback when launchd/runningboardd passes the app's Data container via
    // CFFIXED_USER_HOME or HOME without sandbox_spawnattrs_setcontainer.
    auto is_container_home = [](const char* v) {
      return strncmp(v, "/private/var/mobile/Containers/Data/", 36) == 0 ||
             strncmp(v, "/var/mobile/Containers/Data/", 28) == 0 ||
             strncmp(v, "/private/var/containers/Data/", 29) == 0;
    };
    const char* found = nullptr;
    for (char** s = envp; *s; ++s) {
      if (strncmp(*s, "CFFIXED_USER_HOME=", 18) == 0 && is_container_home(*s + 18)) {
        found = *s + 18;
        break;
      }
      if (!found && strncmp(*s, "HOME=", 5) == 0 && is_container_home(*s + 5)) found = *s + 5;
    }
    if (found) snprintf(spawn_container, sizeof spawn_container, "%s", found);
  }

  int32_t pid;
  int slot;   // the child's task
  int pslot;  // its process table slot
  if (setexec) {
    pid = self().pid;
    slot = self().task;
    pslot = g_self;
    if (have_persona) {
      shm::Hold h(g->lock);
      adopt_persona(self(), persona);
    }
    if (spawn_sandbox) self().sandboxed = true;
    if (spawn_container[0]) {
      shm::Hold h(g->lock);
      snprintf(self().container, sizeof self().container, "%s", spawn_container);
    }
  } else {
    shm::Hold h(g->lock);
    pslot = -1;
    for (int k = 0; k < kMaxProcs; ++k)
      if (!g->procs[k].used) { pslot = k; break; }
    if (pslot < 0) return trap::Sys::fail(d::EAGAIN_);
    pid = g->next_pid++;
    slot = ipc::task_create_for_spawn(pid, self().task);
    if (slot < 0) return trap::Sys::fail(d::EAGAIN_);
    Proc& p = g->procs[pslot];
    memset(static_cast<void*>(&p), 0, sizeof p);
    p.used = true;
    p.pid = pid;
    p.ppid = self().pid;
    p.cred = self().cred;
    p.persona = self().persona;
    p.sandboxed = self().sandboxed || spawn_sandbox;
    p.pgid = self().pgid;
    p.sid = self().sid;
    p.ctty = flags & 0x400 ? 0 : self().ctty;
    if (flags & 0x400) p.pgid = p.sid = pid;                  // POSIX_SPAWN_SETSID
    else if (flags & 0x2) p.pgid = spawn_pgroup ? spawn_pgroup : pid;  // POSIX_SPAWN_SETPGROUP
    if (spawn_container[0]) snprintf(p.container, sizeof p.container, "%s", spawn_container);
    else memcpy(p.container, self().container, sizeof p.container);
    if (have_persona) adopt_persona(p, persona);
    self().forks++;
    shm::wake_all(&g->events);
    p.task = slot;
    p.suspend_count = (flags & 0x80) ? 1 : 0;  // POSIX_SPAWN_START_SUSPENDED
    snprintf(p.path, sizeof p.path, "%s", gpath);
    set_comm(p, gpath);
  }

  // Port actions: special ports for the child (TASK_BOOTSTRAP_PORT, ...).
  if (pa) {
    int count;
    memcpy(&count, reinterpret_cast<uint8_t*>(pa) + 4, 4);
    for (int i = 0; i < count && i < 4096; ++i) {  // a job with many services has hundreds (watch ports)
      const uint8_t* act = reinterpret_cast<const uint8_t*>(pa) + 8 + i * 24;
      int type, which;
      uint32_t port;
      memcpy(&type, act, 4);
      memcpy(&port, act + 8, 4);
      memcpy(&which, act + 20, 4);
      ILOG(kLoad, "posix_spawn %s: port action type %d port %#x which %d", gpath, type, port, which);
      if (type == 0) ipc::special_port_set(slot, which, port);          // PSPA_SPECIAL
      else if (type == 4) ipc::registered_set(slot, which, port);       // PSPA_REGISTERED_PORTS
      else ILOG(kMissing, "posix_spawn port action type %d", type);
    }
  }

  pid_t host = setexec ? 0 : fork_guest();
  if (host < 0) return trap::Sys::fail(d::err(errno));
  if (host > 0) {
    {
      shm::Hold h(g->lock);
      g->procs[pslot].host_pid = host;
    }
    if (a[0]) memcpy(reinterpret_cast<void*>(a[0]), &pid, 4);
    for (char** s = argv; *s; ++s) free(*s);
    for (char** s = envp; *s; ++s) free(*s);
    free(argv);
    free(envp);
    ILOG(kTrap, "  posix_spawn %s -> pid %d (host %d, task %d)", gpath, pid, host, slot);
    return trap::Sys::ok();
  }

  // Child (or exec in place).
  if (!setexec) {
    g_self = pslot;
    {
      shm::Hold h(g->lock);
      g->procs[pslot].host_pid = getpid();
    }
    ipc::become_task(slot);
    threads::reset_after_fork();
    kevent::reset_after_fork();
    gpu::reset_after_fork();
    iosurface::reset_after_fork();
    iokit::reset_after_fork();
    trap::reset_sync_after_fork();
  }
  // File actions.
  bool keep[1025] = {};
  if (fa) {
    int count;
    memcpy(&count, reinterpret_cast<uint8_t*>(fa) + 4, 4);
    for (int i = 0; i < count && i < 256; ++i) {
      const uint8_t* act = reinterpret_cast<const uint8_t*>(fa) + 8 + i * 1040;
      int type, fd;
      memcpy(&type, act, 4);
      memcpy(&fd, act + 4, 4);
      if (type >= 0 && type <= 3 && is_image_fd(fd)) continue;  // the executable's, not the guest's
      if (type == 2) {
        int nfd;
        memcpy(&nfd, act + 8, 4);
        if (is_image_fd(nfd)) continue;
        if (nfd >= 0 && nfd < 1024) keep[nfd] = true;
      }
      else if (fd >= 0 && fd < 1024 && type != 1) keep[fd] = true;
      switch (type) {
        case 0: {  // OPEN
          int oflag;
          uint16_t mode;
          memcpy(&oflag, act + 8, 4);
          memcpy(&mode, act + 12, 2);
          char hp[path::kMax];
          if (path::resolve(reinterpret_cast<const char*>(act + 14), !(oflag & d::O_NOFOLLOW_), hp) == 0) {
            int nfd = open(hp, d::open_flags_to_linux(oflag), mode);
            if (nfd >= 0 && nfd != fd) {
              dup2(nfd, fd);
              close(nfd);
            }
          }
          break;
        }
        case 1: close(fd); break;                                      // CLOSE
        case 2: { int nfd; memcpy(&nfd, act + 8, 4); dup2(fd, nfd); break; }  // DUP2
        case 3: { int fl = fcntl(fd, F_GETFD); if (fl >= 0) fcntl(fd, F_SETFD, fl & ~FD_CLOEXEC); break; }
        case 5: path::chdir(reinterpret_cast<const char*>(act + 8)); break;  // CHDIR
        default: ILOG(kMissing, "posix_spawn file action %d", type); break;
      }
    }
  }
  if (flags & 0x4000) {  // CLOEXEC_DEFAULT: descriptors no action named are closed
    for (int fd = 0; fd < 1024; ++fd)
      if (!keep[fd] && fd != kLogFd) close(fd);
  }
  if (flags & 0x400) setsid();  // SETSID
  gsig::spawn_attrs(flags, sigdefault, sigmask);
  if (setexec) {  // the spawn's group and session, on this process itself
    if (flags & 0x400) new_session();
    else if (flags & 0x2) set_pgid(0, spawn_pgroup);
    note_exec();
  }
  exec_image(gpath, argv, envp);
}

// fork(): the child is a copy of this process (the host's fork) with only the calling
// thread, as a new task with an empty port space that inherits the special ports.
// Returns the child's pid and 0 to the parent, and (anything, 1) to the child.
trap::Sys fork() {
  int32_t pid;
  int slot, pslot = -1;
  {
    shm::Hold h(g->lock);
    for (int k = 0; k < kMaxProcs; ++k)
      if (!g->procs[k].used) { pslot = k; break; }
    if (pslot < 0) return trap::Sys::fail(d::EAGAIN_);
    pid = g->next_pid++;
    slot = ipc::task_create_for_spawn(pid, self().task);
    if (slot < 0) return trap::Sys::fail(d::EAGAIN_);
    Proc& p = g->procs[pslot];
    memset(static_cast<void*>(&p), 0, sizeof p);
    p.used = true;
    p.pid = pid;
    p.ppid = self().pid;
    p.cred = self().cred;
    p.persona = self().persona;
    p.sandboxed = self().sandboxed;
    p.pgid = self().pgid;
    p.sid = self().sid;
    p.ctty = self().ctty;
    memcpy(p.container, self().container, sizeof p.container);
    p.task = slot;
    snprintf(p.path, sizeof p.path, "%s", self().path);
    p.image = self().image;  // the same image, and the descriptor on it is inherited
    memcpy(p.comm, self().comm, sizeof p.comm);
    self().forks++;
    shm::wake_all(&g->events);
  }
  pid_t host = fork_guest();
  if (host < 0) {
    int e = errno;
    shm::Hold h(g->lock);
    g->procs[pslot].used = false;
    return trap::Sys::fail(d::err(e));
  }
  if (host > 0) {
    shm::Hold h(g->lock);
    g->procs[pslot].host_pid = host;
    ILOG(kTrap, "  fork -> pid %d (host %d, task %d)", pid, host, slot);
    return trap::Sys::ok(static_cast<uint64_t>(pid), 0);
  }
  g_self = pslot;
  {
    shm::Hold h(g->lock);
    g->procs[pslot].host_pid = getpid();
  }
  ipc::become_task(slot);
  threads::reset_after_fork();
  kevent::reset_after_fork();
  gpu::reset_after_fork();
  iosurface::reset_after_fork();
  iokit::reset_after_fork();
  trap::reset_sync_after_fork();
  if (ThreadHost* th = current_thread()) {
    th->host_tid = static_cast<int32_t>(gettid());
    th->thread_port = ipc::kobject_port(mig::Kobj::kThread, 0);
    th->reply_port = 0;
  }
  return trap::Sys::ok(static_cast<uint64_t>(pid), 1);
}

// execve(path, argv, envp)
trap::Sys execve(trap::Ctx& c, const uint64_t* a) {
  char hpath[path::kMax];
  const char* gpath = reinterpret_cast<const char*>(a[0]);
  if (int e = path::resolve(gpath, true, hpath)) return trap::Sys::fail(e);
  if (access(hpath, X_OK) != 0) return trap::Sys::fail(d::err(errno));
  if (int e = exec_format(hpath)) return trap::Sys::fail(e);
  char path_copy[1024];
  snprintf(path_copy, sizeof path_copy, "%s", gpath);
  char** argv = copy_strings(a[1]);
  const char* added[kGuestEnvMax];
  const int nadded = guest_env(gpath, added);
  char** envp = copy_strings(a[2], added, nadded);
  // Other threads of the old image end with it (exec keeps only the calling thread).
  threads::kill_others();
  threads::reset_after_fork();
  kevent::reset_after_fork();
  gpu::reset_after_fork();
  iosurface::reset_after_fork();
  iokit::reset_after_fork();
  trap::reset_sync_after_fork();
  note_exec();
  exec_image(path_copy, argv, envp);
}

// The identity the calling thread has assumed (settid), if any: that of the process whose
// pid is t_assumed_by. A fork's child (another pid) acts as its process again: XNU takes
// the child's credentials from the process, not from the forking thread.
static thread_local int32_t t_assumed_by;  // 0: none
static thread_local Cred t_cred;

static bool assumed() { return t_assumed_by && t_assumed_by == self().pid; }

Cred& cred() { return assumed() ? t_cred : self().cred; }

int assume_identity(uint32_t uid, uint32_t gid) {
  if (self().cred.euid != 0) return d::EPERM_;
  if (uid == kAuthIdNone) {
    if (!assumed()) return d::EPERM_;
    t_assumed_by = 0;
    return 0;
  }
  if (assumed()) return d::EPERM_;
  t_cred = {uid, uid, uid, gid, gid, gid};
  t_assumed_by = self().pid;
  return 0;
}

// The Sandbox policy. Profiles are not evaluated here, so nothing is ever denied; what is
// kept is whether a process has had one applied, which programs ask about themselves
// (sandbox_check with no operation) and some insist on.
void set_sandboxed() { self().sandboxed = true; }

bool sandboxed(int32_t pid) {
  shm::Hold h(g->lock);
  Proc* p = by_pid(pid);
  return p && p->sandboxed;
}

void set_container(int32_t pid, const char* path) {
  shm::Hold h(g->lock);
  Proc* p = by_pid(pid ? pid : self().pid);
  if (!p) return;
  if (path && path[0]) snprintf(p->container, sizeof p->container, "%s", path);
  else p->container[0] = 0;
}

bool container_of_pid(int32_t pid, char* out, size_t cap) {
  shm::Hold h(g->lock);
  Proc* p = by_pid(pid ? pid : self().pid);
  if (!p || !p->container[0]) return false;
  snprintf(out, cap, "%s", p->container);
  return true;
}

uint32_t persona_of_pid(int32_t pid) {
  shm::Hold h(g->lock);
  Proc* p = by_pid(pid);
  if (!p) return kNoPersona;
  if (p->persona == kNoPersona && !identity::phone()) return kSystemPersona;
  return p->persona;
}

bool cred_of_pid(int32_t pid, Cred* out) {
  shm::Hold h(g->lock);
  Proc* p = by_pid(pid);
  if (!p) return false;
  *out = p->cred;
  return true;
}

int host_pids(int32_t* out, int cap) {
  shm::Hold h(g->lock);
  int n = 0;
  for (auto& p : g->procs)
    if (p.used && !p.exited && p.host_pid > 0 && n < cap) out[n++] = p.host_pid;
  return n;
}

void post_signal(int32_t pid, int sig) {
  if (sig <= 0 || sig >= 32) return;
  std::atomic<uint32_t>* word = nullptr;
  {
    shm::Hold h(g->lock);
    Proc* p = by_pid(pid);
    if (!p || p->exited) return;
    p->pending.fetch_or(1u << (sig - 1), std::memory_order_acq_rel);
    word = &p->pending;
  }
  // The bit set is the change a waiter sees: shm::wake_all would also add 1 to the word, a
  // SIGHUP no one sent (zsh took it so and hung up its jobs).
  shm::futex_wake_all(word);
}

void post_own_signal(int sig) {
  if (!g || sig <= 0 || sig >= 32) return;
  self().pending.fetch_or(1u << (sig - 1), std::memory_order_acq_rel);
  shm::futex_wake_all(&self().pending);
}

uint32_t pending_signals() { return g ? self().pending.load(std::memory_order_acquire) : 0; }

bool take_signal(int sig) {
  const uint32_t bit = 1u << (sig - 1);
  return self().pending.fetch_and(~bit, std::memory_order_acq_rel) & bit;
}

std::atomic<uint32_t>* pending_word() { return &self().pending; }

int32_t pgid_of(int32_t pid) {
  shm::Hold h(g->lock);
  Proc* p = pid ? by_pid(pid) : &self();
  if (!p) return -1;
  return p->pgid ? p->pgid : kProcessGroup;
}

int32_t sid_of(int32_t pid) {
  shm::Hold h(g->lock);
  Proc* p = pid ? by_pid(pid) : &self();
  if (!p) return -1;
  return p->sid ? p->sid : kProcessGroup;
}

int set_pgid(int32_t pid, int32_t pgid) {
  if (pgid < 0) return d::EINVAL_;
  shm::Hold h(g->lock);
  Proc* p = pid ? by_pid(pid) : &self();
  if (!p) return d::ESRCH_;
  p->pgid = pgid ? pgid : p->pid;
  return 0;
}

int32_t new_session() {
  shm::Hold h(g->lock);
  self().pgid = self().sid = self().pid;
  self().ctty = 0;
  return self().pid;
}

uint64_t ctty() {
  shm::Hold h(g->lock);
  return self().ctty;
}

void set_ctty(uint64_t tty) {
  shm::Hold h(g->lock);
  self().ctty = tty;
}

void set_tty_pgrp(uint64_t tty, int32_t pgrp) {
  shm::Hold h(g->lock);
  int free_at = -1, oldest = 0;
  for (int i = 0; i < 32; ++i) {
    if (g->ttys[i].tty == tty) { g->ttys[i].pgrp = pgrp; return; }
    if (!g->ttys[i].tty && free_at < 0) free_at = i;
  }
  int at = free_at >= 0 ? free_at : oldest;
  g->ttys[at].tty = tty;
  g->ttys[at].pgrp = pgrp;
}

int32_t tty_pgrp(uint64_t tty) {
  shm::Hold h(g->lock);
  for (int i = 0; i < 32; ++i)
    if (g->ttys[i].tty == tty) return g->ttys[i].pgrp;
  return 0;
}

int32_t host_pid_of(int32_t pid) {
  shm::Hold h(g->lock);
  Proc* p = by_pid(pid);
  return p ? p->host_pid : -1;
}

// wait4(pid, status*, options, rusage*)
trap::Sys wait4(trap::Ctx& c, const uint64_t* a) {
  int32_t gpid = static_cast<int32_t>(a[0]);
  pid_t hpid = -1;
  if (gpid > 0) {
    shm::Hold h(g->lock);
    Proc* p = by_pid(gpid);
    if (!p || p->ppid != self().pid) return trap::Sys::fail(d::ECHILD_);
    hpid = p->host_pid;
  }
  int options = static_cast<int>(a[2]) & (WNOHANG | WUNTRACED);
  int st = 0;
  pid_t r;
  do {
    r = waitpid(hpid, &st, options);
  } while (r < 0 && errno == EINTR);
  if (r < 0) return trap::Sys::fail(d::err(errno));
  if (r == 0) {
    // A child that has exited as the guest sees it (on_exit, which posts SIGCHLD) is the
    // host's zombie a moment later. XNU raises SIGCHLD with the zombie, so a handler's
    // wait4(WNOHANG) finds every child that signalled; here it waits that moment (a second
    // at most). zsh, whose handler reaps in a WNOHANG loop, lost the second child of a
    // pipeline, whose SIGCHLD had merged with the first's, and waited for it for good.
    pid_t dying = 0;
    {
      shm::Hold h(g->lock);
      for (int k = 0; k < kMaxProcs && !dying; ++k) {
        const Proc& p = g->procs[k];
        if (p.used && p.exited && p.ppid == self().pid && p.host_pid > 0 && (gpid <= 0 || p.pid == gpid))
          dying = p.host_pid;
      }
    }
    for (int i = 0; dying && r == 0 && i < 1000; ++i) {
      usleep(1000);
      r = waitpid(dying, &st, options);
    }
    if (r <= 0) return trap::Sys::ok(0);
  }
  int32_t out_pid = 0;
  int reap_task = -1;
  {
    shm::Hold h(g->lock);
    Proc* p = by_host_pid(r);
    if (p) {
      out_pid = p->pid;
      if (WIFEXITED(st) || WIFSIGNALED(st)) {
        p->exited = true;
        p->used = false;
        if (!p->task_gone) reap_task = p->task;  // (its slot may be another process's by now)
        p->task_gone = true;
      }
    }
  }
  if (reap_task >= 0) ipc::task_destroy(reap_task);  // when the child could not (killed)
  int dst = wait_status_to_darwin(st);
  if (a[1]) memcpy(reinterpret_cast<void*>(a[1]), &dst, 4);
  if (a[3]) memset(reinterpret_cast<void*>(a[3]), 0, 144);
  return trap::Sys::ok(static_cast<uint64_t>(out_pid));
}

// A signal to this process itself: its handler where it has one (or nothing, where it
// ignores it), as XNU does; otherwise the host's default action, which is XNU's.
static trap::Sys kill_self(int dsig, int sig) {
  if (sig == 0) return trap::Sys::ok();
  if (sig != SIGKILL && sig != SIGSTOP && sig != SIGCONT && gsig::handles(dsig)) {
    post_own_signal(dsig);
    return trap::Sys::ok();
  }
  if (::kill(getpid(), sig) != 0) return trap::Sys::fail(d::err(errno));
  return trap::Sys::ok();
}

// kill(0, sig) and kill(-pgid, sig): every process of a group (zsh's fg and bg resume a
// stopped job so, SIGCONT to its group). launchd's group, which every process is in that
// made none, is not signalled as a whole, nor are all processes (kill(-1)).
static trap::Sys kill_group(int32_t gpid, int dsig, int sig) {
  static thread_local pid_t hosts[kMaxProcs];
  int n = 0;
  bool me = false;
  {
    shm::Hold h(g->lock);
    const int32_t group = gpid == 0 ? (self().pgid ? self().pgid : kProcessGroup) : -gpid;
    if (gpid == -1 || group == kProcessGroup) {
      ILOG(kMissing, "kill to group %d (%d): not sent", gpid, group);
      return trap::Sys::ok();
    }
    for (int k = 0; k < kMaxProcs; ++k) {
      const Proc& p = g->procs[k];
      if (!p.used || p.exited || p.host_pid <= 0 || (p.pgid ? p.pgid : kProcessGroup) != group) continue;
      if (&p == &self()) me = true;
      else hosts[n++] = p.host_pid;
    }
  }
  if (!n && !me) return trap::Sys::fail(d::ESRCH_);
  if (sig)
    for (int i = 0; i < n; ++i) ::kill(hosts[i], sig);
  return me ? kill_self(dsig, sig) : trap::Sys::ok();
}

// kill(pid, signum, posix)
trap::Sys kill(trap::Ctx& c, const uint64_t* a) {
  int32_t gpid = static_cast<int32_t>(a[0]);
  const int dsig = static_cast<int>(a[1]);
  if (dsig < 0 || dsig >= 32) return trap::Sys::fail(d::EINVAL_);
  int sig = darwin_signal_to_linux(dsig);
  if (gpid <= 0) return kill_group(gpid, dsig, sig);
  pid_t hpid;
  {
    shm::Hold h(g->lock);
    Proc* p = by_pid(gpid);
    if (!p) return trap::Sys::fail(d::ESRCH_);
    hpid = p->host_pid;
  }
  if (sig == 0) return trap::Sys::ok();
  if (sig == SIGCONT) {
    // Also releases a child held by POSIX_SPAWN_START_SUSPENDED.
    Proc* p;
    {
      shm::Hold h(g->lock);
      p = by_pid(gpid);
    }
    if (p && p->suspend_count > 0) {
      __atomic_store_n(&p->suspend_count, 0, __ATOMIC_RELEASE);
      shm::wake_all(&p->suspend_seq);
    }
  }
  if (gpid == self().pid) return kill_self(dsig, sig);
  if (::kill(hpid, sig) != 0) return trap::Sys::fail(d::err(errno));
  if (sig == SIGKILL) {
    // Its parent looks for dead children when the process events change: tell it once
    // the process is gone (a moment; not waited for longer).
    for (int i = 0; i < 50; ++i) {
      char path[40], buf[128];
      snprintf(path, sizeof path, "/proc/%d/stat", hpid);
      int fd = open(path, O_RDONLY | O_CLOEXEC);
      if (fd < 0) break;
      ssize_t n = read(fd, buf, sizeof buf - 1);
      close(fd);
      if (n <= 0) break;
      buf[n] = 0;
      const char* paren = strrchr(buf, ')');
      if (paren && (paren[2] == 'Z' || paren[2] == 'X')) break;
      usleep(2000);
    }
    shm::wake_all(&g->events);
  }
  return trap::Sys::ok();
}

bool path_of(int32_t pid, char* out, size_t cap) {
  shm::Hold h(g->lock);
  Proc* p = by_pid(pid);
  if (!p) return false;
  if (out && cap) snprintf(out, cap, "%s", p->path);
  return true;
}

bool image_of(int32_t pid, char* path, size_t cap, ExecImage* out) {
  shm::Hold h(g->lock);
  Proc* p = by_pid(pid);
  if (!p) return false;
  if (path && cap) snprintf(path, cap, "%s", p->path);
  *out = p->image;
  out->host_pid = p->host_pid;  // a fork's child holds the descriptor its parent did
  return true;
}

bool is_image_fd(int fd) { return fd >= 0 && fd == g_image_fd; }

void set_dyld_info(uint64_t addr, uint64_t size) {
  shm::Hold h(g->lock);
  self().dyld_info = addr;
  self().dyld_info_size = size;
}

bool dyld_info_of(int32_t pid, uint64_t* addr, uint64_t* size) {
  shm::Hold h(g->lock);
  Proc* p = by_pid(pid);
  if (!p) return false;
  *addr = p->dyld_info;
  *size = p->dyld_info_size;
  return true;
}

int32_t ppid_of(int32_t pid) {
  shm::Hold h(g->lock);
  Proc* p = by_pid(pid);
  return p ? p->ppid : -1;
}

bool info_of_pid(int32_t pid, Info* out) {
  shm::Hold h(g->lock);
  Proc* p = by_pid(pid);
  if (!p) return false;
  memcpy(out->comm, p->comm, sizeof out->comm);
  out->ppid = p->ppid;
  out->cred = p->cred;
  out->exited = p->exited;
  return true;
}

trap::Sys getppid() { return trap::Sys::ok(static_cast<uint64_t>(self().ppid)); }

trap::Sys suspend_resume(int32_t pid, bool suspend) {
  shm::Hold h(g->lock);
  Proc* p = by_pid(pid);
  if (!p) return trap::Sys::fail(d::ESRCH_);
  if (suspend) {
    __atomic_add_fetch(&p->suspend_count, 1, __ATOMIC_RELEASE);
  } else if (p->suspend_count > 0) {
    __atomic_sub_fetch(&p->suspend_count, 1, __ATOMIC_RELEASE);
    shm::wake_all(&p->suspend_seq);
  }
  return trap::Sys::ok();
}

int task_suspend_resume(int task, bool suspend) {
  int32_t pid = -1;
  {
    shm::Hold h(g->lock);
    for (auto& p : g->procs)
      if (p.used && !p.exited && p.task == task) pid = p.pid;
    if (pid < 0) return 4;
  }
  trap::Sys r = suspend_resume(pid, suspend);
  return r.err ? 4 : 0;
}

}  // namespace idroid::proc
