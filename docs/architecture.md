# Architecture & Layout

Technical overview of how iDroid runs unmodified iOS user space on Android, how the Android
app and links are structured, and where everything lives in the repository.

## Core design

- **`ikernel` plays XNU.** `ikernel` (`kernel/`, static C++20 arm64 binary) maps the
  firmware's dyld shared cache, `dyld`, and the target Mach-O executable, then enters guest
  code. Every `svc #0x80` the guest executes is trapped by a `seccomp` filter keyed on the
  instruction's address and answered by `ikernel`: BSD system calls, Mach traps, Mach IPC
  (ports, rights, messages, port sets, MIG requests to kernel objects), `kqueue`/`kevent`,
  the pthread workqueue, and IOKit.
- **Each iOS process is a Linux process**, created by `fork`. The kernel state shared across
  processes (ports, messages, the process table, IOSurfaces, memory entries) lives in a
  single shared memory arena.
- **One-time shared cache preparation (`fwprep cache`).** Ahead of boots, the dyld shared
  cache is rebased at slide 0 with thread-pointer reads rewritten. `arm64e` code runs with
  pointer-authentication keys switched off (requires Linux 5.13+ on CPUs with PAuth; Linux
  5.10 suffices on CPUs without PAuth), so signed pointers behave as plain pointers. Where a
  processor lacks Armv8.3 features (RCpc, JSCVT, PAuth), authenticated branches and loads
  are rewritten to plain forms (and `LDAPR` to `LDAR` when RCpc is absent); remaining
  unsupported instructions trap and are handled in software by `ikernel` (`isa_compat.cpp`,
  experimental).
- **Hardware is described, not emulated.** The IOKit registry is generated from the phone's
  own device tree (`fwprep registry`). Without GPU acceleration, the display is a
  framebuffer service that Core Animation's software renderer draws into; touch, buttons,
  the ring/silent switch, the phone's accelerometer, gyroscope and magnetometer, and the
  device motion and device orientation its motion coprocessor would report are HID event
  services. With GPU acceleration, Metal runs over Vulkan on the phone's GPU
  ([gpu/README.md](../gpu/README.md)). Speaker output is handled by iDroid's own driver
  inside iOS (`guest/audio`), loaded by iOS's audio server as a third-party plugin.
- **The Android app is the phone.** The app packages `ikernel` (and `fwprep` / `gpu-host`
  where built) as native libraries under `lib/arm64/`, stores the firmware in its private
  data directory, boots `launchd` when opened, presents the screen, and plays audio. Every
  iOS process is a child of the app's process, with its UID, inside its sandbox.

## Firmware preparation (`tools/fwprep`)

`tools/fwprep` (Go, with cgo for LZFSE) is the single implementation of every firmware
preparation step, compiled both as `libfwprep.so` for the Android app and as a host binary
(`build/host/fwprep`) for computer-side scripts:

1. **Firmware download / import (`SetupActivity`, `FirmwareDownload.java`).** The app
   downloads the three IPSW members it needs (the device tree, the System volume, and the OS
   cryptex — ~11 GB) from Apple's CDN via HTTP byte ranges, resumable and verified against
   the ZIP's CRCs, into `files/firmware/` (or reads them directly from a local IPSW on the
   phone).
2. **Unpacking (`fwprep install`).** Reads the APFS images directly out of the AEA archives
   (using the key from the URL Apple embeds in them) and unpacks the System volume and OS
   cryptex into the root directory.
3. **Shared cache (`fwprep cache`).** Rebases at slide 0, rewrites thread-pointer accesses
   and ISA compatibility instructions (`-ldar`, `-nopauth`), and applies `codePatches`
   defined in `tools/fwprep/cache.go`.
4. **IOKit registry (`fwprep registry`).** Compiles the device tree into
   `System/Library/Caches/idroid/registry.bin`. The app refreshes older registries at boot.
   For local IPSW installs without a retained tree, fwprep updates the battery and motion
   sensor services in the existing registry and leaves the Data volume in place.
5. **Data volume (`fwprep data`).** Creates what a restore leaves on an iPhone: Data volume
   directories, persona manifest, finished Setup Assistant state, missing-hardware daemons
   disabled, lock screen switched off (`SBDontLockEver` as a managed preference; keep it
   with `-lockscreen` / `IDROID_LOCKSCREEN=1`), and the sparse APFS disk image formatted by
   the firmware's own `newfs_apfs` (what `/dev/disk0s1` reads as for boot-time `fsck`; the
   files themselves live in the root directory).
6. **Launchd jobs (`fwprep job`).** Registers iDroid's own guest daemons into the firmware's
   `launchd` job cache (`/System/Library/xpc/launchd.plist`).
7. **Jailbreak (`fwprep jailbreak`, `tools/fwprep/jailbreak.go`).** Rootful: unpacks a
   Procursus bootstrap (`.tar.zst`, `iphoneos-arm64/1700`) straight into the root, keeping any
   file the firmware already has (as Procursus's own loaders do with `tar -k`), giving each
   new file its owner and mode as ikernel's `user.idroid.*` attributes, and listing what it
   made in `System/Library/Caches/idroid/jailbreak.files`. It writes
   `/usr/libexec/idroid-jbinit` (and `fwprep job`, before every boot, keeps a jailbroken
   root's current), which the job `dev.idroid.jailbreak` runs as root at every boot:
   `prep_bootstrap.sh` once, the password of `mobile`/`root` and the package manager the app
   queued in `/private/var/idroid/jailbreak` (through `apt`, mending missing dependencies
   first as `apt --fix-broken install` does, and choosing a provider of a virtual package
   where apt will not: the bootstrap's `libkrw0` wants a `libkrw0-plugin`), then `uicache`
   where `/Applications` changed (logged in `jbinit.log` there). Since launchd reads only its
   job cache, the bootstrap's `/Library/LaunchDaemons` (sshd and others) go into it too, each
   time the jobs are refreshed, keyed `/System/Library/LaunchDaemons/jailbreak.NAME.plist`:
   iOS 26's launchd starts no job keyed by a path outside `/System/Library/LaunchDaemons`.
   `-remove` takes away what the manifest lists and what `dpkg` installed since, leaving the
   firmware's files.
8. **Feature flags (`fwprep featureflag`).** Sets a feature of
   `/System/Library/FeatureFlags/Domain/DOMAIN.plist` (Settings' Solarium switch is
   `-domain SwiftUI -feature Solarium -enabled false`), keeping the firmware's copy under
   `System/Library/Caches/idroid/featureflags/` so `-enabled default` restores it. The root is
   a writable directory, so nothing needs `mount -o rw /`.

### A second device: Apple Watch (experimental)

`fwprep install -device Watch7,1` makes a root out of watchOS 27.2 (24S118) for an Apple
Watch Series 9 the same way. What differs is the firmware's, and fwprep and ikernel take it
from the firmware, not from a switch:

- **No OS cryptex.** The shared cache is on the System volume; `ikernel` looks for it in
  the cryptex first and then there. The code patches are chosen by the cache's UUID.
- **Identity.** `fwprep registry` writes `System/Library/Caches/idroid/identity` (model,
  board, system version, panel) beside the registry for a root that is not the phone's;
  `ikernel` answers `sysctl` and sizes the framebuffer from it, and is the phone without it.
  The panel's shape reaches the app too: the GPU's host draws the guest's panel size
  (`Gpu.java` passes the identity's `panel_width`/`panel_height` as `--mode`), and
  `PanelView` lays the panel out by the size the display link's pictures carry
  (`DisplayLink.frameSize`), which is that mode's: under hardware rendering the pictures go
  to the layer, not through the link's frames, so the view's bitmap never sees them. A
  watch's case keeps its own geometry (`WatchCase`), so its layout ignores the host's size.
- **No personas.** A watch's `launchd` spawns nothing into a persona; a process without one
  is in the system persona there.
- **Carousel, not SpringBoard**, is kept in the job cache; setup (pairing with a phone) is
  skipped with the firmware's own `ForceNoBuddy`.

The watch's faces need Metal (without a device NanoTimeKit shows a fallback face): the watch
draws through the GPU's host as the phone does, where the host takes the phone's GPU, with the
Metal bundle linked once more for watchOS (`scripts/build-gpu.sh`, `gpu/bundle/compat/watch`);
on the CPU elsewhere. It is told it runs on its battery (a watch that charges shows Nightstand
mode when left alone) unless Settings says it is on its charger.

In the app, `Device` names the two devices; the watch's root, firmware and logs are under
`files/watch/`, the phone's where they always were, and the settings switch between them
(one runs at a time). The watch's panel is drawn a whole number of times its
own pixels inside a case (`WatchCase`), whose Digital Crown turns under a finger: the panel
link's `IDCR` message, which ikernel hands on as a scroll event.

### GiOS: iPadOS 17.6.1 as an iPhone

`fwprep install -device iPad13,18` makes GiOS ("Generic iOS 17.6.1") out of the iPadOS 17.6.1
(21G101) of an iPad (10th generation, Wi-Fi), and then tells it it is an iPhone. Its firmware
differs from the phone's in its containers, which fwprep reads where they are:

- **A UDIF System volume, not AEA.** `udif.go` reads the APFS partition of the image in place
  through its `mish` block tables (LZFSE, raw and zero runs), keeping recent decoded runs.
- **A deflated cryptex.** The OS cryptex is the one IPSW member compressed in the ZIP: the
  app inflates it as it downloads it, and fwprep (`localipsw.go`) when it reads a local IPSW.
- **Its shared cache** has slide info v3 (iOS 17's) where the others have v5; the code patches
  are chosen by its UUID as before. Its dyld switches to the copy in the cache, which asks
  `task_info(TASK_DYLD_INFO)` for its predecessor's `dyld_all_image_infos` and records its own
  with `proc_info`'s `SET_DYLD_IMAGES`: ikernel answers both from the `__all_image_info`
  section it finds in dyld. The cache's dynamic region is written in the version the cache's
  dyld names (`dyld_data    v0` for iOS 17's; v3 otherwise).

What makes it an iPhone is MobileGestalt's, which reads the device tree's root (`model`,
`compatible`, `target-type`) and its `product` node (`artwork-device-idiom`,
`artwork-device-subtype`, `artwork-scale-factor`, and `product-id`, the 20 bytes
`MGIsDeviceOfType` compares: with the iPad's, `locationd` took itself for an iPad's and
crashed on a keyboard cover's sensor). `gestalt.go` has the profiles of every iPhone from the
XR to the 15 Pro Max (model, board, product-id, panel, scale, corner radius, Dynamic Island or
Home button); `fwprep registry` writes the chosen one into the registry and the identity (and takes away
the iPad's own properties), the iPhone 14 Pro Max by default, and
`fwprep gestalt -root R -model iPhone15,3` chooses another (`-list` lists them), kept in
`System/Library/Caches/idroid/gestalt`. In the app this is Settings' MobileGestalt row,
shown for GiOS alone, which restarts iOS to take it. An iPad's firmware names some resources
only for its idiom (`Collections~ipad.plist`, no `Collections.plist`): an iPhone looking for
the plain name found nothing, and PosterBoard stopped on it, so `fwprep install` links each
`~ipad` file that has no plain twin to its plain name and its `~iphone` one (WallpaperKit reads
`DefaultWallpapers~iphone.plist` by that name alone) (`linkPadResources`; a root made before
gets what it lacks when its registry is made again). That default is not linked but written:
the iPad's names iPadOS 17's wallpaper, made for 820 by 1180 points alone, which WallpaperKit
will not show on an iPhone's panel, so GiOS's is the first of the Bokeh collection, drawn for
any panel (`giosDefaultWallpaper`). The iPad's tree
has a second display pipe too, for a USB-C display: IOMobileFramebuffer waits for a
framebuffer of every pipe it counts, and the registry publishes the external ones of no device
(an iPhone 15's has one as well), since ikernel drives one panel.

Some of an iPhone's files an iPad's firmware has not at all: UIKit builds its keyboard from
`TextInputUI.framework/KBLayouts_iPhone.dat`, where the iPad has `KBLayouts_iPad.dat` alone,
and no keyboard opened. fwprep reads such files (`giosPhoneFiles`) out of the System volume of
the iPhone 14 Pro Max's IPSW of the same build on Apple's server, by ranges (some 9 MB of the
volume's compressed blocks), at install and, for a root without them, from `fwprep job` before
a boot: as a process of its own (`fwprep phoneres`), which the job waits for 20 s and leaves to
finish for the next boot (its log is `fwprep-phoneres.log`), since on a phone's network the
download outlasted the 30 s the app gives the job, which ended it (`phoneres.go`).

GiOS's root, firmware and logs are under `files/gios/`. It draws with the GPU's host as the
phone does: its Metal bundle is the phone's linked once more with the two constants iOS 17's
Metal lacks and marked as iOS 17's (`assets/gpu-ios17`), and its cache keeps the words of
QuartzCore's two patches for ikernel to put back (a root prepared before gets them at its next
`fwprep job`, from the words the patches expect). Two things of iOS 17's window server differ:
it asks the device whether it has raster order groups, which the iOS 17 bundle says it has not,
and it makes an in-place copy with one as it starts (`inplace_copy_lph`), which metal2vulkan
refuses without a fragment shader interlock; a third patch of its cache, which a GPU keeps
(`keptWithGPU`), makes a pipeline that fails twice nil instead of aborting backboardd. A fourth and
a fifth, kept too, have the backlight take the device for one without an always-on display and
without display states, as an iPad (an iPhone 14 Pro's product-id says it has both, and the
display modes it then asks CoreBrightness for are not here: the backlight stayed off, and every
touch was ignored). iOS 17's HID event queue differs
as well: one header for all the events of an entry, and digitizer values as 16.16 fixed point
in 104 bytes, which ikernel writes for a root of iOS 17 or older (`ios17_hid`). The lock
screen's Add New Wallpaper takes its layout from Proactive's duetexpertd
(com.apple.proactive.FaceSuggestions.xpc), which fwprep prunes elsewhere: on GiOS it stays, on
demand (`buildEnabledLabels`), and a sixth patch, kept too, lets it go on where it cannot ensure
its MobileAsset data vault (mobileassetd is not run), which ended it at every start. And its
compositor names no shared events in its swaps (it waits for each frame's GPU work itself), so
with a GPU ikernel's thread of swaps shows those too, by the GPU's host, and SwapEnd returns
once the swap before its own is shown: with no event to say a surface is off the glass, the
compositor draws its next frame but one into the surface it just gave, which the host must have
copied by then (returning at once, the screen flickered). Read back by the CPU and sent through
the panel link, its frames came under 30 a second, and shown from SwapEnd's own call, which
waits for the host's copy, at most 60.

## Hardware rendering

On devices with a supported Vulkan driver, Metal commands go through
[reims-vgpu](https://github.com/steelbrain/reims-vgpu) and `metal2vulkan` to Vulkan,
presenting each swap's surface via `AHardwareBuffer` straight to the app's layer with no
copy, at the screen's refresh rate. When the APK is built after `scripts/gpu-sources.sh` and
`scripts/build-gpu.sh`, the app carries `libgpuhost.so`, `libreims_vgpu.so`,
`libreims_vgpu_compile.so`, and `reims-graphics.bundle` and starts `gpu-host` automatically
(`Gpu.java`); otherwise it falls back to CPU rendering.

See [gpu/README.md](../gpu/README.md) for the GPU architecture, build/test instructions, and
benchmarking, and [docs/gpu/README.md](gpu/README.md) for driver workaround deep dives.

## The Android app (`app/`)

`app/` (package `io.github.castorifet.sukidroid`, plain Java + JNI, built without Gradle via
`scripts/build-apk.sh`):

- **Display & input (`PanelView.java`, `DisplayLink.java`, `PanelLink.java`).** Shows the
  panel full-screen under Android's hidden system bars and around camera cutouts (sized as
  large as fits when aspect ratios differ). There are no on-screen hardware buttons:
  Android's volume keys map to iOS's volume keys, Android's ringer mode is the position of
  iOS's ring/silent switch (silent or vibrate is silent), and with no lock screen the side
  button does not lock (tapping wakes the panel if iOS turns it off). Edge swipes forward
  directly to iOS (Home, Control Center); Android briefly overlays system bars when a swipe
  starts at an edge.
  Android's back is iOS's where iOS has a use for it: a back gesture from the left edge is
  iOS's own back swipe (followed as the finger moves from Android 14, which tells the app of
  the gesture; before that only the middle of the edge, kept from Android, is iOS's), and one
  from the right edge, or the back button, is iOS's Home: Android gives a back to the app on
  every phone, which it does not do with a swipe up from the bottom. Before Android 14 the
  edge is the one the panel saw the touch come down at before Android took it. The whole
  right edge is Android's for this, so an iOS app's own swipe from that edge (Safari's
  forward) does not reach it.
- **Motion sensors (`MotionSensors.java`).** Android's accelerometer, gyroscope and
  magnetometer, each turned on while iOS wants it (CMMotionManager's updates, through the
  sensors' HID services in `backboardd`) at the rate it asks for; samples go over the panel
  link in iOS's units and with their times. What the iPhone's motion coprocessor would work
  out comes from Android's sensor fusion: device motion (attitude from the game rotation
  vector, rotation rate, user acceleration), which `locationd` reads through IOHIDLib's
  FastPath from a latest sample shared between processes, and which way up the phone is
  held (from gravity, sent when it changes), from which `locationd` tells `backboardd` how
  to turn the screen. `locationd` is enabled again for this (on a phone only: a watch's
  registry has no motion services).
- **Audio (`AudioLink.java`).** Plays speaker audio from the audio link through an Android
  `AudioTrack` while the app is on screen. iOS controls its own volume with the volume keys,
  and Android's media volume scales on top.
- **Haptics (`HapticLink.java`).** iOS synthesizes its haptics as a waveform and plays it on an
  audio device with the UID `Actuator`, which the speaker's driver has too (`guest/audio`). The
  driver opens `/dev/idroid-haptic` while iOS runs that device, and `ikernel` connects it to
  the app's `haptic.sock`. `HapticDetector` finds the taps and the vibrations in the
  waveform, and `Haptics` plays them on the device's motor. Taps can use OPPO's linear motor
  effects or RichTap on devices without Android click and tick primitives. Sustained vibrations
  use Android's vibrator. iOS's haptic server starts once
  `AHSFirmwareReadyNotifier` is in the IOKit registry (`add_haptics` in `kernel/iokit.cpp`).
- **Battery (`BatteryLink.java`).** Sends Android's battery readings over an app-private Unix
  socket. The kernel checks the peer UID and waits up to two seconds for a valid initial report
  when the app configures the socket. IOKit reads one report per request and notifies clients
  with active registrations when the gauge changes.
- **Boot screen & icon (`BootAnimation.java`, `tools/gen_art.py`, `tools/gen_logo.py`).**
  While iOS has no frame yet, displays SukiDroid's picture in a circle: it pops up, a pink
  ring draws itself around it, it tilts its head and sends up hearts, then it holds still
  until iOS draws. `tools/gen_art.py` makes the launcher icon, the boot screen's square and
  `assets/sukidroid-logo.png` out of `assets/sukidroid-art-source.jpg`; `tools/gen_logo.py`
  draws the themed (one-colour) icon, a cat's head, and the settings shortcut's.
- **iOS settings (`SettingsActivity.java`).** *Display* (`DisplaySettings.java`): the
  resolution iOS draws at goes to ikernel as `--panel WxH@PPI` (the identity's panel, so
  MobileGestalt and `IOMobileFramebuffer` see it, and the cached MobileGestalt answers are
  dropped when it changes), the UI scale as `--display-scale` (the registry's
  `display-scale`), and the refresh rate as `--refresh`; the GPU host's `--mode` follows.
  How the panel shows on this screen is Android's alone and applies at once: full screen
  (immersive) or windowed (`MainActivity` shows Android's bars and fits the panel's view
  between them), and its size there (`PanelView.setSize`: as large as fits, one screen pixel
  for each of iOS's, or a percentage of the room); a finger that comes down well outside a
  panel that leaves room around it is not iOS's.
  *Solarium* (`FeatureFlags.java`) and *Jailbreak* (`Jailbreak.java`, which downloads the
  bootstrap and runs `fwprep jailbreak` with iOS shut down) are described under fwprep above.
  *Look* (`Palette.java`) themes the app's own screens: pink by default, pink in the dark, or
  the classic dark.
- **IPA installer (`InstallActivity.java`, `Installer.java`, `InstallJobs.java`,
  `InstallHistory.java`, `IpaSpace.java`, `guest/installer/`), from upstream iDroid.**
  Sharing or opening an `.ipa` with SukiDroid ("Install in iOS"), or *Install IPA* in the
  settings, unpacks the `.app` into an inbox in the iPhone's root (checking the storage it
  needs before and while it does), as a job whose record the app keeps; the guest daemon
  `dev.idroid.installd` (`guest/installer/idroid-installd.m`) creates its containers, moves it
  in, and rebuilds LaunchServices' database so it appears on the last Home Screen page. It
  gives unsigned arm64 Mach-Os an ad-hoc signature (`adhoc_sign.h`; an app's and its
  extensions' main executables with the team `IDROIDAPPS` and its keychain access group,
  which securityd asks for), and an update is a transaction (`install_transaction.h`): the
  previous app comes back where the new one cannot be registered, also after an
  interruption. Its receipts show in *IPA installation history* (progress, result, reason).
  `csops` answers for the file a process was started from, which an update replaces at its
  path (`proc::ExecImage`). `scripts/install-ipa.sh` puts an IPA there from a computer over
  adb. Only unencrypted apps run (App Store downloads are encrypted).

## Guest networking

Guest networking (`kernel/bsd_net.cpp`, `guest/dns/idroid-dns.c`) uses Android sockets and
the app's network access:

- Outbound access is enabled by default for every guest app and background service,
  including daemons started before an app is opened.
- The optional `idroid-dns` daemon answers address lookups through Android's resolver (IPv4
  only): `Network.framework`'s, on DNS-SD's Mach service, and `getaddrinfo(3)`'s (apt, curl,
  ssh), on mDNSResponder's socket `/var/run/mDNSResponder`, which it takes over at the boot
  (`guest/dns/dnssd-socket.c`). `Network.framework` sees a single interface; network changes
  are not signalled yet.
- Listening sockets accept connections from the device itself only (loopback), so firmware
  services that bind every interface (`lockdownd`, remote pairing) are not exposed on the
  Android device's network.
- HTTP/3 (QUIC) works as on a device: NECP's interface details (`necp_interface_details`,
  its name `IFXNAMSIZ` long) and `getifaddrs`' interface list (`net.route.0.AF.iflist2`:
  `lo0`, and `en0` at index 4 with the address the host's default route leaves from) agree on
  `en0`, so a QUIC flow finds its path. `configd` gets no list, as it crashes at its start
  with `en0` in one.

## Terminals and signals

Terminal apps (MTerminal, NewTerm, Filza's terminal) open a pseudo-terminal and start a
shell on it, often through `login(1)`:

- **Pseudo-terminals (`kernel/tty.cpp`).** A guest opens the host's `/dev/ptmx` and the
  slave it names; Darwin's pseudo-terminal and `termios` ioctls (`TIOCPTYGNAME`,
  `TIOCGETA`, ...) are translated, `struct termios` included. A process's controlling
  terminal is kept (`TIOCSCTTY`, inherited, dropped by `setsid`), and `/dev/tty` is it.
- **Process groups and sessions (`kernel/proc.cpp`)** are the guest's (`setpgid`, `setsid`,
  `POSIX_SPAWN_SETPGROUP`), with each terminal's foreground group (`tcsetpgrp`), as a
  job-control shell sets and checks them. Host processes stay in the session's group.
- **Signals (`kernel/guest_signals.cpp`).** Handlers are entered as XNU's `sendsig` enters
  them (a Darwin signal frame, `_sigtramp`, `sigreturn`), where the guest next makes a call;
  `sigsuspend` waits for one. A child's exit posts `SIGCHLD` to its parent. For the signals a
  terminal sends and processes send each other (`SIGINT`, `SIGTSTP`, `SIGWINCH`, `SIGHUP`,
  `SIGTERM`, ...), the host's action follows the guest's: a host handler posts the ones it
  catches, and a terminal's go to its foreground group only. `kill` reaches a process group.
- **Locales.** iOS has one `LC_CTYPE`, `/usr/share/locale/UTF-8`'s; the jailbreak links the
  usual `language_REGION.UTF-8` names to it, which terminal apps give `LANG` (readline, in
  bash, dies where `setlocale` fails).

## Host links (panel & audio)

- **Panel link (`kernel/hostlink.h`).** A TCP socket on `127.0.0.1:27042` served by the
  guest process owning the framebuffer (`backboardd`). Frames (when the picture changes, at
  most 30 FPS on the CPU path), panel power state and the motion sensors' rates go out;
  touches, button events and sensor samples come in. Serves multiple clients simultaneously
  (both the Android app and `tools/panel.py`).
- **Audio link.** A second TCP socket on `127.0.0.1:27043`. The driver in iOS's audio server
  (`guest/audio/idroid_audio.c`: an `AudioServerPlugIn` exposing an output device named
  `Speaker`, matching the firmware's built-in speaker routing) writes each mixed cycle to
  `/dev/idroid-audio` (a synthetic device exposed by `ikernel`), which streams 16-bit stereo
  48 kHz PCM to connected clients only while audio is playing. Everything above the driver
  (sessions, routing, volume, mixing) is unmodified iOS.

## Repository layout

| Path | What |
| --- | --- |
| `kernel/` | `ikernel` (C++20, static, Android arm64) |
| `kernel/entry.S`, `signals.cpp` | entering guest code; the signal path (`x18` and `TPIDR_EL0` switching) |
| `kernel/loader.cpp`, `commpage.cpp` | shared cache, `dyld`, executable, initial stack, commpages |
| `kernel/trap.cpp`, `bsd*.cpp`, `mach.cpp` | trap dispatch; BSD calls, `sysctl`, `proc_info`; Mach traps |
| `kernel/ipc.cpp`, `mig.cpp` | ports, rights, messages, port sets, timers; MIG routines of kernel objects |
| `kernel/threads.cpp`, `kevent.cpp` | pthreads, the workqueue, semaphores; `kqueue`, `kevent`, workloops |
| `kernel/proc.cpp`, `shm.cpp`, `vm.cpp`, `memobj.cpp` | processes; the shared arena and its locks; the guest address space; memory entries |
| `kernel/guest_signals.cpp`, `tty.cpp` | guest signals (handlers, masks, `sigsuspend`, `sigreturn`); terminals and pseudo-terminals |
| `kernel/iokit.cpp`, `iosurface.cpp`, `hostlink.cpp` | IOKit registry and user clients (framebuffer, HID, keybag); IOSurface; the panel link and the audio link |
| `kernel/isa_compat.cpp`, `codesign.cpp`, `gpu.cpp` | software fallbacks for missing Armv8.3 instructions; code-signing stubs; GPU IOKit transport |
| `kernel/gen/` | trap and MIG routine names, generated from XNU's tables (`tools/gen_*_names.py`) |
| `fw/` | `isa_census.py` (which instructions the firmware's cache uses) |
| `tools/fwprep/` | firmware preparation (Go), on device and host alike: AEA/UDIF/APFS extraction (`udif.go`), shared cache (`cache.go`), GiOS's iPhone profiles (`gestalt.go`), IOKit registry (`registry.go`), Data volume (`data.go`), launchd job cache (`launchd.go`); built by `scripts/build-fwprep.sh` |
| `tools/` | `panel.py` (panel and audio link client), `display-relay.c`, `gen_logo.py`, `gen_mig_names.py`, `gen_trap_names.py` |
| `guest/audio/` | speaker and actuator driver loaded by iOS's audio server (built with the iOS SDK, `arm64e`) |
| `guest/dns/` | IPv4 DNS bridge daemon (`idroid-dns`) for `Network.framework` and `getaddrinfo(3)` (`scripts/build-dns.sh`) |
| `guest/installer/` | IPA installer daemon inside iOS (`scripts/build-installer.sh`) |
| `gpu/` | hardware rendering: `gpu-host`, patches to `reims-vgpu` and `metal2vulkan`, Metal bundle compat stubs, device records, tests & perf scripts ([gpu/README.md](../gpu/README.md)) |
| `app/` | the Android app (`io.github.castorifet.sukidroid`, plain Java + JNI) |
| `scripts/` | build, run, boot, demo, test, and symbolication scripts; `device.sh` defines `IDROID_TARGET` (`shell`, `app` or `local`) |
| `tests/guest/` | self-checking test programs that run as iOS processes (built with the iOS SDK, `arm64e`) |
| `tests/host/` | tests of `ikernel`'s own parts, run on the device |
| `docs/` | developer documentation and GPU engineering notes |
| `site/` | the website, [idroid.run](https://idroid.run/), published to GitHub Pages by `.github/workflows/site.yml` on pushes to `main` |
| `spikes/p0probe.c` | checks what a host allows (seccomp traps, PAuth keys, etc.) |
| `work/` *(ignored)* | firmware, root file system, prepared cache; under `work/src`, Apple's open sources for reference (`kernel/gen/` was made from [xnu](https://github.com/apple-oss-distributions/xnu) at `xnu-12377.1.9`) and `reims-vgpu`/`metal2vulkan` working copies |
| `build/` *(ignored)* | all build outputs |
