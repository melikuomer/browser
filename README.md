# browser

A web browser written from scratch in C: HTML tokenizer and tree builder, CSS,
layout, a software rasterizer, and QuickJS-ng (vendored) running the DOM and
web APIs. The core in `src/c` is shared. Each platform is a thin skin around
it: Android (`src/java`, `src/android`), Windows (`src/win32`), Linux/X11
(`src/linux`), plus a macOS probe (`src/platform/macos`).

Each build script carries its options in its header comment. This README
only covers getting a first build.

## Building

Every build is driven by a bash script and compiles with zig cc. Builds land
in `out/`.

### Windows

**On Windows:** install Git for Windows, zig 0.17 and Python 3, and put zig
and Python on PATH. Then:

    build-windows.bat            :: out\browser-dev.exe
    build-windows.bat release    :: out\browser-<commit12>.exe, clean tree only

The `.bat` only finds Git's bash and runs `scripts/build-windows.sh`. There is
one build script, so the two can't drift apart.

**On Linux or macOS:** cross-compile with `scripts/build-windows.sh`. zig ships
the mingw-w64 headers and import libraries, so nothing else is needed. The
result is one self-contained exe.

### Linux (X11)

    scripts/build-linux.sh       # out/browser-dev-linux

The Linux skin links dynamically against the system libraries: X11, Xext,
OpenSSL, FreeType, fontconfig, ALSA, FFmpeg (avcodec, swscale, swresample,
avutil) and zlib. Install their `-dev` packages. `LINUX_CC=gcc` uses gcc
instead of `cc`.

### Android

    scripts/build.sh --dev       # out/browser-dev.apk

The Android build doesn't use Gradle. It runs NDK clang, javac, d8, aapt2,
zipalign and apksigner directly. It needs:

- **JDK 11 or newer.** It is built and tested with 21.
- **`ANDROID_HOME`** pointing at an SDK with platform 36, build-tools 36.0.0
  and NDK 30.0.16248370.
- **A linux-x86_64 build host.** The script uses the NDK's linux-x86_64
  prebuilt clang.
- **A debug keystore at `~/.android/debug.keystore`.** Android Studio creates
  it. To make one yourself:

      keytool -genkeypair -keystore ~/.android/debug.keystore \
          -storepass android -keypass android -alias androiddebugkey \
          -dname "CN=Android Debug" -keyalg RSA -validity 10000

### macOS

`scripts/build-macos.sh` builds a probe app on Linux with zig. The probe is
not a full browser yet.

### Toolchain location

If `~/tools/env.sh` exists, the scripts source it first. That is how the
development VM provides its toolchains. Anywhere else, the tools are expected
on PATH. `ZIG=/path/to/zig` overrides the zig binary for the Windows and macOS
builds.

## Tests

    tests/run.sh

This builds the core for the host and runs every suite. Each suite prints
its own `passed N failed N skipped N` line. The header of `tests/run.sh`
shows how to run the suites under ASan and UBSan.

## Notes in the repository

- **`NOTES.md`:** the design notes and measurements behind the decisions.
- **`PROGRESS.md`:** the work log.
- **`COMMIT-MAP.txt`:** converts the old commit hashes cited in those files
  and in build names. They predate an author rewrite on 2026-11-26.

## License

MIT, see `LICENSE`. The code under `vendor/` keeps its own licenses.
