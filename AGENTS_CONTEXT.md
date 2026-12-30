# PocketNT — Complete AI Agent Context Pack

> **Repository**: `https://github.com/everettjf/PocketNT`  
> **Snapshot Commit**: `11eb737` (2026-12-29) — **883 files** (~8.56 MB)  
> **Purpose**: Drop-in knowledge base (`AGENTS.md` / `CLAUDE.md` / system context) so an AI coding agent can navigate, debug, or modify PocketNT immediately without re-scanning the repository.

---

## 1. Architecture at a Glance

PocketNT runs real **Windows 11 ARM64** user-mode binaries (`ntdll.dll`, `kernelbase.dll`, `user32.dll`, `gdi32.dll`, `d3d11.dll`, `opengl32.dll`, plus x64/x86 via Microsoft **Prism** / **WOW64**) directly on Android ARM64 without VM/hypervisor or root:

- **Kernel (`pocketnt`)**: C++20 static ELF binary (`-static -ffixed-x18 -fno-sanitize=shadow-call-stack -fno-rtti -Wl,--image-base=0x1F00000000`). Reserves `x18` for Windows ARM64 TEB pointer; high image base avoids fixed Windows PE bases (`0x400000`).
- **Syscall Trapping**: Seccomp-BPF (`kernel/src/trap.cpp`) intercepts `svc` from Windows code via `SIGSYS` (`on_sigsys`) and dispatches **827 syscalls** (`294` in `kernel/src/nt/`, `533` in `kernel/src/win32k/`). On kernels where seccomp misses syscalls (`g_untrapped`), `image.cpp` patches `svc` (`0xD4000001`) → `hvc` (`0xD4000002`) caught via `SIGILL`.
- **Session Shared Memory**: Single **768 MiB** session (`kernel/src/win32k/session.hpp`, `kSessionSize`) mapped across all Windows processes (max `kMaxProcesses = 64`) via fixed FDs: `180` (`kSessionFd`), `181` (`kLivenessFd`), `182` (`kFrameFd`), `183` (`kSoundFd`), `184` (`kZygoteFd`), `185` (`kTimeFd`), organized into **32 `SLOT_*` regions**.
- **Out-of-Process Android Native Daemons**: Because Windows processes cannot load Android Bionic libc, hardware APIs run in companion native processes spawned by the zygote (`kernel/src/spawn.cpp`):
  - `pntgpu` (`driver/gpu/`) — Vulkan backend for Direct3D 10/11/12 (`pntd3d.dll`).
  - `pntvk` (`driver/vulkan/`) — Vulkan daemon for Windows Vulkan ICD (`pntvk.dll`).
  - `pntgl` (`driver/gl/`) — Android EGL/GLES 3.x daemon (for upcoming OpenGL 3.2+ support).
  - `pntsound` (`driver/sound/`) — AAudio mixer daemon for WASAPI/WinMM (`pntaudio.dll`).
- **Android Frontend (`app/`)**: Pure zero-dependency Android Java app (no AndroidX, no Gradle, no JNI C++), built with `aapt2`/`javac`/`d8` (`scripts/apk.sh`). Launches `libpocketnt.so` from `nativeLibraryDir` and communicates via Unix sockets + shared memory.

---

## 2. Repository Inventory (883 Files)

| Directory | Files | Role |
| :--- | :---: | :--- |
| `(root)` + `.github/` + `scripts/` + `setup/` | 50 | Top-level CMake, CI workflows, APK/test/build scripts (`scripts/apk.sh`, `test.sh`, `test_apps.sh`), and `pntsetup` Windows ISO/ESD/WIM extractor (`setup/`). |
| `docs/` | 12 | Design & user docs (`architecture.md`, `development.md`, `hardware.md`, `install.md`, `programs.md`, `roadmap.md`, `usb-optical.md`, `use.md`, `user-boot.md`, `vulkan.md`, `windows-image.md`). |
| `kernel/` (core) | 52 | `CMakeLists.txt`, `enter.S`, `main.cpp`, boot, trap, syscall dispatch, VM, PE loader, ARMv8.0/unaligned compat, zygote, `ke`, object manager, FS, registry, SxS, console, hardware/SMBIOS/NLS/timezone. |
| `kernel/src/nt/` | 57 | 294 `NTSYS` handlers + ~18 synthetic `\Device\*` drivers (AFD, NSI, DNS, ICMP, ALPC, Pipe, ConDrv, KsecDD, Volume/USN, MountMgr, ISO9660/UDF/USB-BOT, Gamepad, Sound, MMCSS, PCW, PntAndroid). |
| `kernel/src/win32k/` | 61 | 533 `NTSYS` handlers, 768 MiB session host compositor (`host.cpp`), multi-view (`view.cpp`), DWM, window manager, GDI + NEON blending, clean-room TrueType rasterizer, DirectComposition, WDDM2 (`dxgk*`), GPU/Vulkan transport. |
| `driver/` (graphics) | 45 | `umd/` (`pntd3d.dll`), `gpu/` (`pntgpu` + DXBC→SPIR-V + BPTC), `vulkan/` (`pntvk.dll` + `pntvk`), `glicd/` (`pntgl.dll` GL-on-D3D11 + GLSL→HLSL), `gl/` (`pntgl` GLES3), `ui/` (`pntui.dll` InteractionTracker). |
| `driver/` (system) | 13 | `audio/` (`pntaudio.dll` WASAPI + WinMM), `sound/` (`pntsound` AAudio), `sxs/` (`pntsxs.dll`), `common/` (`protocol.hpp`, `vk_protocol.hpp`, `sound.hpp`). |
| `shell/` | 49 | `pntshell.exe` desktop/taskbar/Start/tray/switcher, smart file opener + 7-Zip unpacker, WIC image viewer, WiX MSI 32→64 transform, logon, .NET NGEN, 19 localizations (`texts/*.inc`). |
| `app/` | 112 | `AndroidManifest.xml`, 43 Java classes, `res/raw/get.cmd`, 36 vector drawables, 24 `values-*/strings.xml` localizations, `DocumentsProvider` & `ContentProvider`. |
| `tests/` | 383 | `tests/guest/` (381 files: 126 `.cmd`/`.expected` Windows test suites), `tests/android/gamepad.c` (`/dev/uhid` BT gamepad simulator), `tests/apps/office.py` (LibreOffice UNO test). |
| `site/` | 49 | Docusaurus site, `diagrams.py` SVG generator (wide + `-tall`), `plugins/software.ts`, `plugins/repo-links.ts`, 3 blog posts, 10 diagrams, 14 demo screenshots. |

---

## 3. Core Kernel Landmarks (`kernel/src/`)

- **Entry & Boot (`main.cpp`, `enter.S`, `boot.{hpp,cpp}`)**:
  - `pn_enter(regs[33])` loads `sp`, `x0..x15`, `x18..x30` and branches via `br x17`.
  - `boot()` maps `KUSER_SHARED_DATA`, sets `proc.pid = getpid() * 8`, detects **ARM64EC/x64 (`g_ec`)** (allocates 16 MiB `EcCodeBitMap` at `PEB + 0x368` and `ChpeV2ProcessInfo`) or **WOW64 (`g_wow`)** (`SysWOW64\ntdll.dll`), maps `System32\ntdll.dll`, resolves `LdrInitializeThunk` / `RtlUserThreadStart` / `KiUser*Dispatcher`, and calls `bind_syscalls()`.
  - **`fewer_processes()` (`boot.cpp:586`)**: For `msedge.exe` and `chrome.exe`, injects `--renderer-process-limit=3 --enable-features=NetworkServiceInProcess2 --disable-features=RendererAppContainer,SpareRendererForSitePerProcess,AudioServiceOutOfProcess,StorageServiceOutOfProcess,msEntityExtraction` to stay under Android's 32 phantom-process cap.
- **Syscall & Trap (`syscall.{hpp,cpp}`, `trap.cpp`, `thread.hpp`, `debug.{hpp,cpp}`)**:
  - `bind_syscalls()` scans `Nt*` exports in `ntdll.dll` and `win32u.dll` to extract 16-bit SSNs `(insn >> 5) & 0xFFFF` and bind `NTSYS(Name)` handlers. `ssn & 0x1000` routes to `win32k` under `user_lock_for(ssn)` (except `NtGdiDdDDI*`).
  - `trap.cpp` (1365L): `install_seccomp()`, `on_sigsys()`, `on_fault()` (`emulate_sysreg`, `run_unaligned`, `run_split_lock`, `grow_stack`, `pass_over`, `raise_code_written` for Prism SMC, `raise_exception`), nested `user_callback()` (`callout_stacks`), `guest_call()`, `deliver_apc()`, thread suspend/resume, and Prism `doorbell`.
  - `debug.cpp`: `POCKETNT_HRTRACE` (patches `tbz/tbnz wN, #31` with `brk #0x7E57` on private page copies) and `POCKETNT_BREAK` / `POCKETNT_BREAKMEM` out-of-line single-stepping.
- **Memory, Images & Legacy CPU/Linux (`vm.{hpp,cpp}`, `image.{hpp,cpp}`, `oldcpu.{hpp,cpp}`, `unaligned.{hpp,cpp}`, `oldlinux.{hpp,cpp}`)**:
  - `vm.cpp`: Windows VA map (`kHighestUserAddress = 0x7FFFFFFEFFFF`), placeholders (`MEM_RESERVE_PLACEHOLDER`), `PAGE_GUARD`, Prism clean-page tracking, `behind` trampoline regions.
  - `image.cpp`: PE32/PE32+, `.NET` `il_only`/`prefers_x86`, **ARM64X** dual-view (`read_arm64x`), `rootfs.images` shared relocated cache (1 GiB cap), `svc`→`hvc` patching (`replace_calls`).
  - `oldcpu.cpp` (`POCKETNT_OLD_CPU=1`): ARMv8.0 LL/SC static trampoline patching + `SplitLock` fallback.
  - `unaligned.cpp`: Pre-ARMv8.4 Prism `LDAR`/`STLR` dynamic detour patching + `LDXR`/`STXR` emulation.
  - `oldlinux.cpp`: Android 10–12 / Linux < 4.17 fallbacks (`MAP_FIXED_NOREPLACE`, `close_from`, `copy_range` gated on API ≥ 34).
- **IPC, Objects & Zygote (`spawn.{hpp,cpp}`, `ke.{hpp,cpp}`, `object.{hpp,cpp}`)**:
  - `spawn.cpp`: Session zygote forks `Child`, `Gpu`, `GpuInfo`, `Vulkan` passing `BootSpec` + FDs via `SCM_RIGHTS` (`kChildCtlFd = 3`, `kChildFirstInheritedFd = 4`).
  - `ke.cpp`: Shared `SLOT_KE` cells (Event/Semaphore/Mutant/Section/Process/Port/Job), cross-process `RpcOp` (`Allocate`, `Free`, `Protect`, `Query`, `CloseHandle`, `TakeHandle`, `GiveHandle`, `ConsoleReference`, `ConsoleControl`), ALPC direct futexes, and synthetic `stand_ins[]` (`System`=4, `smss`=0x20, `csrss`=0x28/0x38, `wininit`=0x30, `winlogon`=0x40).
  - `object.cpp`: 21 `ObjType`s, `handle = (idx + 1) * 4`, case-insensitive `Namespace`, targeted `Waiter` list (avoids thundering herd).
- **FS, Registry, SxS & Hardware (`fs.{hpp,cpp}`, `file.hpp`, `registry.{hpp,cpp}`, `roots.{hpp,cpp}`, `sxs.cpp`, `console.{hpp,cpp}`, `hardware.{hpp,cpp}`, `hostgpu.{hpp,cpp}`, `hostinfo.{hpp,cpp}`, `smbios.{hpp,cpp}`, `nls.{hpp,cpp}`, `timezone.{hpp,cpp}`)**:
  - `fs.cpp`: `inotify`-backed case-insensitive directory cache; host symlink encoding (`//x` junction, `///x` abs symlink, `./x` rel).
  - `registry.cpp` (2087L): Direct in-place `regf` hive reader, lazy `u32` kid offsets, append-only cross-process journal (`SLOT_REGISTRY`, `compact_journal`), **`clamped_service_start()`** (keeps only `RPCSS`, `RPCEPTMAPPER`, `DCOMLAUNCH`, `POWER`, `DNSCACHE`, `NSI`, `LSM`, `KEYISO` auto-start; disables `DEVICEINSTALL`, `NETSETUPSVC`, `WSEARCH`, `DOSVC`, `WAASMEDICSVC`; downgrades other built-ins to `DEMAND_START`).
  - `roots.cpp`: Imports `/apex/com.android.conscrypt/cacerts` into Windows `AuthRoot`.
  - `sxs.cpp`: Synthesizes `ACTIVATION_CONTEXT_DATA` (comctl32 v6, WinSxS, reg-free COM).

---

## 4. NT Syscalls & Synthetic Devices (`kernel/src/nt/`)

| Device / Subsystem | File(s) | Key Mechanics |
| :--- | :--- | :--- |
| Core NT Syscalls | `process.cpp` (26), `spawn.cpp` (1), `job.cpp` (5), `vm.cpp` (15), `sync.cpp` (36), `iocp.cpp` (35), `file.cpp` (35), `registry.cpp` (27), `system.cpp` (50), `token.cpp` (27), `security.cpp` (2), `lock.cpp` (2), `notify.cpp` (2), `power.cpp` (2), `wnf.cpp` (10) | Full Win32/NT surface including Thread Pool Worker Factories, `F_OFD_SETLK` byte-range locks, `inotify` directory watch, KTM transactions, WNF pub-sub, and wake-lock forwarding. |
| `\Device\Afd`, `\Device\Nsi`, DNS, ICMP | `afd.cpp` (1481L), `nsi.cpp` (610L), `dns.cpp`, `icmp.cpp` | Single poll network thread driving async Winsock completions (IO_STATUS_BLOCK + Event + APC + IOCP); `dns.cpp` forwards raw DNS packets to Android `netd` via `"resnsend <net> <flags> <base64>"`; unprivileged `SOCK_DGRAM` `IPPROTO_ICMP` ping. |
| ALPC, Named Pipes, CSRSS | `alpc.cpp` (1701L, 23 `NTSYS`), `pipe.cpp` (879L), `csr.cpp` (2 `NTSYS`) | Local RPC backbone (`alpc.cpp`); named/anon pipes mapped to abstract Unix sockets (`pipe.cpp`); minimal `csrss` `ApiPort` stand-in (`csr.cpp`). |
| `\Device\ConDrv` | `condrv.cpp` (711L) | Bridges desktop GUI apps to real Windows `conhost.exe` (terminal launches use `kernel/src/console.cpp`). |
| `\Device\KsecDD` & Accounts | `ksec.cpp`, `accounts.cpp` | `bcrypt.dll` RNG/crypto IOCTLs; `accounts.cpp` patches fixed machine SID `S-1-5-21-1385281523-3014575127-2380912836` into `SECURITY\SAM`. |
| Volume, MountMgr & Optical | `volume.cpp`, `mount.cpp`, `disc.cpp`, `optical_volume.cpp`, `iso9660.cpp`, `udf.cpp`, `usb_optical.cpp` | NTFS USN Journal / MFT enumeration FSCTLs (`volume.cpp`); clean-room UDF 1.02+ / ISO9660 readers; user-space USB Mass Storage BOT + SCSI/MMC over Android OTG FD. |
| `\Device\PntAndroid` | `android.cpp` | IOCTL `0x222000`, tab-delimited `verb\tpayload`: `menu`, `taskbar`, `open`, `share`, `mount`, `eject` → forwarded to Android app via `win32k::tell_display()`. |
| Gamepad, Sound, MMCSS, PCW | `pad.cpp`, `sound.cpp`, `mmcss.cpp`, `pcw.cpp` | Dual Xbox 360 XInput + HID device (`pad.cpp`); `\Device\PntSound` shared ring (`sound.cpp`); `\Device\MMCSS` boosts thread priority via `setpriority(PRIO_PROCESS, tid, -16)`; `\Device\PcwDrv` performance counters. |

---

## 5. Win32k & Graphics / Audio / System Drivers

- **`kernel/src/win32k/` (61 files, 533 `NTSYS`)**:
  - `session.{hpp,cpp}` (768 MiB shared memory, 32 `SLOT_*`), `shared.cpp` (`SHAREDINFO`), `host.cpp` (1312L pure-Linux compositor), `view.cpp` (single-window multi-view + DPI), `dwm.cpp` (`DwmApiPort`).
  - Windowing & UI: `window.cpp` (1458L), `message.cpp` (1479L), `defwnd.cpp`, `class.cpp`, `menu.cpp`, `popup.cpp`, `scroll.cpp`, `sizing.cpp`, `theme.cpp` (`uxtheme` API hook), `hook.cpp`, `events.cpp`, `misc.cpp` (110 `NTSYS`).
  - Input & Caret: `input.cpp`, `keyboard.cpp`, `rawinput.cpp`, `clipboard.cpp`, `cursor.cpp`, `caret.cpp`, and **`drawncaret.cpp`** (scans composed pixels for 2.5s after click when cursor is `IBEAM` `32513` to detect custom browser/editor carets and trigger Android IME).
  - GDI & Fonts: `gdi.cpp`, `dc.cpp`, `draw.cpp`, **`blend.hpp`** (ARM64 NEON `B8G8R8A8` premultiplied alpha), `dib.cpp`, `paint.cpp`, `clip.cpp`, `region.cpp`, `font.cpp` (clean-room TrueType `glyf`/`cmap` scanline rasterizer), `fontsvc.cpp`, `bidi.cpp`.
  - GPU/DComp: `dcomp.cpp` (1098L DirectComposition visual tree), `dxgk.cpp` / `dxgk_work.cpp` / `dxgk_share.cpp` (WDDM 2 D3DKMT + D3D12 monitored fences + Keyed Mutexes), `gpu.cpp` & `vulkan.cpp` (ring + `SOCK_SEQPACKET` transports).
- **Graphics Drivers (`driver/`)**:
  - **`driver/umd/` (`pntd3d.dll`)**: Exports `OpenAdapter10_2`; serializes D3D10/11/12 DDI to `16 MiB` shared ring (`driver/common/protocol.hpp`, `kGpuAdapter = 0x40000080`, `kArenaTail = 65536`).
  - **`driver/gpu/` (`pntgpu`)**: `server.cpp` (3593L) Vulkan executor + `AHardwareBuffer` + Adreno workarounds (`server.cpp:502,536,621,1713`); `dxbc.cpp` (2092L) SM4/5 DXBC→SPIR-V compiler (splits >65536-texel typed buffers up to `kMostParts=32`); `spirv.hpp`; `bptc.cpp` CPU BC1–BC7 decoder.
  - **`driver/vulkan/` (`pntvk.dll` + `pntvk`)**: Clean-room Windows Vulkan ICD (`vk_icd*`) over `D3DKMTEscape("PNVK")` (`0x4B564E50`, `vk_protocol.hpp` 16 MiB ring + `dma_buf` FD passing) → Android `pntvk` daemon (`handle_table.hpp`, `ring.hpp`, `--triangle`).
  - **`driver/glicd/` (`pntgl.dll`)**: OpenGL ICD layered over D3D11 (`gl.hpp`), includes fixed-function GL 1.x/2.x (`old.cpp`, 1360L) and GLSL→HLSL transpiler (`glsl.cpp`, 1600L).
  - **`driver/gl/` (`pntgl`)**: Android EGL/GLES 3.x daemon (`--probe`, `--triangle`, `--gl32`) + Desktop GLSL→GLSL ES 3.00 transpiler (`glsl_es.cpp`).
  - **`driver/ui/` (`pntui.dll`)**: `Windows.UI.Composition` `InteractionTracker` wrapper for Office/modern app scrolling & zoom.
- **System Drivers (`driver/`)**:
  - **`driver/audio/` (`pntaudio.dll`) + `driver/sound/` (`pntsound`)**: WASAPI (`IAudioClient3`, `IAudioEndpointVolumeEx`, etc.) + WinMM (`wodMessage`/`widMessage`) + 4-point cubic resampler → `driver/common/sound.hpp` (48 kHz stereo float32, 10 ms period, 48 streams, 131072-frame rings) → Android AAudio mixer (`POCKETNT_SOUND=file.wav` capture supported).
  - **`driver/sxs/` (`pntsxs.dll`)**: Implements `IAssemblyCache` without `TrustedInstaller`, forwards 20 other exports to renamed original `pntsxs1.dll`, reports version `10.0.26100.1`.

---

## 6. Shell (`shell/`) & Android App (`app/`)

- **`shell/` (`pntshell.exe`, 49 files)**:
  - Hosts `shell32.dll` desktop via `DeskTray` COM (`main.cpp`), custom `taskbar.cpp`, `start.cpp`, `programs.cpp` (with `start_limited()` non-admin launch), `switcher.cpp`, `tray.cpp`, `wallpaper.cpp`, RTL-aware `canvas.cpp`/`ui.cpp`, 19 `texts/*.inc` languages.
  - `files.cpp` (1224L): Smart file open, `unpack()` (7-Zip auto-extracts x86/x64 installers to launch embedded ARM64 binaries), ISO `mount()`, `ms-settings:` redirect, Android fallback.
  - `viewer.cpp` (WIC image viewer), `packages.cpp` (dynamic in-memory `.mst` MSI transform swapping 32-bit WiX custom action DLLs for 64-bit), `logon.cpp` (`NetUserAdd` `"user"`), `startup.cpp` (waits until `< 18` active processes before starting Startup apps), `native.cpp` (.NET 4.x NGEN on 32 core assemblies).
- **`app/` (112 files, pure Java)**:
  - Activities/Services/Providers: `MainActivity`, `PanelActivity`, `ProgramActivity` (single-window), `AppsActivity` (`.StartIcon`), `OldAndroid` (< Android 10), `SessionService` (foreground), `WindowsDocuments` (`DocumentsProvider` exposing `C:`), `WindowsFiles` (`ContentProvider`).
  - Display & Input: `PanelView` (1898L framebuffer + touch gestures), `Link` (socket protocol), `ExternalOutput` (776L HDMI/USB-C `Presentation` + phone touchpad/IME), `MouseDock`, `ScreenKeys`, `KeyRow`, `Gamepads`, `ClipboardImage`, `UsbOptical`.
  - Setup & Maintenance: `Setup`, `WindowsImage`, `RemoteImage` (HTTP-range Microsoft ESD streaming), `Unpacker`, `Programs32` (WOW64 backfill for pre-0.2.5 installs), `Programs` + `Newest` (Scoop ARM64 manifest lookup) + `app/res/raw/get.cmd`, `Gpu` (`pntgpu --probe`), `Cleanup`, `Updates`, `Kept` (phantom process / battery guide), `Report`, `Older` (Android 10–11 compat), 24 `values-*/strings.xml` localizations.

---

## 7. Build, Test & Debugging Reference

| Task / Env Var | Command / Value |
| :--- | :--- |
| Build APK | `./scripts/apk.sh` (see `.github/workflows/` for NDK + LLVM-MinGW toolchain) |
| Run guest test suite | `./scripts/test.sh` (126 suites in `tests/guest/*.cmd` vs `.expected`) |
| Run LibreOffice UNO test | `./scripts/test_apps.sh` (`tests/apps/office.py`) |
| Probe GPU / Vulkan / GLES | `pntgpu --probe`, `pntvk --triangle`, `pntgl --probe` / `--gl32` |
| Syscall & HRESULT tracing | `POCKETNT_NTTRACE=errors\|all`, `POCKETNT_SLOW`, `POCKETNT_COUNT`, `POCKETNT_HRTRACE=1`, `POCKETNT_BREAK=...` |
| Emulation & GPU overrides | `POCKETNT_OLD_CPU=1`, `POCKETNT_GPU_LACKS=null,d24,bptc,...`, `POCKETNT_SOUND=out.wav` |
| Disable Android phantom limit | `adb shell settings put global settings_enable_monitor_phantom_procs false` and `adb shell device_config put activity_manager max_phantom_processes 2147483647` |

---

## 8. User Target Device Profile (For Tailored Debugging/Optimization)

- **Device**: POCO F8 Pro — Snapdragon 8 Elite (Oryon, ARMv8.4+ LSE/unaligned native), Adreno 830, 12 GB RAM, `2510×1156` display, Android 17 / HyperOS.
- **Verified Baseline**: **175%** display scaling (`~1434×661` logical) is optimal for touch; 4K 25fps VP9 YouTube in Edge holds ~20% CPU (`1.75 GHz`), `<1%` frame drop, `8.2/10.9 GB` RAM, peaking at `31` processes (phantom-process-killer disable recommended).
- **Known PocketNT Limits on This Host**: Hardware video decode currently capped at H.264 1080p; Edge GPU rasterization disabled; `pntvk` and `pntgl` are still under active upstream development (upstream developers test on PowerVR/Mali, not Adreno).
