# Insomniac

CPU-throughput and memory benchmark with one native engine for **Android, Windows and Linux** (macOS/iOS planned). Every platform runs the same ten workloads from the same C++ source, with the same timing rules, dataset seeds, vendored zlib and compiler flags, and scores against the same Nokia 8 (Snapdragon 835) reference, so results are comparable across systems.

Scoring generation `TB-9.5-NOKIA8-SD835`: each workload scores `800 × throughput / Nokia 8 multi-core throughput`, and the overall score is a weighted geometric mean of three sections (Integer 48%, Floating Point 48%, Crypto 4%). AES-256 uses ARMv8 Crypto Extensions or AES-NI where the CPU has them and a portable T-table AES otherwise.

## Downloads

Grab builds from [Releases](../../releases): `insomniac-windows-x64.zip` (`Insomniac.exe` GUI for Windows 7+ and `insomniac-cli.exe`, both single self-contained files), `insomniac-linux-x86_64.tar.gz` / `insomniac-linux-arm64.tar.gz` (`insomniac-gui` window and `insomniac` CLI), `insomniac-android-<version>.apk`.

Channels: tags `vX.Y.Z-alpha.N` → **Alpha**, `vX.Y.Z-beta.N` → **Beta** (both pre-releases), `vX.Y.Z` → **Release**.

## GPU benchmark

Six tests: geometry, texture & fill, shader math, compute, bandwidth and the Sakura scene (1920x1080 offscreen). Each scores 1000 at a stock Galaxy S24 Ultra; the GPU score is their geometric mean (`GPU-0.2`).

Two selectable APIs run the same tests:

- **Vulkan 1.1** (default).
- **OpenGL**: OpenGL ES 3.1 on Android, OpenGL 4.3 core on Windows and Linux (Linux falls back to ES 3.1). Shaders are translated from the same GLSL sources as the Vulkan SPIR-V (`tools/compile_shaders_gl.py`). The geometry, textures, sizes and timing loop are shared, and frames render identically.

Both are scored against the same reference, so the numbers compare directly between APIs. Select the API in the app's GPU section, in the desktop GUIs' GPU list, or with `insomniac --api opengl gpu-suite`.

## Desktop CLI

```text
insomniac                 # multi-core suite, 4 s cooldowns, single-core suite (same as the app)
insomniac --cooldown 0    # no rests between subtests
insomniac --json run.json # save raw results
insomniac info | memory | workload <id> [--cpu N]
insomniac gpu-suite [--api vulkan|opengl]   # six GPU tests, scored
insomniac gpu [--api opengl] [--onscreen]   # Sakura scene only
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
| `gpu/` | GPU benchmark: `gpu_shared.hpp` (tests, scene, references), `vk_engine.cpp` (Vulkan), `gl_engine.cpp` + `gl_platform.inc` (OpenGL / ES), `gpu_api.cpp` (C API, API selection), `shaders/` (one GLSL source for both APIs). |
| `tests/` | Host tests incl. `hotplug_sim.sh` (simulated CPU hotplug and cpuset restriction, no root needed). `tools/hotplug_vm_sim.cpp` does the same on a real kernel (root, disposable VM only). |
| `docs/ROADMAP.md` | What's next. |

Build: `cmake -S . -B build -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ && cmake --build build && ctest --test-dir build`. Android: `cd android && ./gradlew assembleDebug`.

---

## Android app notes (upstream 0.9.7)

### Insomniac 0.9.7 Beta

Insomniac is a native Android CPU-throughput and memory benchmark. Version 0.9.5c re-bases the scores on the Nokia 8 measured with the 0.9.3b engine and weights the overall score by section (Integer 48%, Floating Point 48%, Crypto 4%). Version 0.9.3b was a corrective engine release on top of the 0.9.0 beta: hotplug-safe core activation and pinning, a single-core target chosen from the startup profile, keep-screen-on during runs, a bundled zlib, hardware AES where the CPU has it, allocation-free route planning, a finer cache sweep and a new memory latency sweep. Score Builder is unchanged. See `CHANGELOG.md` for the full list.

### Highlights

- Local leaderboard (0.9.7): Single Core and Multi Core tabs on the results screen with reference devices, tap-to-expand category scores and an in-app Compare screen. Reference data: `app/src/main/assets/leaderboard.json`.
- Material 3 interface with a red/orange Insomniac identity, light/dark palettes, and Android 12+ dynamic tonal surfaces.
- Clean user-facing benchmark screens. Affinity masks, worker diagnostics and internal pinning details are kept out of the standard result presentation; device details remain available in Phone Info and experimental tools remain under Developer settings.
- Expandable Single Core and Multi Core score panels, followed by category scores and individual workload throughput.
- Ten CPU workloads calibrated against the Nokia 8 Snapdragon 835 (MSM8998).
- Configurable CPU subtest cooldown from 0 to 10 seconds.
- Developer-only Score Builder for manually ordered individual workload runs, a configurable rest interval, best-result retention, and a clearly marked optimized result.
- Existing memory benchmark, device inventory, startup CPU profiler and benchmark history retained.

### Scoring

The 0.9.5 Nokia 8 calibration (`TB-9.5-NOKIA8-SD835`) uses the Nokia 8 Multi-Core throughput measured with the 0.9.3b engine. Each workload is normalized against its own Nokia 8 Multi-Core reference throughput:

```text
workload score = 800 × measured throughput / Nokia 8 reference throughput
```

The Single-Core and Multi-Core aggregate scores are a weighted geometric mean of three section scores. Each section score is the geometric mean of its workloads:

- **Integer, 48%:** video encoding, min-cost route planning, discrete-event network simulation, high-compression data pipeline. Video counts as integer because its kernel is integer motion search and quantisation.
- **Floating Point, 48%:** ray tracing, molecular dynamics, FP32 lattice fluid, tensor-field evolution, finite-element tomography solver.
- **Crypto, 4%:** AES-256 CTR.

```text
aggregate = exp( 0.48 × ln(Integer) + 0.48 × ln(FP) + 0.04 × ln(Crypto) )
```

The reference Multi-Core aggregate is 800; the derived reference Single-Core aggregate is approximately 192. The category lanes on the results screen stay unweighted, with Video / Media shown on its own. Runs saved by versions before 0.9.5 keep their equal-weight aggregate.

Category scores are geometric means of their member workload scores:

- **Integer:** min-cost route planning, discrete-event network simulation, high-compression data pipeline.
- **Floating Point:** ray tracing, molecular dynamics, FP32 lattice fluid, tensor-field evolution, finite-element tomography solver.
- **Crypto:** AES-256 CTR (ARMv8 Crypto Extensions or AES-NI when the CPU has them, portable T-table software AES otherwise; the result row names the implementation).
- **Video / Media:** video encoding.

Because AES now uses the CPU's AES instructions where they exist, ARMv8 devices with the crypto extensions score much higher on that workload than in 0.9.0, and this raises their aggregates accordingly; ARMv7 devices keep the software path. Memory measurements remain independent and uncalibrated. The CPU workload suite is inspired by SPEC CPU2017 application classes but is not SPEC-compliant and must not be presented as an official SPEC score.

### Score Builder

Score Builder is an experimental feature in Developer settings. It allows each of the ten Single-Core and ten Multi-Core workloads to be run independently and in any order. Re-running a workload retains the best valid throughput. Single-Core samples are locked to the same selected CPU so one optimized single-core aggregate does not mix different cores. A rest delay between runs can be configured from 0 to 600 seconds.

When all twenty workload/mode combinations are present, Insomniac can create an optimized result. It is explicitly labelled and must not be compared with results from the regular benchmark. It is a user-optimized composite, not a conventional one-session benchmark run.

### Compatibility

- Application ID: `dev.nightshot.throughputbench` (kept for in-place upgrades and history compatibility).
- Version: `0.9.7` (version code 24). Baseline `TB-9.5-NOKIA8-SD835` (Nokia 8 = 800 Multi-Core, about 192 Single-Core).
- Minimum Android API: 24 (Android 7.0 Nougat). Target SDK: 28 (unchanged).
- Compile SDK: 35.
- ABI filters, NDK 27.0.12077973 and CMake 3.22.1 are unchanged. The native library no longer links the system `libz.so`; zlib 1.3.1 is bundled in `app/src/main/cpp/third_party/zlib` (zlib license).

The 16 KB ELF page-size compatibility warning shown on newer Android versions is not claimed as resolved by this release. Proper 16 KB native ELF and APK alignment is a release gate for 1.0.0.

### Build on Windows

Requirements: JDK 17, Android SDK Platform 35 and Build Tools, Android NDK `27.0.12077973`, and CMake `3.22.1`. The helper obtains or reuses Gradle 8.9 and resolves the Android SDK from `ANDROID_SDK_ROOT`, `ANDROID_HOME`, the standard `%LOCALAPPDATA%\Android\Sdk` directory, or `local.properties`.

From the `android` directory in PowerShell:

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

### Validation

0.9.3b was built with Gradle 8.9 / AGP 8.7.3 / NDK 27 into a debug APK. The native smoke harness passes on x86-64 (GCC and Clang), arm64 and 32-bit ARM (under QEMU, with and without crypto extensions), and real CPU hotplug and cpuset tests were run on a Linux kernel. Handset tests are still required; see `VALIDATION.md`.

See `BENCHMARKS.md` for workload design and metric interpretation, `TESTING.md` for the device acceptance plan, `VALIDATION.md` for completed checks and limitations, and `CHANGELOG.md` for release history.

### Acknowledgements

The Material 3 UI architecture and design direction were informed by [StudyDroid by JeyKul](https://github.com/JeyKul/StudyDroid), particularly its native Android/Jetpack Compose implementation. Insomniac uses an independent implementation and does not include copied StudyDroid source code.
