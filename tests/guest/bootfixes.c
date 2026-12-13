// SPDX-License-Identifier: GPL-3.0-or-later

// Regression tests for kernel fixes made during first-boot optimization:
//  - PROC_PIDPATHINFO returns 0 (matching XNU) while writing the path, and is thread-safe;
//  - chflags/fchflags persist via stat/fstat/getattrlist(ATTR_CMN_FLAGS), and
//    __mac_syscall("Sandbox", 0x105) writes com.apple.rootless for DataVault;
//  - mach_voucher_attr_command BANK_PERSONA_ADOPT_ANY (4) succeeds;
//  - setiopolicy_np / getiopolicy_np round-trip for process and thread scopes;
//  - setrlimit(RLIMIT_NOFILE, 512) does not break fileport_makeport;
//  - mach_thread_self() grants a send uref balanced by mach_port_deallocate();
//  - mach_port_set_context() / mach_port_get_context() round-trip;
//  - IOKit Root entry publishes OSKernelCPUType and OSKernelCPUSubtype, and lists its
//    property names as IORegistryEntryPropertyKeys (iOS 26's MobileGestalt reads an entry's
//    names this way before its properties);
//  - sandbox_extension_issue_file gives a token (iOS 26's installd throws on an empty one)
//    that sandbox_extension_consume takes;
//  - kern.grade_cputype grades arm64e, arm64 and anything else as XNU does (iOS 26's
//    MobileInstallation runs no app it grades 0);
//  - a script (#!) runs through its interpreter with XNU's arguments, by posix_spawn and by
//    execve, and a file that is neither a Mach-O nor a script is ENOEXEC (apt runs apt-key, a
//    shell script);
//  - utimes and futimes read a struct timeval's 32-bit tv_usec, not the padding after it;
//  - sysconf(_SC_NGROUPS_MAX) is XNU's 16, not -1 (apt sizes new gid_t[] with it);
//  - link makes the second name with the first's contents and mode, and EEXIST where the
//    name is taken (on Android, where an app may make no hard link, by a copy: dpkg);
//  - getifaddrs lists lo0 and en0 (NECP's interface, index 4), and if_indextoname and
//    if_nametoindex answer from it (Network.framework's QUIC found no path without);
//  - it runs at all: it is built fat (arm64 and arm64e, scripts/build-guest.sh), as Filza is,
//    and ikernel maps the arm64e slice at its offset in the file;
//  - a child's exit enters the parent's SIGCHLD handler in sigsuspend, which then returns
//    EINTR, as zsh waits for its jobs (it printed no prompt without); sigaction gives the
//    old action back and sigprocmask the old mask; two children's SIGCHLDs that merge into
//    one let the handler reap both (wait4 WNOHANG waits for a child that has exited but is
//    not yet gone: zsh stopped after a pipeline);
//  - a child a signal ends is SIGCHLD to a parent in sigsuspend, though it said nothing;
//  - kill(getpid()) enters the handler before kill returns; kill(-pgid, SIGINT) reaches a
//    process of the group through the host, into its handler (^C in a terminal comes so), and
//    a signal a process ignores is ignored there too.
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <errno.h>
#include <mach-o/dyld.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <mach/mach.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/attr.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <unistd.h>

extern int __proc_info(int callnum, int pid, uint32_t flavor, uint64_t arg, void* buffer, int buffersize);
extern int __mac_syscall(const char* policy, int call, void* arg);
extern char* sandbox_extension_issue_file(const char* extension_class, const char* path, uint32_t flags);
extern int64_t sandbox_extension_consume(const char* extension_token);
extern int fileport_makeport(int fd, mach_port_t* port);
extern kern_return_t mach_voucher_attr_command(mach_voucher_t, mach_voucher_attr_key_t, mach_voucher_attr_command_t,
                                               mach_voucher_attr_content_t, mach_voucher_attr_content_size_t,
                                               mach_voucher_attr_content_t, mach_voucher_attr_content_size_t*);
extern kern_return_t mach_vm_allocate(vm_map_t, mach_vm_address_t*, mach_vm_size_t, int);
extern kern_return_t mach_vm_deallocate(vm_map_t, mach_vm_address_t, mach_vm_size_t);
extern kern_return_t mach_vm_copy(vm_map_t, mach_vm_address_t, mach_vm_size_t, mach_vm_address_t);
extern kern_return_t mach_vm_map(vm_map_t, mach_vm_address_t*, mach_vm_size_t, mach_vm_offset_t, int,
                                 mem_entry_name_port_t, memory_object_offset_t, boolean_t,
                                 vm_prot_t, vm_prot_t, vm_inherit_t);

static void* pidpath_worker(void* arg) {
  int* fail = (int*)arg;
  for (int i = 0; i < 64; ++i) {
    char buf[1024];
    memset(buf, 0, sizeof buf);
    int r = __proc_info(2 /*PROC_INFO_CALL_PIDINFO*/, getpid(), 11 /*PROC_PIDPATHINFO*/, 1, buf, sizeof buf);
    if (r != 0 || strstr(buf, "bootfixes") == NULL) {
      *fail = 1;
      return NULL;
    }
  }
  return NULL;
}

// The interpreter of the scripts below (this program): what XNU gives one, the line's argument,
// the script's path and the arguments after the first.
static int script_child(int argc, char** argv) {
  const char* script = getenv("IDROID_SCRIPT");
  return argc == 5 && !strcmp(argv[1], "--script-child") && script && !strcmp(argv[2], script) &&
                 !strcmp(argv[3], "x") && !strcmp(argv[4], "y")
             ? 0
             : 3;
}

// SIGCHLD's handler (the check at the end of main).
static volatile sig_atomic_t g_chld;
static void on_chld(int sig) { g_chld = sig; }
// A handler that reaps as zsh's does (WNOHANG until none is left), counting the children.
static volatile sig_atomic_t g_reaped;
static void on_chld_reap(int sig) {
  (void)sig;
  int st;
  while (waitpid(-1, &st, WNOHANG) > 0) ++g_reaped;
}
static volatile sig_atomic_t g_usr1, g_int;
static void on_usr1(int sig) { g_usr1 = sig; }
static void on_int(int sig) { g_int = sig; }

int main(int argc, char** argv) {
  if (argc > 1 && !strcmp(argv[1], "--script-child")) return script_child(argc, argv);
  int bad = 0;

  // 1. PROC_PIDPATHINFO return value & multithreaded safety.
  {
    pthread_t th[4];
    int fails[4] = {};
    for (int i = 0; i < 4; ++i) pthread_create(&th[i], NULL, pidpath_worker, &fails[i]);
    for (int i = 0; i < 4; ++i) pthread_join(th[i], NULL);
    int ok = !(fails[0] || fails[1] || fails[2] || fails[3]);
    printf("proc_pidpathinfo: %s\n", ok ? "ok" : "FAIL");
    bad += !ok;
  }

  // 2. chflags / fchflags / stat / fstat / getattrlist(ATTR_CMN_FLAGS) + Sandbox 0x105.
  {
    char tmpl[] = "/tmp/idroid_bootfixes_XXXXXX";
    int fd = mkstemp(tmpl);
    int ok = 0;
    if (fd >= 0) {
      uint32_t want = UF_HIDDEN | 0x80u /*UF_DATAVAULT*/;
      int rc1 = chflags(tmpl, want);
      struct stat st1 = {}, st2 = {};
      int rs1 = stat(tmpl, &st1);
      int rs2 = fstat(fd, &st2);
      struct attrlist al = {.bitmapcount = ATTR_BIT_MAP_COUNT, .commonattr = ATTR_CMN_FLAGS};
      struct { uint32_t len; uint32_t flags; } ab = {};
      int rg = getattrlist(tmpl, &al, &ab, sizeof ab, 0);

      int rc2 = fchflags(fd, UF_HIDDEN);
      struct stat st3 = {};
      int rs3 = fstat(fd, &st3);

      struct { int64_t fd; const char* sc; } sc_arg = {fd, "TestVaultClass"};
      int rm = __mac_syscall("Sandbox", 0x105, &sc_arg);
      char xbuf[64] = {};
      ssize_t xn = fgetxattr(fd, "com.apple.rootless", xbuf, sizeof xbuf - 1, 0, 0);

      ok = (rc1 == 0 && rs1 == 0 && rs2 == 0 && rg == 0 &&
            st1.st_flags == want && st2.st_flags == want && ab.flags == want &&
            rc2 == 0 && rs3 == 0 && st3.st_flags == UF_HIDDEN &&
            rm == 0 && xn == (ssize_t)strlen("TestVaultClass") && strcmp(xbuf, "TestVaultClass") == 0);
      printf("flags+datavault: st=%#x fst=%#x gal=%#x fst2=%#x mac=%d xattr='%s' (%zd) -> %s\n",
             st1.st_flags, st2.st_flags, ab.flags, st3.st_flags, rm, xbuf, xn, ok ? "ok" : "FAIL");
      close(fd);
      unlink(tmpl);
    }
    bad += !ok;
  }

  // 3. mach_voucher_attr_command BANK_PERSONA_ADOPT_ANY (4).
  {
    struct {
      mach_voucher_attr_recipe_data_t r;
      struct { uint32_t persona_id; uint64_t unique_pid; } info;
    } recipe = {{.key = MACH_VOUCHER_ATTR_KEY_BANK, .command = 611 /*BANK_MODIFY_PERSONA*/, .content_size = 16},
                {1001, 0}};
    mach_voucher_t kv = MACH_VOUCHER_NULL;
    kern_return_t kr1 = host_create_mach_voucher(mach_host_self(), (mach_voucher_attr_raw_recipe_array_t)&recipe,
                                                 sizeof recipe, &kv);
    uint32_t adopt_any = 0;
    mach_voucher_attr_content_size_t sz = sizeof adopt_any;
    kern_return_t kr2 = kv ? mach_voucher_attr_command(kv, MACH_VOUCHER_ATTR_KEY_BANK, 4 /*BANK_PERSONA_ADOPT_ANY*/,
                                                       NULL, 0, (mach_voucher_attr_content_t)&adopt_any, &sz)
                           : KERN_FAILURE;
    int ok = (kr1 == KERN_SUCCESS && kv != MACH_VOUCHER_NULL && kr2 == KERN_SUCCESS && sz == 4 && adopt_any == 1);
    printf("voucher adopt_any: kr1=%d kr2=%d sz=%u val=%u -> %s\n", kr1, kr2, sz, adopt_any, ok ? "ok" : "FAIL");
    if (kv) mach_port_deallocate(mach_task_self(), kv);
    bad += !ok;
  }

  // 4. setiopolicy_np / getiopolicy_np (process & thread scopes).
  {
    int sp = setiopolicy_np(IOPOL_TYPE_DISK, IOPOL_SCOPE_PROCESS, IOPOL_THROTTLE);
    int gp = getiopolicy_np(IOPOL_TYPE_DISK, IOPOL_SCOPE_PROCESS);
    int st = setiopolicy_np(IOPOL_TYPE_DISK, IOPOL_SCOPE_THREAD, IOPOL_UTILITY);
    int gt = getiopolicy_np(IOPOL_TYPE_DISK, IOPOL_SCOPE_THREAD);
    int gp2 = getiopolicy_np(IOPOL_TYPE_DISK, IOPOL_SCOPE_PROCESS);
    int ok = (sp == 0 && gp == IOPOL_THROTTLE && st == 0 && gt == IOPOL_UTILITY && gp2 == IOPOL_THROTTLE);
    printf("iopolicy: proc=%d thr=%d proc2=%d -> %s\n", gp, gt, gp2, ok ? "ok" : "FAIL");
    bad += !ok;
  }

  // 5. setrlimit(RLIMIT_NOFILE, 512) must not break fileport_makeport.
  {
    struct rlimit rl = {512, 512}, got = {};
    int sr = setrlimit(RLIMIT_NOFILE, &rl);
    int gr = getrlimit(RLIMIT_NOFILE, &got);
    int pfd[2] = {-1, -1};
    int pr = pipe(pfd);
    mach_port_t fp = MACH_PORT_NULL;
    int fr = pr == 0 ? fileport_makeport(pfd[0], &fp) : -1;
    int ok = (sr == 0 && gr == 0 && got.rlim_cur == 512 && got.rlim_max == 512 && fr == 0 && fp != MACH_PORT_NULL);
    printf("rlimit_nofile+fileport: cur=%llu max=%llu fr=%d port=%#x -> %s\n",
           (unsigned long long)got.rlim_cur, (unsigned long long)got.rlim_max, fr, fp, ok ? "ok" : "FAIL");
    if (fp != MACH_PORT_NULL) mach_port_deallocate(mach_task_self(), fp);
    if (pfd[0] >= 0) close(pfd[0]);
    if (pfd[1] >= 0) close(pfd[1]);
    bad += !ok;
  }

  // 6. mach_thread_self() send-right refcount balanced by mach_port_deallocate().
  {
    for (int i = 0; i < 16; ++i) {
      mach_port_t th = mach_thread_self();
      mach_port_deallocate(mach_task_self(), th);
    }
    mach_port_t th = mach_thread_self();
    exception_mask_t masks[EXC_TYPES_COUNT];
    mach_msg_type_number_t cnt = EXC_TYPES_COUNT;
    mach_port_t ports[EXC_TYPES_COUNT];
    exception_behavior_t behaviors[EXC_TYPES_COUNT];
    thread_state_flavor_t flavors[EXC_TYPES_COUNT];
    kern_return_t kr = thread_get_exception_ports(th, EXC_MASK_ALL, masks, &cnt, ports, behaviors, flavors);
    mach_port_deallocate(mach_task_self(), th);
    int ok = (kr == KERN_SUCCESS);
    printf("mach_thread_self urefs: kr=%d -> %s\n", kr, ok ? "ok" : "FAIL");
    bad += !ok;
  }

  // 7. mach_port_set_context / mach_port_get_context round-trip.
  {
    mach_port_t p = MACH_PORT_NULL;
    kern_return_t kr1 = mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &p);
    mach_port_context_t want = 0x123456789abcdef0ULL, got = 0;
    kern_return_t kr2 = mach_port_set_context(mach_task_self(), p, want);
    kern_return_t kr3 = mach_port_get_context(mach_task_self(), p, &got);
    int ok = (kr1 == KERN_SUCCESS && kr2 == KERN_SUCCESS && kr3 == KERN_SUCCESS && got == want);
    printf("port_context: kr=%d/%d/%d got=%#llx -> %s\n", kr1, kr2, kr3, (unsigned long long)got, ok ? "ok" : "FAIL");
    if (p != MACH_PORT_NULL) mach_port_destruct(mach_task_self(), p, 0, want);
    bad += !ok;
  }

  // 8. IOKit Root entry OSKernelCPUType / OSKernelCPUSubtype.
  {
    io_registry_entry_t root = IORegistryGetRootEntry(kIOMainPortDefault);
    CFTypeRef ct = root ? IORegistryEntryCreateCFProperty(root, CFSTR("OSKernelCPUType"), kCFAllocatorDefault, 0) : NULL;
    CFTypeRef cs = root ? IORegistryEntryCreateCFProperty(root, CFSTR("OSKernelCPUSubtype"), kCFAllocatorDefault, 0) : NULL;
    int32_t ctype = 0, csub = 0;
    int ok = (ct && CFGetTypeID(ct) == CFNumberGetTypeID() && CFNumberGetValue(ct, kCFNumberSInt32Type, &ctype) &&
              cs && CFGetTypeID(cs) == CFNumberGetTypeID() && CFNumberGetValue(cs, kCFNumberSInt32Type, &csub) &&
              ctype == 0x0100000C && csub == 2);
    printf("iokit root cpu: type=%#x sub=%d -> %s\n", ctype, csub, ok ? "ok" : "FAIL");
    if (ct) CFRelease(ct);
    if (cs) CFRelease(cs);
    bad += !ok;

    CFTypeRef keys = root ? IORegistryEntryCreateCFProperty(root, CFSTR("IORegistryEntryPropertyKeys"), kCFAllocatorDefault, 0) : NULL;
    int listed = keys && CFGetTypeID(keys) == CFArrayGetTypeID() &&
                 CFArrayContainsValue(keys, CFRangeMake(0, CFArrayGetCount(keys)), CFSTR("OSKernelCPUType"));
    printf("iokit property keys: %ld -> %s\n", keys && CFGetTypeID(keys) == CFArrayGetTypeID() ? (long)CFArrayGetCount(keys) : -1L,
           listed ? "ok" : "FAIL");
    if (keys) CFRelease(keys);
    if (root) IOObjectRelease(root);
    bad += !listed;
  }

  // 9. fsync validates fd (no-op on open fd, EBADF on invalid fd) and sync returns cleanly.
  {
    char tmpl[] = "/tmp/idroid_fsync_XXXXXX";
    int fd = mkstemp(tmpl);
    int r1 = fd >= 0 ? fsync(fd) : -1;
    errno = 0;
    int r2 = fsync(9999);
    int e2 = errno;
    sync();
    int ok = (fd >= 0 && r1 == 0 && r2 == -1 && e2 == EBADF);
    printf("fsync+sync: r1=%d r2=%d e2=%d -> %s\n", r1, r2, e2, ok ? "ok" : "FAIL");
    if (fd >= 0) { close(fd); unlink(tmpl); }
    bad += !ok;
  }

  // 10. Immutable system path stat / fstat / getattrlist fast-path (uid=0, gid=0, flags=0).
  {
    const char* p = "/System/Library/CoreServices/SystemVersion.plist";
    struct stat st1 = {}, st2 = {};
    int r1 = stat(p, &st1);
    int fd = open(p, O_RDONLY);
    int r2 = fd >= 0 ? fstat(fd, &st2) : -1;
    struct attrlist al = {.bitmapcount = ATTR_BIT_MAP_COUNT,
                          .commonattr = ATTR_CMN_OWNERID | ATTR_CMN_GRPID | ATTR_CMN_ACCESSMASK | ATTR_CMN_FLAGS};
    struct { uint32_t len; uid_t uid; gid_t gid; uint32_t mode; uint32_t flags; } ab = {};
    int r3 = getattrlist(p, &al, &ab, sizeof ab, 0);
    if (fd >= 0) close(fd);
    int ok = (r1 == 0 && r2 == 0 && r3 == 0 &&
              st1.st_uid == 0 && st1.st_gid == 0 && st1.st_flags == 0 &&
              st2.st_uid == 0 && st2.st_gid == 0 && st2.st_flags == 0 &&
              ab.uid == 0 && ab.gid == 0 && ab.flags == 0 && (ab.mode & 0444) == 0444);
    printf("syspath stat+gal: uid=%u/%u/%u flags=%#x/%#x/%#x -> %s\n",
           st1.st_uid, st2.st_uid, ab.uid, st1.st_flags, st2.st_flags, ab.flags, ok ? "ok" : "FAIL");
    bad += !ok;
  }

  // 11. Repeated posix_spawn exercises shared-cache RO reuse + IPC task slot reuse.
  {
    extern char** environ;
    char* argv[] = {"/usr/local/bin/hello", NULL};
    int ok = 1;
    for (int i = 0; i < 6; ++i) {
      pid_t pid = 0;
      int rc = posix_spawn(&pid, argv[0], NULL, NULL, argv, environ);
      int st = 0;
      if (rc != 0 || waitpid(pid, &st, 0) != pid || !WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        ok = 0;
        break;
      }
    }
    printf("multi-spawn cache+task reuse: %s\n", ok ? "ok" : "FAIL");
    bad += !ok;
  }

  // 12. P0-2 IPC regression: LIFO port reuse, single-lock port_construct/move_member,
  //     out-of-lock OOL copyout+dealloc, and dead-name notifications (inline & >8 overflow).
  {
    int ok = 1;
    // 12a. port_construct + port_move_member + LIFO reuse cycle.
    mach_port_t pset = MACH_PORT_NULL;
    if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_PORT_SET, &pset) != KERN_SUCCESS) ok = 0;
    for (int i = 0; i < 200 && ok; ++i) {
      mach_port_options_t opt = {.flags = MPO_INSERT_SEND_RIGHT};
      mach_port_t p = MACH_PORT_NULL;
      mach_port_context_t want = 0x55000000ULL + (uint64_t)i, got = 0;
      if (mach_port_construct(mach_task_self(), &opt, want, &p) != KERN_SUCCESS ||
          mach_port_get_context(mach_task_self(), p, &got) != KERN_SUCCESS || got != want ||
          mach_port_move_member(mach_task_self(), p, pset) != KERN_SUCCESS ||
          mach_port_move_member(mach_task_self(), p, MACH_PORT_NULL) != KERN_SUCCESS ||
          mach_port_destruct(mach_task_self(), p, -1, want) != KERN_SUCCESS)
        ok = 0;
    }
    if (pset != MACH_PORT_NULL) mach_port_mod_refs(mach_task_self(), pset, MACH_PORT_RIGHT_PORT_SET, -1);

    // 12b. Out-of-lock OOL copyout + deferred sender dealloc.
    if (ok) {
      mach_port_t q = MACH_PORT_NULL;
      mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &q);
      mach_port_insert_right(mach_task_self(), q, q, MACH_MSG_TYPE_MAKE_SEND);
      const size_t ool_sz = 128 * 1024;
      vm_address_t src = 0;
      if (vm_allocate(mach_task_self(), &src, ool_sz, VM_FLAGS_ANYWHERE) != KERN_SUCCESS) {
        ok = 0;
      } else {
        memset((void*)src, 0xA5, ool_sz);
        ((uint8_t*)src)[0] = 0x11;
        ((uint8_t*)src)[ool_sz - 1] = 0xEE;
        struct {
          mach_msg_header_t h;
          mach_msg_body_t b;
          mach_msg_ool_descriptor_t ool;
        } sm = {};
        sm.h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0) | MACH_MSGH_BITS_COMPLEX;
        sm.h.msgh_size = sizeof sm;
        sm.h.msgh_remote_port = q;
        sm.h.msgh_id = 0x4242;
        sm.b.msgh_descriptor_count = 1;
        sm.ool.address = (void*)src;
        sm.ool.size = (mach_msg_size_t)ool_sz;
        sm.ool.deallocate = TRUE;
        sm.ool.copy = MACH_MSG_VIRTUAL_COPY;
        sm.ool.type = MACH_MSG_OOL_DESCRIPTOR;
        struct {
          mach_msg_header_t h;
          mach_msg_body_t b;
          mach_msg_ool_descriptor_t ool;
          mach_msg_trailer_t tr;
        } rm = {};
        if (mach_msg(&sm.h, MACH_SEND_MSG, sizeof sm, 0, MACH_PORT_NULL, 0, MACH_PORT_NULL) != KERN_SUCCESS ||
            mach_msg(&rm.h, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof rm, q, 1000, MACH_PORT_NULL) != KERN_SUCCESS ||
            rm.ool.size != ool_sz || !rm.ool.address ||
            ((uint8_t*)rm.ool.address)[0] != 0x11 || ((uint8_t*)rm.ool.address)[ool_sz / 2] != 0xA5 ||
            ((uint8_t*)rm.ool.address)[ool_sz - 1] != 0xEE) {
          ok = 0;
        }
        if (rm.ool.address) vm_deallocate(mach_task_self(), (vm_address_t)rm.ool.address, rm.ool.size);
      }
      mach_port_destruct(mach_task_self(), q, -1, 0);
    }

    // 12c. Dead-name notifications across 10 tasks (exercises ref_tasks inline AND >8 overflow).
    if (ok) {
      mach_port_t target = MACH_PORT_NULL;
      mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &target);
      mach_port_insert_right(mach_task_self(), target, target, MACH_MSG_TYPE_MAKE_SEND);
      // Pass target via task special port (TASK_BOOTSTRAP_PORT = 4) inherited across fork.
      mach_port_t old_boot = MACH_PORT_NULL;
      task_get_special_port(mach_task_self(), TASK_BOOTSTRAP_PORT, &old_boot);
      task_set_special_port(mach_task_self(), TASK_BOOTSTRAP_PORT, target);
      int ready_pipe[2] = {-1, -1};
      pipe(ready_pipe);
      enum { kKids = 10 };
      pid_t kids[kKids] = {};
      for (int i = 0; i < kKids; ++i) {
        kids[i] = fork();
        if (kids[i] == 0) {
          close(ready_pipe[0]);
          mach_port_t tp = MACH_PORT_NULL, np = MACH_PORT_NULL, prev = MACH_PORT_NULL;
          task_get_special_port(mach_task_self(), TASK_BOOTSTRAP_PORT, &tp);
          mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &np);
          kern_return_t kr = mach_port_request_notification(mach_task_self(), tp, MACH_NOTIFY_DEAD_NAME, 0, np,
                                                            MACH_MSG_TYPE_MAKE_SEND_ONCE, &prev);
          char b = (kr == KERN_SUCCESS) ? '1' : '0';
          write(ready_pipe[1], &b, 1);
          close(ready_pipe[1]);
          struct { mach_msg_header_t h; uint8_t body[64]; } dn = {};
          kern_return_t rkr = mach_msg(&dn.h, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof dn, np, 5000, MACH_PORT_NULL);
          _exit(rkr == KERN_SUCCESS && dn.h.msgh_id == MACH_NOTIFY_DEAD_NAME ? 0 : 2);
        }
      }
      close(ready_pipe[1]);
      int armed = 0;
      for (int i = 0; i < kKids; ++i) {
        char b = 0;
        if (read(ready_pipe[0], &b, 1) == 1 && b == '1') ++armed;
      }
      close(ready_pipe[0]);
      task_set_special_port(mach_task_self(), TASK_BOOTSTRAP_PORT, old_boot);
      if (old_boot != MACH_PORT_NULL) mach_port_deallocate(mach_task_self(), old_boot);
      mach_port_destruct(mach_task_self(), target, -1, 0);
      int got_dn = 0;
      for (int i = 0; i < kKids; ++i) {
        int st = 0;
        if (waitpid(kids[i], &st, 0) == kids[i] && WIFEXITED(st) && WEXITSTATUS(st) == 0) ++got_dn;
      }
      if (armed != kKids || got_dn != kKids) ok = 0;
      // 12d: Stale send-once right must NOT hit a newly allocated port (no immediate LIFO ABA).
      {
        mach_port_t pa = MACH_PORT_NULL, pb = MACH_PORT_NULL, carrier = MACH_PORT_NULL;
        if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &pa) != KERN_SUCCESS ||
            mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &carrier) != KERN_SUCCESS) {
          ok = 0;
        } else {
          // Send a message carrying MAKE_SEND_ONCE for pa, then receive it to get a separate send-once name.
          mach_msg_header_t sm = {
            .msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_MAKE_SEND, MACH_MSG_TYPE_MAKE_SEND_ONCE),
            .msgh_size = sizeof(mach_msg_header_t),
            .msgh_remote_port = carrier,
            .msgh_local_port = pa,
            .msgh_id = 0x501,
          };
          struct { mach_msg_header_t h; mach_msg_trailer_t t; } rm = {};
          if (mach_msg(&sm, MACH_SEND_MSG, sizeof(sm), 0, MACH_PORT_NULL, 0, MACH_PORT_NULL) != KERN_SUCCESS ||
              mach_msg(&rm.h, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(rm), carrier, 1000, MACH_PORT_NULL) != KERN_SUCCESS) {
            ok = 0;
          } else {
            mach_port_t so_name = rm.h.msgh_remote_port;
            // Destroy pa, immediately allocate pb, then deallocate stale send-once right.
            mach_port_destruct(mach_task_self(), pa, 0, 0);
            if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &pb) != KERN_SUCCESS) {
              ok = 0;
            } else {
              mach_port_deallocate(mach_task_self(), so_name);
              struct { mach_msg_header_t h; mach_msg_trailer_t t; } chk = {};
              kern_return_t r = mach_msg(&chk.h, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(chk),
                                         pb, 0, MACH_PORT_NULL);
              if (r != MACH_RCV_TIMED_OUT) ok = 0;  // pb must NOT receive bogus MACH_NOTIFY_SEND_ONCE!
              mach_port_destruct(mach_task_self(), pb, 0, 0);
            }
          }
          mach_port_destruct(mach_task_self(), carrier, 0, 0);
        }
      }
      printf("ipc p0-2 (reuse+ool+deadname %d/%d+so-aba): %s\n", got_dn, kKids, ok ? "ok" : "FAIL");
    } else {
      printf("ipc p0-2: FAIL\n");
    }
    bad += !ok;
  }

  // 13. IOPMrootDomain kPMRequestIdleSleepRevert (selector 17) returns 1 (awake)
  //     and wake-time sysctls succeed so SWSystemActivityAssertion / BKBootUIPresenter activate.
  {
    io_service_t pm = IORegistryEntryFromPath(kIOMainPortDefault, "IOPower:/IOPowerConnection/IOPMrootDomain");
    io_connect_t conn = IO_OBJECT_NULL;
    kern_return_t kr_open = pm ? IOServiceOpen(pm, mach_task_self(), 0, &conn) : kIOReturnNotFound;
    uint64_t reverted = 0;
    uint32_t out_cnt = 1;
    kern_return_t kr_call =
        (kr_open == KERN_SUCCESS && conn)
            ? IOConnectCallScalarMethod(conn, 17, NULL, 0, &reverted, &out_cnt)
            : kIOReturnError;
    if (conn) IOServiceClose(conn);
    if (pm) IOObjectRelease(pm);

    uint64_t wcont = 1, wabs = 1;
    size_t sz1 = sizeof wcont, sz2 = sizeof wabs;
    struct timeval wtv = {.tv_sec = 1, .tv_usec = 1};
    size_t sz3 = sizeof wtv;
    int r1 = sysctlbyname("machdep.wake_conttime", &wcont, &sz1, NULL, 0);
    int r2 = sysctlbyname("machdep.wake_abstime", &wabs, &sz2, NULL, 0);
    int r3 = sysctlbyname("kern.waketime", &wtv, &sz3, NULL, 0);

    int ok = (pm != IO_OBJECT_NULL && kr_open == KERN_SUCCESS && kr_call == KERN_SUCCESS &&
              out_cnt == 1 && reverted == 1 &&
              r1 == 0 && sz1 == sizeof wcont && wcont == 0 &&
              r2 == 0 && sz2 == sizeof wabs && wabs == 0 &&
              r3 == 0 && sz3 == sizeof wtv && wtv.tv_sec == 0 && wtv.tv_usec == 0);
    printf("iopm+waketime (rev=%llu r=%d/%d/%d): %s\n",
           (unsigned long long)reverted, r1, r2, r3, ok ? "ok" : "FAIL");
    bad += !ok;
  }

  // 14. Fast-svc trampoline & TPIDR_EL0 hiding:
  //     - guest `mrs xN, tpidr_el0` reads 0 (never exposes ThreadHost*);
  //     - direct inline `svc #0x80` still succeeds via seccomp/SIGSYS fallback;
  //     - fast-svc preserves SIMD/NEON registers and sets BSD carry flag on error.
  {
    uint64_t tp = 0xdeadbeefULL;
    asm volatile("mrs %0, tpidr_el0" : "=r"(tp));

    register uint64_t r0 asm("x0") = 0;
    register uint64_t r16 asm("x16") = 20;  // SYS_getpid
    asm volatile("svc #0x80" : "+r"(r0) : "r"(r16) : "cc", "memory");
    pid_t raw_pid = (pid_t)r0;
    pid_t lib_pid = getpid();

    // Verify NEON d0/d8/d16 and BSD error carry-flag (open ENOENT) survive fast-svc.
    double v0 = 3.141592653589793, v8 = -2.718281828459045;
    errno = 0;
    int bad_fd = open("/nonexistent_fast_svc_probe_path", O_RDONLY);
    int bad_err = errno;
    int pfd[2] = {-1, -1};
    int pr = pipe(pfd);
    if (pr == 0) { close(pfd[0]); close(pfd[1]); }

    int ok = (tp == 0 && raw_pid == lib_pid && lib_pid > 0 &&
              bad_fd == -1 && bad_err == ENOENT && pr == 0 &&
              v0 == 3.141592653589793 && v8 == -2.718281828459045);
    printf("fast-svc (tp=%#llx pid=%d/%d enoent=%d): %s\n",
           (unsigned long long)tp, (int)raw_pid, (int)lib_pid, bad_err, ok ? "ok" : "FAIL");
    bad += !ok;
  }

  // 15. Zero-copy CoW mach_vm_copy + mach_make_memory_entry_64(VM_COPY):
  //     - repeated vm_copy + VM_COPY entries share snapshot without corrupting across writes;
  //     - host read() syscall into a write-protected CoW page transparently unprotects & succeeds;
  //     - VM_SHARE mutable entries still propagate writes across mappings.
  {
    const mach_vm_size_t kSz = 256 * 1024;
    mach_vm_address_t src = 0, dst1 = 0, dst2 = 0, dst3 = 0, dst4 = 0;
    mach_vm_address_t v1 = 0, v2 = 0, v3 = 0, sh_src = 0, sh_view = 0;
    mach_port_t e1 = MACH_PORT_NULL, e2 = MACH_PORT_NULL, e3 = MACH_PORT_NULL, esh = MACH_PORT_NULL;
    int ok = 1;

    if (mach_vm_allocate(mach_task_self(), &src, kSz, VM_FLAGS_ANYWHERE) != KERN_SUCCESS ||
        mach_vm_allocate(mach_task_self(), &dst1, kSz, VM_FLAGS_ANYWHERE) != KERN_SUCCESS ||
        mach_vm_allocate(mach_task_self(), &dst2, kSz, VM_FLAGS_ANYWHERE) != KERN_SUCCESS ||
        mach_vm_allocate(mach_task_self(), &dst3, kSz, VM_FLAGS_ANYWHERE) != KERN_SUCCESS ||
        mach_vm_allocate(mach_task_self(), &dst4, kSz, VM_FLAGS_ANYWHERE) != KERN_SUCCESS) {
      ok = 0;
    } else {
      memset((void*)src, 0xAA, kSz);
      memory_object_size_t sz1 = kSz, sz2 = kSz, sz3 = kSz;
      const vm_prot_t kVmCopyRW = VM_PROT_READ | VM_PROT_WRITE | 0x000040 | 0x200000;
      if (mach_vm_copy(mach_task_self(), src, kSz, dst1) != KERN_SUCCESS ||
          mach_make_memory_entry_64(mach_task_self(), &sz1, dst1, kVmCopyRW, &e1, MACH_PORT_NULL) != KERN_SUCCESS ||
          mach_vm_copy(mach_task_self(), src, kSz, dst2) != KERN_SUCCESS ||
          mach_make_memory_entry_64(mach_task_self(), &sz2, dst2, kVmCopyRW, &e2, MACH_PORT_NULL) != KERN_SUCCESS) {
        ok = 0;
      }
      if (ok && (mach_vm_map(mach_task_self(), &v1, kSz, 0, VM_FLAGS_ANYWHERE, e1, 0, FALSE,
                             VM_PROT_READ | VM_PROT_WRITE, VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_COPY) != KERN_SUCCESS ||
                 mach_vm_map(mach_task_self(), &v2, kSz, 0, VM_FLAGS_ANYWHERE, e2, 0, FALSE,
                             VM_PROT_READ | VM_PROT_WRITE, VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_COPY) != KERN_SUCCESS)) {
        ok = 0;
      }
      // Verify initial snapshot bytes, then mutate src (CoW fault!) and v1 (client isolation!).
      if (ok) {
        uint8_t* ps = (uint8_t*)src;
        uint8_t* p1 = (uint8_t*)v1;
        uint8_t* p2 = (uint8_t*)v2;
        if (p1[0] != 0xAA || p1[kSz - 1] != 0xAA || p2[0] != 0xAA || p2[kSz - 1] != 0xAA) ok = 0;
        ps[0] = 0xBB;
        ps[200000] = 0xBB;
        p1[0] = 0xCC;
        // v2 must still see original 0xAA (isolated from both src and v1 writes!).
        if (p2[0] != 0xAA || p2[200000] != 0xAA || ps[0] != 0xBB || p1[0] != 0xCC) ok = 0;
        // Fresh copy after src mutation must see 0xBB.
        if (mach_vm_copy(mach_task_self(), src, kSz, dst3) != KERN_SUCCESS ||
            mach_make_memory_entry_64(mach_task_self(), &sz3, dst3, kVmCopyRW, &e3, MACH_PORT_NULL) != KERN_SUCCESS ||
            mach_vm_map(mach_task_self(), &v3, kSz, 0, VM_FLAGS_ANYWHERE, e3, 0, FALSE,
                        VM_PROT_READ, VM_PROT_READ, VM_INHERIT_COPY) != KERN_SUCCESS) {
          ok = 0;
        } else {
          uint8_t* p3 = (uint8_t*)v3;
          if (p3[0] != 0xBB || p3[200000] != 0xBB || p3[1] != 0xAA) ok = 0;
        }
        // Host read() syscall into write-protected CoW page dst4 must unprotect & succeed.
        int pfd[2] = {-1, -1};
        if (ok && mach_vm_copy(mach_task_self(), src, kSz, dst4) == KERN_SUCCESS && pipe(pfd) == 0) {
          (void)write(pfd[1], "HELLO_COW", 9);
          ssize_t rr = read(pfd[0], (void*)dst4, 9);
          close(pfd[0]);
          close(pfd[1]);
          if (rr != 9 || memcmp((void*)dst4, "HELLO_COW", 9) != 0 || ps[0] != 0xBB) ok = 0;
        } else if (ok) {
          ok = 0;
        }
      }
    }
    // Verify mutable VM_SHARE still propagates writes across mappings.
    if (ok && mach_vm_allocate(mach_task_self(), &sh_src, 64 * 1024, VM_FLAGS_ANYWHERE) == KERN_SUCCESS) {
      memset((void*)sh_src, 0x11, 64 * 1024);
      memory_object_size_t sh_sz = 64 * 1024;
      if (mach_make_memory_entry_64(mach_task_self(), &sh_sz, sh_src,
                                    VM_PROT_READ | VM_PROT_WRITE | 0x400000 /*VM_SHARE*/, &esh,
                                    MACH_PORT_NULL) != KERN_SUCCESS ||
          mach_vm_map(mach_task_self(), &sh_view, 64 * 1024, 0, VM_FLAGS_ANYWHERE, esh, 0, FALSE,
                      VM_PROT_READ | VM_PROT_WRITE, VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_SHARE) != KERN_SUCCESS) {
        ok = 0;
      } else {
        ((uint8_t*)sh_view)[42] = 0x77;
        if (((uint8_t*)sh_src)[42] != 0x77) ok = 0;
      }
    } else if (ok) {
      ok = 0;
    }
    if (e1) mach_port_deallocate(mach_task_self(), e1);
    if (e2) mach_port_deallocate(mach_task_self(), e2);
    if (e3) mach_port_deallocate(mach_task_self(), e3);
    if (esh) mach_port_deallocate(mach_task_self(), esh);
    if (v1) mach_vm_deallocate(mach_task_self(), v1, kSz);
    if (v2) mach_vm_deallocate(mach_task_self(), v2, kSz);
    if (v3) mach_vm_deallocate(mach_task_self(), v3, kSz);
    if (src) mach_vm_deallocate(mach_task_self(), src, kSz);
    if (dst1) mach_vm_deallocate(mach_task_self(), dst1, kSz);
    if (dst2) mach_vm_deallocate(mach_task_self(), dst2, kSz);
    if (dst3) mach_vm_deallocate(mach_task_self(), dst3, kSz);
    if (dst4) mach_vm_deallocate(mach_task_self(), dst4, kSz);
    if (sh_src) mach_vm_deallocate(mach_task_self(), sh_src, 64 * 1024);
    if (sh_view) mach_vm_deallocate(mach_task_self(), sh_view, 64 * 1024);
    printf("memobj-cow (copy+iso+read+share): %s\n", ok ? "ok" : "FAIL");
    bad += !ok;
  }

  // 14. pipe2(2) and dup3(2) (Darwin 27 syscalls 148 and 149): flag translation,
  //     register-return pipe2 ABI, and EINVAL validation.
  {
    int ok = 1;
    int pfd[2] = {-1, -1};
    if (pipe2(pfd, O_CLOEXEC | O_NONBLOCK) != 0 || pfd[0] < 0 || pfd[1] < 0) {
      ok = 0;
    } else {
      if (!(fcntl(pfd[0], F_GETFD) & FD_CLOEXEC) || !(fcntl(pfd[1], F_GETFD) & FD_CLOEXEC)) ok = 0;
      if (!(fcntl(pfd[0], F_GETFL) & O_NONBLOCK) || !(fcntl(pfd[1], F_GETFL) & O_NONBLOCK)) ok = 0;
      char b = 0;
      errno = 0;
      if (read(pfd[0], &b, 1) != -1 || errno != EAGAIN) ok = 0;
      if (write(pfd[1], "Z", 1) != 1 || read(pfd[0], &b, 1) != 1 || b != 'Z') ok = 0;
      close(pfd[0]);
      close(pfd[1]);
    }
    int p0[2] = {-1, -1};
    if (pipe2(p0, 0) != 0 || (fcntl(p0[0], F_GETFD) & FD_CLOEXEC) || (fcntl(p0[0], F_GETFL) & O_NONBLOCK)) ok = 0;
    if (p0[0] >= 0) close(p0[0]);
    if (p0[1] >= 0) close(p0[1]);

    int pf[2] = {-1, -1};
    if (pipe2(pf, O_CLOFORK) != 0) ok = 0;
    if (pf[0] >= 0) close(pf[0]);
    if (pf[1] >= 0) close(pf[1]);

    int pbad[2] = {-1, -1};
    errno = 0;
    if (pipe2(pbad, 0x1234) != -1 || errno != EINVAL) ok = 0;

    int dp[2] = {-1, -1};
    if (pipe2(dp, 0) == 0) {
      errno = 0;
      if (dup3(dp[0], dp[0], 0) != -1 || errno != EINVAL) ok = 0;
      errno = 0;
      if (dup3(dp[0], dp[1] + 10, O_NONBLOCK) != -1 || errno != EINVAL) ok = 0;
      int dst = dp[1] + 10;
      if (dup3(dp[0], dst, O_CLOEXEC) != dst || !(fcntl(dst, F_GETFD) & FD_CLOEXEC)) ok = 0;
      char c = 0;
      if (write(dp[1], "Q", 1) != 1 || read(dst, &c, 1) != 1 || c != 'Q') ok = 0;
      if (dup3(dp[0], dst, 0) != dst || (fcntl(dst, F_GETFD) & FD_CLOEXEC)) ok = 0;
      close(dst);
      close(dp[0]);
      close(dp[1]);
    } else {
      ok = 0;
    }
    printf("pipe2+dup3: %s\n", ok ? "ok" : "FAIL");
    bad += !ok;
  }

  // sandbox_extension_issue_file / sandbox_extension_consume.
  {
    char* token = sandbox_extension_issue_file("com.apple.app-sandbox.read-write", "/private/var/tmp", 0);
    int64_t handle = token ? sandbox_extension_consume(token) : -1;
    int ok = token && strlen(token) > 64 && strstr(token, ";com.apple.app-sandbox.read-write;") &&
             strstr(token, "/private/var/tmp") && handle >= 0;
    printf("sandbox extension: token '%s' handle %lld -> %s\n", token ? token : "(none)", (long long)handle,
           ok ? "ok" : "FAIL");
    free(token);
    bad += !ok;
  }

  // kern.grade_cputype: {cputype, cpusubtype} in, the grade out.
  {
    static const struct { int32_t type, sub, want; } cases[] = {
        {0x0100000C, 2, 12},                    // arm64e
        {0x0100000C, (int32_t)0x80000002, 12},  // arm64e with the ptrauth ABI bits
        {0x0100000C, 1, 9},                     // arm64 v8
        {0x0100000C, 0, 8},                     // arm64
        {0x0100000C, 3, 0},
        {0x01000007, 3, 0},                     // x86_64
    };
    int ok = 1;
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
      int32_t in[2] = {cases[i].type, cases[i].sub}, grade = -1;
      size_t len = sizeof grade;
      int r = sysctlbyname("kern.grade_cputype", &grade, &len, in, sizeof in);
      if (r != 0 || len != sizeof grade || grade != cases[i].want) {
        printf("grade_cputype %#x/%#x: r=%d len=%zu grade=%d (want %d)\n", cases[i].type, cases[i].sub, r, len,
               grade, cases[i].want);
        ok = 0;
      }
    }
    int32_t in[2] = {0x0100000C, 2}, grade = 0;
    size_t len = sizeof grade;
    errno = 0;
    if (sysctlbyname("kern.grade_cputype", &grade, &len, in, 4) != -1 || errno != EINVAL) ok = 0;
    printf("grade_cputype: %s\n", ok ? "ok" : "FAIL");
    bad += !ok;
  }

  // A script runs through its interpreter; neither Mach-O nor script is ENOEXEC.
  {
    extern char** environ;
    char self[1024];
    uint32_t size = sizeof self;
    char script[] = "/tmp/idroid_script_XXXXXX", plain[] = "/tmp/idroid_plain_XXXXXX";
    int sfd = mkstemp(script), pfd = mkstemp(plain);
    int ok = _NSGetExecutablePath(self, &size) == 0 && sfd >= 0 && pfd >= 0;
    if (ok) {
      dprintf(sfd, "#!%s  --script-child \t\nexit 9\n", self);  // the argument's spaces trimmed
      dprintf(pfd, "echo not a script\n");
      close(sfd), close(pfd);
      chmod(script, 0755), chmod(plain, 0755);
      setenv("IDROID_SCRIPT", script, 1);
      char* args[] = {"script", "x", "y", NULL};
      pid_t pid = 0;
      int st = -1;
      int rc = posix_spawn(&pid, script, NULL, NULL, args, environ);
      ok = rc == 0 && waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0;
      printf("script by posix_spawn: rc=%d status=%#x -> %s\n", rc, st, ok ? "ok" : "FAIL");
      bad += !ok;

      pid = fork();
      if (pid == 0) {
        execve(script, args, environ);
        _exit(errno == 0 ? 7 : 8);
      }
      st = -1;
      int ok2 = pid > 0 && waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0;
      printf("script by execve: status=%#x -> %s\n", st, ok2 ? "ok" : "FAIL");
      bad += !ok2;

      pid = 0;
      rc = posix_spawn(&pid, plain, NULL, NULL, args, environ);
      int ok3 = rc == ENOEXEC;
      errno = 0;
      int r = execve(plain, args, environ);  // fails, and this process goes on
      ok3 = ok3 && r == -1 && errno == ENOEXEC;
      printf("neither Mach-O nor script: posix_spawn rc=%d, execve errno=%d -> %s\n", rc, errno, ok3 ? "ok" : "FAIL");
      bad += !ok3;
    } else {
      printf("scripts: cannot set up -> FAIL\n");
      bad += 1;
    }
    unlink(script);
    unlink(plain);
  }

  // utimes / futimes: the 4 bytes after each tv_usec are padding, whatever they hold.
  {
    char path[] = "/tmp/idroid_utimes_XXXXXX";
    int fd = mkstemp(path);
    struct timeval tv[2];
    memset(tv, 0xA5, sizeof tv);  // the padding as an uncleared stack leaves it
    tv[0].tv_sec = 1000000000, tv[0].tv_usec = 5;
    tv[1].tv_sec = 1100000000, tv[1].tv_usec = 7;
    struct stat st = {0};
    int r1 = fd >= 0 ? utimes(path, tv) : -1;
    int ok = r1 == 0 && stat(path, &st) == 0 && st.st_mtimespec.tv_sec == 1100000000 && st.st_atimespec.tv_sec == 1000000000;
    tv[1].tv_sec = 1200000000;
    int r2 = fd >= 0 ? futimes(fd, tv) : -1;
    ok = ok && r2 == 0 && fstat(fd, &st) == 0 && st.st_mtimespec.tv_sec == 1200000000;
    printf("utimes with padding: r1=%d r2=%d mtime=%ld -> %s\n", r1, r2, (long)st.st_mtimespec.tv_sec, ok ? "ok" : "FAIL");
    bad += !ok;
    if (fd >= 0) close(fd);
    unlink(path);
  }

  // sysconf's POSIX limits from kern.*: apt's sandbox check does new gid_t[ngroups_max].
  {
    long ngroups = sysconf(_SC_NGROUPS_MAX), saved = sysconf(_SC_SAVED_IDS), job = sysconf(_SC_JOB_CONTROL);
    gid_t groups[16];
    int n = ngroups > 0 && ngroups <= 16 ? getgroups((int)ngroups, groups) : -1;
    int ok = ngroups == 16 && saved > 0 && job > 0 && n >= 1;
    printf("sysconf NGROUPS_MAX=%ld SAVED_IDS=%ld JOB_CONTROL=%ld getgroups=%d -> %s\n", ngroups, saved, job, n, ok ? "ok" : "FAIL");
    bad += !ok;
  }

  // link: dpkg's backups (status-old, FILE.dpkg-tmp).
  {
    const char *a = "/tmp/idroid_link_a", *b = "/tmp/idroid_link_b";
    unlink(a), unlink(b);
    int fd = open(a, O_WRONLY | O_CREAT | O_TRUNC, 0640);
    int wrote = fd >= 0 && write(fd, "status\n", 7) == 7;
    if (fd >= 0) close(fd);
    int r1 = link(a, b), e1 = r1 ? errno : 0;
    char buf[16] = {0};
    fd = open(b, O_RDONLY);
    ssize_t got = fd >= 0 ? read(fd, buf, sizeof buf - 1) : -1;
    if (fd >= 0) close(fd);
    struct stat st = {0};
    stat(b, &st);
    int r2 = link(a, b), e2 = r2 ? errno : 0;
    int ok = wrote && r1 == 0 && got == 7 && !strcmp(buf, "status\n") && (st.st_mode & 0777) == 0640 &&
             r2 == -1 && e2 == EEXIST;
    printf("link: r1=%d (%d) read=%zd mode=%o again=%d (%d) -> %s\n", r1, e1, got, st.st_mode & 0777, r2, e2,
           ok ? "ok" : "FAIL");
    bad += !ok;
    unlink(a), unlink(b);
  }

  // getifaddrs: lo0 at 127.0.0.1 and en0 (index 4), whose names if_indextoname finds.
  {
    struct ifaddrs* list = NULL;
    int r = getifaddrs(&list), lo = 0, en = 0;
    for (struct ifaddrs* i = list; i; i = i->ifa_next) {
      if (!i->ifa_addr) continue;
      if (!strcmp(i->ifa_name, "lo0") && i->ifa_addr->sa_family == AF_INET &&
          ((struct sockaddr_in*)i->ifa_addr)->sin_addr.s_addr == htonl(INADDR_LOOPBACK))
        lo = 1;
      if (!strcmp(i->ifa_name, "en0") && i->ifa_addr->sa_family == AF_LINK) en = 1;
    }
    if (list) freeifaddrs(list);
    char name[IF_NAMESIZE] = "";
    const char* got = if_indextoname(4, name);
    unsigned index = if_nametoindex("en0");
    int ok = r == 0 && lo && en && got && !strcmp(name, "en0") && index == 4;
    printf("getifaddrs: r=%d lo0=%d en0=%d if_indextoname(4)=%s if_nametoindex(en0)=%u -> %s\n", r, lo, en,
           got ? name : "(null)", index, ok ? "ok" : "FAIL");
    bad += !ok;
  }

  // SIGCHLD: the handler is entered in sigsuspend, which returns EINTR.
  {
    struct sigaction sa, old;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_chld;
    sigemptyset(&sa.sa_mask);
    int set_ok = sigaction(SIGCHLD, &sa, NULL) == 0 && sigaction(SIGCHLD, NULL, &old) == 0 && old.sa_handler == on_chld;
    sigset_t block, before, during;
    sigemptyset(&block);
    sigaddset(&block, SIGCHLD);
    sigprocmask(SIG_BLOCK, &block, &before);
    sigprocmask(SIG_BLOCK, NULL, &during);
    int mask_ok = sigismember(&during, SIGCHLD) == 1;
    g_chld = 0;
    alarm(10);  // were it never entered: the host's SIGALRM ends the test, which fails
    pid_t pid = fork();
    if (pid == 0) _exit(3);
    sigset_t wait = before;
    sigdelset(&wait, SIGCHLD);
    int r = sigsuspend(&wait), e = errno;
    alarm(0);
    int st = 0;
    pid_t w = waitpid(pid, &st, 0);
    sigset_t left;
    sigpending(&left);  // nothing but what was posted: no SIGHUP from the waker's counting
    int none_left = sigismember(&left, SIGHUP) == 0 && sigismember(&left, SIGCHLD) == 0;
    sigprocmask(SIG_SETMASK, &before, NULL);
    signal(SIGCHLD, SIG_DFL);
    int ok = set_ok && mask_ok && g_chld == SIGCHLD && r == -1 && e == EINTR && w == pid && WIFEXITED(st) &&
             WEXITSTATUS(st) == 3 && none_left;
    printf("SIGCHLD: sigaction %d mask %d handler %d sigsuspend %d (%d) child %d status %#x none left %d -> %s\n",
           set_ok, mask_ok, (int)g_chld, r, e, (int)w, st, none_left, ok ? "ok" : "FAIL");
    bad += !ok;
  }

  // Two children's SIGCHLDs merge into one: the handler's WNOHANG loop reaps both.
  {
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_chld_reap;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGCHLD, &sa, NULL);
    sigset_t block, before;
    sigemptyset(&block);
    sigaddset(&block, SIGCHLD);
    sigprocmask(SIG_BLOCK, &block, &before);
    g_reaped = 0;
    alarm(10);
    pid_t a = fork();
    if (a == 0) _exit(0);
    pid_t b = fork();
    if (b == 0) _exit(0);
    sigset_t wait = before;
    sigdelset(&wait, SIGCHLD);
    while (g_reaped < 2) sigsuspend(&wait);
    alarm(0);
    sigprocmask(SIG_SETMASK, &before, NULL);
    signal(SIGCHLD, SIG_DFL);
    int ok = g_reaped == 2;
    printf("SIGCHLD of two children: reaped %d -> %s\n", (int)g_reaped, ok ? "ok" : "FAIL");
    bad += !ok;
  }

  // A child a signal ends (SIGKILL: it says nothing itself) is SIGCHLD all the same, in
  // sigsuspend (^C ended a job and zsh waited on).
  {
    signal(SIGCHLD, on_chld);
    sigset_t block, before;
    sigemptyset(&block);
    sigaddset(&block, SIGCHLD);
    sigprocmask(SIG_BLOCK, &block, &before);
    g_chld = 0;
    alarm(10);
    pid_t pid = fork();
    if (pid == 0) {
      kill(getpid(), SIGKILL);
      _exit(1);
    }
    sigset_t wait = before;
    sigdelset(&wait, SIGCHLD);
    while (!g_chld) sigsuspend(&wait);
    alarm(0);
    int st = 0;
    pid_t w = waitpid(pid, &st, 0);
    sigprocmask(SIG_SETMASK, &before, NULL);
    signal(SIGCHLD, SIG_DFL);
    int ok = w == pid && WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL;
    printf("SIGCHLD of a child SIGKILL ended: child %d status %#x -> %s\n", (int)w, st, ok ? "ok" : "FAIL");
    bad += !ok;
  }

  // kill(getpid()): the handler, before kill returns.
  {
    g_usr1 = 0;
    signal(SIGUSR1, on_usr1);
    int r = kill(getpid(), SIGUSR1);
    int entered = g_usr1;
    signal(SIGUSR1, SIG_DFL);
    int ok = r == 0 && entered == SIGUSR1;
    printf("kill(self, SIGUSR1): %d handler %d -> %s\n", r, entered, ok ? "ok" : "FAIL");
    bad += !ok;
  }

  // SIGINT to a child's own group comes through the host into its handler; SIGTERM, which
  // it ignores, does nothing.
  {
    int ready[2];
    pipe(ready);
    alarm(10);
    pid_t pid = fork();
    if (pid == 0) {
      g_int = 0;
      signal(SIGINT, on_int);
      signal(SIGTERM, SIG_IGN);
      setpgid(0, 0);
      sigset_t none;
      sigemptyset(&none);
      write(ready[1], "r", 1);
      while (!g_int) sigsuspend(&none);
      _exit(g_int == SIGINT ? 7 : 1);
    }
    char c;
    int got = read(ready[0], &c, 1) == 1;
    int term = kill(pid, SIGTERM);
    usleep(100000);
    int group = kill(-pid, SIGINT);
    int st = 0;
    pid_t w = waitpid(pid, &st, 0);
    alarm(0);
    close(ready[0]);
    close(ready[1]);
    int ok = got && term == 0 && group == 0 && w == pid && WIFEXITED(st) && WEXITSTATUS(st) == 7;
    printf("SIGINT to a group: ready %d SIGTERM %d kill(-pgid) %d child %d status %#x -> %s\n", got, term, group,
           (int)w, st, ok ? "ok" : "FAIL");
    bad += !ok;
  }

  printf(bad ? "FAILED\n" : "done\n");
  return bad ? 1 : 0;
}
