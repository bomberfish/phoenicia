# Phoenicia

A Discord client for Windows Phone 8.1, built on Discord's own Phoenix rendering core.

Phoenicia loads Discord's native ARM shared libraries (extracted from the Android APK) and runs them on a Lumia 1020 through a Bionic-to-NT shim layer. The guest binary handles all Discord protocol logic, authentication, and UI layout. The host provides platform services (networking, storage, crypto) and renders the guest's view tree as XAML controls.

**Current scope: text chat only.** Voice is not implemented.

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
 |  Timing       |            |  XAML renderer   |
 |  Crypto       |            |  (WP8.1)        |
 |  ~55 stubs    |            |  Text TUI (dev)  |
 +---------------+            +------------------+
        |
 +----- v -----------------------------------------+
 |  Bionic shim (WP8.1 only)                       |
 |  - ELF loader for ARM32                          |
 |  - libc, pthread, IO, net, time                  |
 |  - ARM EABI helpers                              |
 |  - ALooper / AndroidBitmap stubs                 |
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

- **XAML renderer** (`src/renderer/xaml_renderer.cpp`): C++/CX, walks the binary-ops view tree and creates WP8.1 XAML controls. Hooks TextBox changes to `host_input_text_change()` and taps to `host_press()`. Maps view kinds (text, input, scroll, stack, navigator, image) to XAML equivalents.
- **Text TUI** (`src/renderer/text_tui.c`): Dumps the view tree to the terminal for development and debugging.

### Bionic shim

On WP8.1, the ARM `.so` files can't use Android's Bionic libc. The shim layer (`src/shim/`) provides:

- **ELF loader**: Loads ARM32 ELF binaries, handles relocations (R_ARM_RELATIVE, ABS32, GLOB_DAT, JUMP_SLOT)
- **Symbol tables**: libc, pthread, math, networking, IO, time functions mapped to NT/WinRT equivalents
- **ARM EABI helpers**: `__aeabi_memcpy`, `__aeabi_memset`, `__aeabi_memmove` families
- **C++ runtime stubs**: `__cxa_atexit`, `__cxa_finalize`, `__sF`
- **Android API stubs**: ALooper, AndroidBitmap (no-op implementations)

## Building

### Dev build (macOS / Linux)

Requirements: a C99 compiler, libcurl, pthreads.

```
make
./phoenicia --mock        # login screen mock (9 nodes)
./phoenicia --mock-chat   # full login-to-chat flow (26 nodes)
./phoenicia <path/to/liblibdiscord_wasm_host.so>  # real guest
```

The dev build compiles ~28 C source files with zero warnings. It uses `dlopen`/`dlsym` for the guest library and curl for HTTP/WebSocket. The Bionic shim and XAML renderer are excluded (`#ifdef _WIN32`).

### WP8.1 build

Requirements: Windows 8.1, Visual Studio 2013, Windows Phone SDK 8.1.

Open `WPDiscord.vcxproj` in VS2013. The project targets the `v120_wp81` platform toolset for ARM:

- C files: compiled as C, no PCH, WinRT disabled
- C++/CX files: compiled with `/ZW`, precompiled headers enabled
- Links: `ws2_32.lib`, `winhttp.lib`, `bcrypt.lib`

The `.so` files from the Android APK (`apk-armeabi/lib/armeabi-v7a/`) must be present but are not checked in.

### Guest libraries

Extract from a Discord Android APK (armeabi-v7a):

- `liblibdiscord_wasm_host.so` (~5.8 MB) — exports WasmRuntime JNI symbols
- `libapp.so` (~63 MB) — exports only `JNI_OnLoad`

Both are loaded in sequence: host lib first (to resolve JNI entry points), then app lib (which calls `JNI_OnLoad` to register itself).

## Project structure

```
src/
  bridge/       Wire codec, JNI shim, frame dispatch, module registration
  host/         Host modules, guest runtime loader, event queue
  renderer/     View tree, XAML renderer, text TUI
  shim/         Bionic ELF loader and symbol shims (WP8.1 only)
  platform/     Dev-build backends (curl WebSocket)
  test/         Mock guest for testing without the real .so
  app/          WP8.1 XAML app shell (App.xaml, Package.appxmanifest)
tools/          Standalone binary patcher
Makefile        Dev build
WPDiscord.vcxproj  VS2013 project for WP8.1
```

## Status

Working end-to-end in mock mode: bootstrap, AccessSignIn negotiation, login screen rendering, user input delivery, HTTP auth, token storage, and chat view transition. The WP8.1 build deploys and runs on the Lumia 1020: the ELF loader successfully loads both .so files and applies all 231,230+ packed relocations. Init functions are partially executing; ARM-mode code compatibility is under active development.

## Licence

MIT. See [LICENCE](LICENCE).
