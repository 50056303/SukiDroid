// SPDX-License-Identifier: GPL-3.0-or-later

// Which device the firmware in the root is for: what sysctl and the framebuffer report.
// fwprep writes it beside the IOKit registry (/System/Library/Caches/idroid/identity, lines
// of key=value) from the device tree and the root's SystemVersion.plist; a root without
// the file is the phone's (iPhone14,7 on iOS 27.2.1), as every root was before there was one.
#pragma once
#include <cstdint>

namespace idroid::identity {

struct Identity {
  char machine[32] = "iPhone14,7";      // hw.machine, hw.product
  char board[32] = "D27AP";             // hw.model, hw.target
  char target_type[32] = "D27";         // hw.targettype
  char hostname[32] = "iPhone";
  char os_build[32] = "24B156";         // kern.osversion
  char os_version[32] = "27.2.1";       // kern.osproductversion
  char os_release[32] = "27.2.0";       // kern.osrelease: the kernel's Darwin version
  char kern_version[192] =
      "Darwin Kernel Version 27.2.0: Tue Oct 13 21:26:30 PDT 2026; root:xnu-13432.42.3~28/RELEASE_ARM64_T8110";
  uint32_t panel_width = 1170, panel_height = 2532, panel_ppi = 460;
};

// Read once a process, from the root set at start, with the panel the app asked for over
// the root's (set_panel).
const Identity& get();
// The panel ikernel reports instead of the root's (--panel: the app's display settings),
// in pixels and pixels an inch (0: the root's). Set before the first guest process: every
// process is a fork of the first and keeps it.
void set_panel(uint32_t width, uint32_t height, uint32_t ppi);
// The UI scale the device tree's chosen node gives (--display-scale), which MobileGestalt
// answers as main-screen-scale and every UIKit size follows; 0 where the registry's stands.
void set_display_scale(uint32_t scale);
uint32_t display_scale();
// Whether the root is a phone's (the firmware iDroid was made for).
bool phone();

}  // namespace idroid::identity
