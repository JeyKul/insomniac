# Insomniac

CPU-throughput and memory benchmark with one native engine for **Android, Windows and Linux** (macOS/iOS planned). Every platform runs the same ten workloads from the same C++ source, with the same timing rules, dataset seeds, vendored zlib and compiler flags, and scores against the same Nokia 8 (Snapdragon 835) reference, so results are comparable across systems.

## Downloads

Grab builds from [Releases](../../releases): `insomniac-windows-x64.zip` (`Insomniac.exe` GUI for Windows 7+ and `insomniac-cli.exe`, both single self-contained files), `insomniac-linux-x86_64.tar.gz` / `insomniac-linux-arm64.tar.gz` (`insomniac-gui` window and `insomniac` CLI), `insomniac-android-<version>.apk`.

Channels: tags `vX.Y.Z-alpha.N` → **Alpha**, `vX.Y.Z-beta.N` → **Beta** (both pre-releases), `vX.Y.Z` → **Release**.

## Desktop CLI

```text
insomniac                 # multi-core suite, 4 s cooldowns, single-core suite (same as the app)
insomniac --cooldown 0    # no rests between subtests
insomniac --json run.json # save raw results
insomniac info | memory | workload <id> [--cpu N]
```

## Layout

| Path | What |
|---|---|
| `core/` | Engine + C API (`core/include/insomniac/insomniac.h`). `workloads.inc` is the benchmark; `runner_linux.inc` (Linux/Android, hard affinity, hotplug-aware) and `runner_portable.inc` (Windows, Apple) only place threads. |
| `android/` | Android app (Compose); `jni_bridge.cpp` wraps the C API. |
| `cli/` | Desktop CLI. |
| `gui/windows/` | Win32 GUI (Windows 7+, system DLLs only). Benchmarks run in a worker process; crashes are logged to `%LOCALAPPDATA%\Insomniac\logs` and reported without closing the window. |
| `gui/linux/` | Linux GUI (`insomniac-gui`): Dear ImGui on GLFW/X11 + OpenGL 3, all built in; links only glibc and loads X11/GL at runtime. Same worker-process design; logs in `~/.local/state/insomniac/logs`. |
| `frontend/` | Benchmark sequence shared by the CLI and GUI (same as the Android app). |
| `third_party/zlib/` | zlib 1.3.1, built from source everywhere. |
| `tests/` | Host tests incl. `hotplug_sim.sh` (simulated CPU hotplug). |
| `docs/ROADMAP.md` | What's next. |

Build: `cmake -S . -B build -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ && cmake --build build && ctest --test-dir build`. Android: `cd android && ./gradlew assembleDebug`.

---

## Original 0.9.0 notes

### Insomniac 0.9.0 Beta

Insomniac is a native Android CPU-throughput and memory benchmark. Version 0.9.0 is the first beta release and introduces a complete Jetpack Compose / Material 3 interface while retaining the existing native C++17 benchmark engine and the Nokia 8 Snapdragon 835 scoring reference introduced in 0.8.1.

## Highlights

- Material 3 interface with a red/orange Insomniac identity, light/dark palettes, and Android 12+ dynamic tonal surfaces.
- Clean user-facing benchmark screens. Affinity masks, worker diagnostics and internal pinning details are kept out of the standard result presentation; device details remain available in Phone Info and experimental tools remain under Developer settings.
- Expandable Single Core and Multi Core score panels, followed by category scores and individual workload throughput.
- Ten CPU workloads calibrated against the Nokia 8 Snapdragon 835 (MSM8998).
- Configurable CPU subtest cooldown from 0 to 10 seconds.
- Developer-only Score Builder for manually ordered individual workload runs, a configurable rest interval, best-result retention, and a clearly marked optimized result.
- Existing memory benchmark, device inventory, startup CPU profiler and benchmark history retained.

## Scoring

The 0.8.1 Nokia 8 calibration is retained. Each workload is normalized against its own Nokia 8 Multi-Core reference throughput:

```text
workload score = 800 × measured throughput / Nokia 8 reference throughput
```

The Single-Core and Multi-Core aggregate scores are the geometric mean of their ten workload scores. The reference Multi-Core aggregate is 800; the derived reference Single-Core aggregate is approximately 203.85 (displayed as 204).

Category scores are geometric means of their member workload scores:

- **Integer:** min-cost route planning, discrete-event network simulation, high-compression data pipeline.
- **Floating Point:** ray tracing, molecular dynamics, FP32 lattice fluid, tensor-field evolution, finite-element tomography solver.
- **Crypto:** AES-256 CTR.
- **Video / Media:** video encoding.

Memory measurements remain independent and uncalibrated. The CPU workload suite is inspired by SPEC CPU2017 application classes but is not SPEC-compliant and must not be presented as an official SPEC score.

## Score Builder

Score Builder is an experimental feature in Developer settings. It allows each of the ten Single-Core and ten Multi-Core workloads to be run independently and in any order. Re-running a workload retains the best valid throughput. Single-Core samples are locked to the same selected CPU so one optimized single-core aggregate does not mix different cores. A rest delay between runs can be configured from 0 to 600 seconds.

When all twenty workload/mode combinations are present, Insomniac can create an optimized result. It is explicitly labelled and must not be compared with results from the regular benchmark. It is a user-optimized composite, not a conventional one-session benchmark run.

## Compatibility

- Application ID: `dev.nightshot.throughputbench` (kept for in-place upgrades and history compatibility).
- Version: `0.9.0` (version code 19).
- Minimum Android API: 24.
- Compile SDK: 35.
- The 0.9.0 package retains the existing ABI filters and NDK/CMake configuration from 0.8.1.

The 16 KB ELF page-size compatibility warning shown on newer Android versions is not claimed as resolved by this release. Proper 16 KB native ELF and APK alignment is a release gate for 1.0.0.

## Build on Windows

Requirements: JDK 17, Android SDK Platform 35 and Build Tools, Android NDK `27.0.12077973`, and CMake `3.22.1`. The helper obtains or reuses Gradle 8.9 and resolves the Android SDK from `ANDROID_SDK_ROOT`, `ANDROID_HOME`, the standard `%LOCALAPPDATA%\Android\Sdk` directory, or `local.properties`.

From the extracted project root in PowerShell:

```powershell
.\build-debug.ps1
```

The generated debug APK is:

```text
app\build\outputs\apk\debug\app-debug.apk
```

Install over the existing application to retain local history and preferences:

```powershell
& "$env:LOCALAPPDATA\Android\Sdk\platform-tools\adb.exe" install -r ".\app\build\outputs\apk\debug\app-debug.apk"
```

Do not uninstall the existing app before upgrading.

## Validation

The native smoke harness passes under GCC and Clang on host Linux, including all ten CPU workload paths, single-core suite affinity/progress/cancellation, multi-core placement, startup profiling, memory execution and AES known-answer validation. These are host-native checks only. The Android Gradle/Compose build, APK packaging, Android ARM compilation and handset tests still need to be completed in an Android development environment.

See `BENCHMARKS.md` for workload design and metric interpretation, `TESTING.md` for the device acceptance plan, `VALIDATION.md` for completed checks and limitations, and `CHANGELOG.md` for release history.

## Acknowledgements

The Material 3 UI architecture and design direction were informed by [StudyDroid by JeyKul](https://github.com/JeyKul/StudyDroid), particularly its native Android/Jetpack Compose implementation. Insomniac uses an independent implementation and does not include copied StudyDroid source code.
