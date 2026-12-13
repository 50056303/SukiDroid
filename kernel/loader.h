// SPDX-License-Identifier: GPL-3.0-or-later

// Builds a guest process image: the shared cache, the commpages, the main executable and
// the initial stack dyld expects (KernelArgs).
#pragma once
#include <cstdint>

namespace idroid::loader {

struct SharedCache {
  uint64_t base = 0;   // mapped address of the first subcache header
  uint64_t size = 0;   // shared region size (end of the last mapping - base)
  uint8_t uuid[16] = {};
  uint64_t dyld_entry = 0;  // dyldInCacheEntry
  uint64_t dyld_mh = 0;     // dyldInCacheMH
  uint64_t dev = 0, ino = 0;
  uint64_t dynamic_offset = 0, dynamic_size = 0;
};
extern SharedCache g_cache;

// (device, inode) -> guest path for the files the kernel opened itself (fsgetpath).
void register_file(uint64_t dev, uint64_t ino, const char* guest_path);
const char* known_path(uint64_t dev, uint64_t ino);

// Maps every subcache found in the guest directory with the cache (resolved under the
// root). Fatal on failure.
// The guest directory of the firmware's shared cache (the OS cryptex's, or the System
// volume's where the firmware has no cryptex).
const char* shared_cache_dir();
void map_shared_cache(const char* guest_dir);
// Resets guest VM and prepares the shared cache for a fresh exec: when this process
// inherited pristine read-only/RX shared cache mappings, keeps them intact and only
// remaps the writable subcache data segments; otherwise performs a full vm::reset +
// map_shared_cache.
void reset_and_map_shared_cache(const char* guest_dir);

struct Image {
  uint64_t mh = 0;  // address of the image's mach_header_64
  uint64_t entry = 0;  // LC_UNIXTHREAD pc (dyld), slid
  uint64_t dev = 0, ino = 0;
  // dyld's dyld_all_image_infos (its __all_image_info section), slid: what XNU's exec gives
  // the task (task_set_dyld_info) and task_info(TASK_DYLD_INFO) answers. 0 where none.
  uint64_t all_image_info = 0, all_image_info_size = 0;
};
// Maps /usr/lib/dyld (MH_DYLINKER) at a slide. Returns 0 or a Darwin errno.
int map_dylinker(const char* guest_path, Image* out);
// Rewrites `mrs xN, tpidrro_el0` to `mov xN, x18` in a writable code range.
void rewrite_tpidrro(uint64_t addr, uint64_t len);
// Maps an arm64/arm64e MH_EXECUTE, thin or fat (macho_slice). Returns 0 or a Darwin errno.
int map_executable(const char* guest_path, Image* out);

// XNU's grade_binary for an arm64 slice on this arm64e iPhone (bsd/dev/arm64/kern_machdep.c,
// grade_arm64e_binary): arm64e of the current pointer-authentication ABI (versioned, version
// 0) above arm64, of a later one below arm64 but runnable, and unversioned arm64e (iOS 13's
// toolchains, "arm64e.old") not at all; arm64 v8 above arm64 all. 0: cannot run.
int grade_arm64(uint32_t cputype, uint32_t cpusubtype);

// Where a Mach-O's arm64 code begins in its file: 0 for a thin one; for a fat one
// (FAT_MAGIC or FAT_MAGIC_64) its slice of the highest grade_arm64, as XNU would choose.
// (kern.grade_cputype stays lenient with unversioned arm64e: see bsd_sysctl.cpp.)
// -1 where a fat file has none it can run.
int64_t macho_slice(int fd);

// Allocates the main thread's stack and writes KernelArgs:
//   [mh] [argc] argv... 0 envp... 0 apple... 0
// Returns the initial sp.
uint64_t build_stack(const Image& exe, const char* guest_path, int argc, const char* const* argv,
                     const char* const* envp, uint64_t* stack_lo, uint64_t* stack_hi, uint32_t main_thread_port);

}  // namespace idroid::loader
