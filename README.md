# Phoenicia

A Discord client for Windows Phone 8.1, built on Discord's own Phoenix rendering core.

Phoenicia loads Discord's native ARM shared libraries (extracted from the Android APK) and runs them on a Windows Phone (developed on a Lumia 1020, Snapdragon S4/MSM8960) through a Bionic-to-NT shim layer. The guest binary handles all Discord protocol logic, authentication, and UI layout. The host provides platform services (networking, storage, crypto, audio, video) and renders the guest's view tree as XAML controls.

## What works

- **Sign-in and chat**: Discord's own sign-in, servers, DMs, channels, threads, sending messages, reactions, attachments from the photo library or the file picker, profiles and settings. It's Discord's own UI, drawn natively in XAML.
- **Voice, on by default**: voice channels and calls, with Discord's own media engine running in-process: Opus, echo cancellation, and DAVE end-to-end encryption. The microphone and speaker go through WASAPI. Calls last while the app is on screen. Voice can be turned off in Phoenicia's settings.
- **Video**: other people's cameras and streams, decoded by the phone's hardware H.264 decoder. Sending your own camera isn't done yet.
- **Voice messages**: recording and playback.
- **Notifications**: only what the guest makes itself (failed sends and the like) shows as toasts, plus the tile count. Discord delivers message notifications through Google's or Apple's push services, which this phone doesn't have, so there are none while the app is closed. While it's open, Discord shows its own in-app banners.
- **Phoenicia settings**: a "Phoenicia Settings" row at the top of Discord's settings. It covers the system font, accent colour, the phone's own emoji, vibration, corner rounding, opening links in the browser, voice, and an untested OpenGL (ANGLE) video path.

Known rough edges: the UI doesn't reach 60 fps when opening busy screens, and dragging servers to reorder them doesn't work yet.

## Architecture

```
 Discord Phoenix core (ARM .so from Android APK)
        |
        |  JNI bridge (invoke / applyOps / log)
        |
 +----- v -----------------------------------------+
 |  Bridge layer                                    |
 |  - Wire codec (binary frames, 13 tag types)      |
 |  - JNI 1.6 shim (233 slots, magic-tagged objects)|
 |  - Module dispatch (128 handler slots)            |
 +-------------------------------------------------+
        |                              |
        v                              v
 +---------------+            +------------------+
 |  Host modules |            |  View tree       |
 |  Networking   |            |  Binary ops      |
 |  WebSocket    |            |  (10 op types)   |
 |  Storage      |            +--------+---------+
 |  Database     |                     |
 |  AccessSignIn |                     v
 |  DeviceInfo   |            +------------------+
 |  Timing       |            |  Azimuth (XAML)  |
 |  Crypto       |            |  (WP8.1)        |
 |  ~55 stubs    |            |  Text TUI (dev)  |
 +---------------+            +------------------+
        |
 +----- v -----------------------------------------+
 |  borg, the Bionic shim (WP8.1 only)             |
 |  - ELF loader for ARM32 (APS2 packed relocs)     |
 |  - ARM-state recovery (interrupt-time A32->T32)  |
 |  - libc, pthread, IO, net, time, futex           |
 |  - Soft-float ABI wrappers                       |
 |  - ARM EABI helpers                              |
 +-------------------------------------------------+
```

### Wire protocol

The guest and host communicate through a binary frame protocol:

- **Frame header** (16 bytes): kind, module ID, method ID, request ID, args length
- **Value encoding**: 13 tag types (null, bool, i32, i64, f64, string, array, object with u16 keys, rect, map, words, wpatch)
- **Render ops**: Version byte + stream of ops (CREATE, UPDATE, CHILDREN, DELETE, ROOT, FOCUS, SCROLLTO, REQUESTFRAME, MOTION, CHILDEDITS)
- **Props are positional u16 keys** (871 known), not string names

### Bridge

Three JNI methods connect the guest to the host:

- `invoke([B)[B` — synchronous call from guest to host (request/reply)
- `applyOps([BI)V` — render ops batch from guest
- `log(ILjava/lang/String;)V` — guest logging

The bridge dispatches `invoke` frames by module ID to registered host handlers. The JNI shim provides a full 233-slot JNI 1.6 vtable with magic-tagged wrapper objects (GenArray `0xBAADC0DE`, JStr `0x5712C0DE`, Dbb `0xD18EC0DE`).

### Host modules

14 modules are fully implemented; ~55 more return stub responses:

| Module | ID | Purpose |
|--------|----|---------|
| Access | 1 | Auth state |
| AccessSignIn | 1255 | Login flow |
| AppState | 9 | Foreground/background |
| Crypto | 20 | Encryption primitives |
| Database | 22 | Key-value persistence |
| DeviceInfo | 24 | Screen size, platform info |
| Networking | 43 | HTTP requests (threaded) |
| Orientation | 44 | Screen orientation |
| Storage | 52 | Key-value storage with file backing |
| Timing | 57 | Timestamps |
| UIManager | 59 | Layout metrics |
| WebSocket | 63 | Gateway connection |
| HostRules | 1183 | Feature flags |
| Strings | 1403 | Localized strings |

### Login flow

The guest owns the entire login state machine. The host does not inject tokens or bypass authentication.

1. Guest queries DeviceInfo, Storage, Orientation, HostRules at startup
2. Guest calls AccessSignIn.needsSignIn / AccessSignIn.metadata
3. Guest renders a login screen as ordinary view ops (email input, password input, login button)
4. Host delivers user input as view events (text changes, button press) back to the guest
5. Guest makes HTTP auth requests through the Networking module
6. Guest stores the auth token via Storage
7. Guest transitions to the chat view through normal view ops

### Renderers

- **Azimuth** (`src/renderer/azimuth.cpp`), the XAML renderer: C++/CX. It walks the binary-ops view tree and keeps WP8.1 XAML elements in step with it, rebuilding only the nodes that changed in a pass. Leyline's layout rules (rows, columns, stacks, wrapping flows, fill, flex and absolute children) are a XAML panel of their own (`az_layout.cpp`). Lists make their rows in slices, a few per frame. Animations come from the guest's motion engine, written straight to element transforms. Input goes back to the guest as view events: presses, long presses, row events, scrolls, text changes, pans. Video nodes are SwapChainPanels fed by the hardware decoder.
- **Text TUI** (`src/renderer/text_tui.c`): Dumps the view tree to the terminal for development and debugging.

### Media

The voice and video engine is part of `libapp.so`, the same library as the guest. The host only gives it what Android would:

- `borg_aaudio.c`: Android's AAudio, over WASAPI (`platform/wp_audio.cpp`)
- `borg_mediacodec.c`: the NDK's AMediaCodec, over the Media Foundation H.264 decoder with the Snapdragon's video block (`platform/wp_video.cpp`)
- `host_video.c`: the engine's video tiles, bound to Azimuth's video nodes
- `host_voice.c`, `host_voicemsg.c`: the Voice module, and voice messages
- `borg_egl.c`: EGL and GLES over ANGLE, behind a setting, untested

### borg (the Bionic shim)

On WP8.1, the ARM `.so` files can't use Android's Bionic libc. The shim layer, borg (`src/borg/`), provides:

- **ELF loader**: Loads ARM32 ELF binaries, handles all relocation types including APS2 packed relocations (SLEB128-encoded, 231,230+ entries in libapp.so alone)
- **ARM-state recovery**: WP8.1 only supports Thumb-2 execution; the kernel faults on any interrupt or page fault taken while the CPU is in ARM (A32) mode. The vectored exception handler catches these, translates the single interrupted ARM instruction to its Thumb-2 equivalent, executes it, and resumes at the next ARM instruction. ARM code runs natively ~99% of the time; only interrupted instructions are emulated. The translator covers the full A32 instruction set including NEON, verified against all 81,672 distinct ARM instructions in libapp.so
- **Soft-float ABI wrappers**: Android armeabi-v7a uses softfp calling convention (floats in core registers); MSVC ARM uses VFP registers. Wrappers bridge the mismatch for math, string-to-float, and other float-returning shims
- **Symbol tables**: ~300 symbols across libc, pthread, math, networking, IO, time, signal, dl, log, eabi, cxx, posix, android, fortify, openssl, math_ext, stdio_ext, wchar, and misc categories
- **Linux syscall shims**: futex (used by Rust for thread parking), gettid, getpid, getrandom
- **ARM EABI helpers**: `__aeabi_memcpy`, `__aeabi_memset`, `__aeabi_memmove` families
- **C++ runtime stubs**: `__cxa_atexit`, `__cxa_finalize`, `__sF`

## Building

### Dev build (macOS / Linux)

Requirements: a C99 compiler, libcurl, pthreads.

```
make
./phoenicia --mock        # login screen mock (9 nodes)
./phoenicia --mock-chat   # full login-to-chat flow (26 nodes)
./phoenicia <path/to/liblibdiscord_wasm_host.so>  # real guest
```

The dev build compiles ~28 C source files with zero warnings. It uses `dlopen`/`dlsym` for the guest library and curl for HTTP/WebSocket. The Bionic shim and Azimuth (the XAML renderer) are excluded (`#ifdef _WIN32`).

### WP8.1 build

Requirements: Windows 8.1, Visual Studio 2013, Windows Phone SDK 8.1, and a developer-unlocked phone.

Open `WPDiscord.vcxproj` in VS2013. The project targets the `v120_wp81` platform toolset for ARM:

- C files: compiled as C, no PCH, WinRT disabled
- C++/CX files: compiled with `/ZW`, precompiled headers enabled
- Links: `ws2_32.lib` and the Windows Phone libraries

`deploy/deploy.sh` builds on a Windows VM over SSH and installs on the phone: `./deploy/deploy.sh --release --deploy`. See `deploy/README.md` for the setup.

### First run

The Discord libraries are not shipped with the app. On first launch, Phoenicia's setup page fetches them from a Discord Android APK, with range requests so that only the needed parts are downloaded, or extracts them from an APK file you pick. It installs them into the app's local storage.

### Guest libraries

The setup page takes these from the `config.armeabi_v7a` split of the Discord build it installs, and stores them in the app's LocalCacheFolder beside the resources (`discord\<build>\lib\armeabi-v7a\`):

- `liblibdiscord_wasm_host.so` (~6 MB) — exports WasmRuntime JNI symbols
- `libapp.so` (~62 MB) — exports only `JNI_OnLoad`

Both are loaded in sequence: host lib first (to resolve JNI entry points), then app lib (which calls `JNI_OnLoad` to register itself).

## Project structure

```
src/
  bridge/       Wire codec, JNI shim, frame dispatch, module registration
  host/         Host modules, guest runtime loader, event queue
  renderer/     View tree, Azimuth (XAML renderer), text TUI
  borg/         borg: the Bionic ELF loader, symbol shims, ARM-state recovery (WP8.1 only)
  test/         Mock guest for testing without the real .so
  platform/     WP8.1 services: HTTP, WebSocket, audio, H.264 decoding, toasts, haptics
  setup/        First-run setup: fetching and extracting the Discord libraries
  app/          WP8.1 XAML app shell (App.xaml, Package.appxmanifest)
tools/          Standalone binary patcher, ARM translator test harness
Makefile        Dev build
WPDiscord.vcxproj  VS2013 project for WP8.1
```

## Status

Phoenicia is a daily-usable Discord client on the Lumia 1020: sign-in, chat, voice and video calls all run on the real guest binary. Current work is on smoothness (the MSM8960 has two cores, shared by the guest, the voice engine and XAML) and on the remaining gaps listed under [What works](#what-works).

The dev build works end-to-end in mock mode: bootstrap, AccessSignIn negotiation, login screen rendering, user input delivery, HTTP auth, token storage, and chat view transition.

## Licence

MIT. See [LICENCE](LICENCE).
