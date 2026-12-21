# Insomniac 0.9.3b — implementation validation

## Completed for 0.9.3b

**Android build.** `assembleDebug` with Gradle 8.9, AGP 8.7.3, Kotlin 2.0.21, NDK 27.0.12077973, CMake 3.22.1 (the 0.9.0 toolchain) succeeded on the first attempt, with no new Kotlin or native warnings. APK: `dev.nightshot.throughputbench`, versionCode 20, versionName 0.9.3b, minSdk 24, targetSdk 28, ABIs arm64-v8a / armeabi-v7a / x86_64. The native library no longer lists `libz.so` as NEEDED, exports 11 JNI functions, imports only base `LIBC` symbols (no post-API-24 symbol versions) and contains AESE/AESMC code on arm64 (243 instructions) and armeabi-v7a (135), and AESENC on x86_64. On armeabi-v7a, `aes_armv8.cpp` alone is compiled with `-march=armv8-a -mfpu=crypto-neon-fp-armv8` and is reached only when HWCAP2_AES is set.

**Native compilation.** `benchmark_engine.cpp` builds with Clang 18 and GCC 13 (`-std=c++17 -O3 -fno-exceptions -Wall -Wextra`) with no warnings, both with and without the hardware AES sources.

**Equivalence with 0.9.0** (separate harness compiled against the 0.9.0 and 0.9.3b engines):
- Route planner: identical min-cost-flow results for seeds 1, 2, 17, 123 and 99991 across four consecutive solves each, on x86-64, arm64 and 32-bit ARM.
- Compression: the reused-stream `deflateReset` path produces output byte-identical to one-shot `compress2` at level 9 with the bundled zlib 1.3.1. That output also matches host system zlib 1.3 for the workload's input (426,910 bytes).
- AES-256 CTR: the 0.9.3b software path reproduces the 0.9.0 ciphertext exactly. Hardware paths (AES-NI, ARMv8 CE on AArch64 and AArch32) match the software path for 1-100 blocks, multi-lane tails and a counter that wraps 2^64, and pass FIPS-197 C.3 through the CTR dispatcher. Under QEMU, Cortex-A15 and Cortex-A7 (no crypto) select the software path, and Cortex-A53/A57/max select ARMv8 CE.

**Smoke harness** (`tests/native_workload_smoke.cpp`, updated): passes on x86-64, on arm64 under qemu-aarch64, and on 32-bit ARM under qemu-arm with both crypto and non-crypto CPU models. New coverage includes the hardware AES dispatcher, multi-core over present CPUs (not partial when all are online), per-thread cache arrays with the correct working-set report, single-core memory placement, and latency separating a 16 KiB chain from a 64 MiB chain (x86 host: 1.3 ns vs 171 ns).

**Real CPU hotplug and cpuset tests** were run on a Linux 6.18 VM kernel as root, by writing `/sys/devices/system/cpu/cpuN/online` and using a cgroup v1 cpuset (`tests/hotplug_sim.cpp`, kept outside the app). The same scenarios were run against 0.9.0:

| Scenario | 0.9.0 | 0.9.3b |
|---|---|---|
| Single-core target offline, comes online after 600 ms | suite fails (EINVAL, no wake) | woken and pinned after ~635 ms; 3 light helper threads added during the wait; all lanes valid |
| Target unplugged twice during the suite (700 ms and 300 ms) | suite aborts after lane 1 | all 10 lanes valid; 2 slices discarded, 2 re-pins |
| One CPU offline for the whole multi-core run | workload fails | runs on 3 of 4 CPUs, marked partial, offline CPU listed |
| One CPU offline, back after 400 ms | fixed 2.5 s activation | activation ends at ~435 ms; full run |
| CPU unplugged for 500 ms mid multi-core run | ok | ok; 24-25 placement events, workers end on their CPUs |
| App cpuset limited to CPUs 0-2 | multi-core fails; single-core on CPU 3 reports a generic error | multi-core runs on 0-2 with CPU 3 reported restricted after ~330 ms; single-core on 3 reports `cpu_restricted_by_cpuset`; memory and prebench consistent |

## Not completed for 0.9.3b

- No handset run. Compose UI changes (single-core target line, partial-run notice, latency sweep screens, keep-screen-on) were compiled but not exercised at runtime. Android-specific hotplug drivers (mpdecision, msm_hotplug, core_ctl) were emulated by sysfs writes, not run.
- The APK built here is signed with this build machine's debug key. Installing it over a build signed with another key requires uninstalling first, which clears local history. Building the source in Android Studio with your own key upgrades in place.
- 16 KB ELF alignment is still not addressed (a 1.0.0 gate, as before).

# Insomniac 0.9.0 — implementation validation (previous release)

## Completed in the current development environment

- Audited the 0.8.1 source archive before editing. The Nokia 8 Snapdragon 835 `Baseline.kt` calibration values and score formula were preserved.
- Added the Jetpack Compose / Material 3 presentation module, red/orange Insomniac theme, light/dark palette, Android 12+ dynamic tonal surface support, expandable score lanes/categories/workloads and Material 3 confirmation dialogs.
- Reconnected existing CPU, memory, history, device-information and startup-profiling flows to the Compose UI. The benchmark engine and calibration remain separate from the presentation layer.
- Added the persistent 0–10 second CPU subtest cooldown, including native single-core suite cooldown intervals and progress updates during those intervals. Memory workload timing remains independent.
- Added persistent Developer Score Builder collection for all 20 workload/mode combinations. It retains the best valid throughput, allows arbitrary order, stores a 0–600 second between-run delay, locks Single-Core samples to one selected CPU, and persists the collection.
- Added an optimized-result history tag, badge/disclaimer, and fingerprint-based duplicate prevention when the same completed result is viewed again.
- Added JeyKul / StudyDroid acknowledgement in Settings → About app. The public Android branch was inspected as a design and architectural reference; its source files were not copied.
- Converted Score Builder and history destructive confirmations from platform `AlertDialog.Builder` to Compose Material 3 `AlertDialog`.
- Updated release metadata to versionCode 19 / versionName 0.9.0.

## Native compilation and regression tests completed

- Compiled the production `benchmark_engine.cpp` as a host x86-64 shared library with both GCC and Clang, using C++17, `-O3`, `-fno-exceptions`, `-fPIC`, pthreads, host JNI headers, zlib, `-Wall -Wextra -Werror`. Both builds completed without warnings or errors.
- Compiled `tests/native_workload_smoke.cpp` against the production native engine with both GCC and Clang using `-Wall -Wextra -Werror`; both test executables passed.
- Harness coverage includes all ten CPU workload IDs returning positive work, one persistent worker across the ten single-core workload suite, placement and effective affinity checks, monotonic live progress through 10,000/10,000 including updates after the halfway point, cooperative cancellation, all-possible-CPU multi-core placement, simultaneous prebench, CPU inventory, per-core profile placement/restoration, memory info and memory workload execution, AES-256 known-answer correctness, compiler-pipeline parser validation and sparse CPU-list parsing.
- The 0.9.0 harness was run with a non-zero short test cooldown between single-core lanes to exercise the newly added wait/progress path. The app itself requests the user-configured value clamped to 0–10,000 ms and retains the 2,000 ms warm-up and 2,000 ms measurement windows.
- Source-level checks confirmed the native JNI signature and Kotlin declaration both carry the new cooldown argument. The host tests exercise the production C++ path but do not compile Kotlin or execute on Android.

## Not completed — requires an Android SDK/NDK and physical or emulated device

- No Android Gradle build, Kotlin/Compose compilation, APK packaging, or installation was performed. This environment does not have the Android SDK/NDK or a configured Android build installation.
- No Android ARM64, ARMv7 or x86_64 NDK binary was produced. Host shared-library builds are x86-64 only.
- No runtime interaction test of Compose navigation, Material 3 dialogs, slider behavior, result expansion, history persistence or Score Builder was possible here. Those are release acceptance items in `TESTING.md`.
- No handset test was performed on the Nokia 8 Snapdragon 835 or other devices. Android affinity/cpuset/hotplug semantics, thermal behavior, DVFS stability and benchmark repeatability therefore remain to be verified.
- 16 KB ELF LOAD-segment alignment and APK ZIP alignment are not claimed as fixed or verified in 0.9.0. They remain a 1.0.0 release gate.

Host-native regression tests validate the C++ workloads and host Linux affinity/JNI result contracts only. They do not prove Android Kotlin/Compose compile correctness, Android ABI compatibility, ARM code generation, ART runtime behavior or device performance.

---

# 0.8.1 / prior versions validation report

## 0.8.1 scoring calibration validation

- The ten Multi-Core reference throughputs are taken from the Nokia 8 Snapdragon 835 measurements supplied by the user. The screenshot's displayed values are used as supplied (rounded to the shown precision); no undisclosed additional precision is assumed.
- The baseline normalizes each workload as `800 × measured throughput / matching Multi-Core reference throughput`. An isolated Kotlin compilation of `Baseline.kt` passed using a minimal `android.content.Context` stub.
- A Kotlin scoring harness passed checks for all ten workload IDs, all ten reference scores equalling 800 within floating-point tolerance, rejection of unknown workload IDs and non-finite throughput, geometric-mean aggregation, and the Nokia 8 Single-Core aggregate of 203.84553008.
- `MainActivity.kt` was updated only where required to aggregate and display all ten individual scores; 0.8.0 contained explicit first-five-workload gates. Release metadata was advanced to versionCode 18 / versionName 0.8.1.
- No native benchmark source or benchmark execution parameters were changed.

## Not completed — Android/device validation still required

- No Android Gradle build or APK packaging was performed in this container because Android SDK/NDK components and a Gradle 8.9 installation are not configured here.
- No installation or runtime test on the Nokia 8 or another Android handset was performed. The user must verify real device output, score display and cross-device normalization.

## 0.8.0 workload-expansion validation

- Inspected the actual 0.7.6 source archive and added five new native workload IDs (5–9), preserving the existing five IDs. Kotlin's workload catalogue, history name mapping, per-workload result parser, throughput units, single-core suite progress, and developer override are extended to all ten IDs.
- GCC 14.2 and Clang 17 compiled the production `benchmark_engine.cpp` as host shared libraries with C++17, `-O3`, `-fno-exceptions`, `-Wall -Wextra -Werror`, JNI headers and host zlib. Both builds completed without warnings or errors.
- The complete native smoke harness compiled and passed under GCC and Clang. It exercised all ten workload IDs for positive timed work, the ten-lane single-core JNI suite, same-CPU/singleton affinity checks for every lane, monotonic progress beyond 5,000/10,000 and final 10,000/10,000, cancellation, all-possible-CPU multi-core execution, simultaneous prebench, per-core profile placement/restoration, memory execution, AES-256 FIPS known-answer validation and CPU-list parsing.
- The single-core suite regression harness uses a 200 ms warm-up and 250 ms measured interval per lane to keep host tests short. The Android app still requests 2,000 ms warm-up and 2,000 ms measurement for every workload. The shorter native minimum exists only to let the test harness exercise all ten sequential lanes efficiently.
- A deterministic network workload seed initially exposed unbounded retry-branch growth. The retry event state was corrected so the retry path remains marked through forwarding, and event execution is split into at-most-256-event batches. The regression case now completes timed slices and the full ten-lane suite.
- The LBM pull-streaming path now applies bounce-back when an upstream source cell is an obstacle, in addition to the solid-cell bounce-back update. The FP32 lattice kernel and all other new kernels returned positive work counts in the smoke run.
- `Baseline.kt` deliberately supplies no new reference constants. New 0.8.0 records carry raw throughput only (`TB-5.0-CALIBRATION`); the previous TB-4.1 references are not applied to the changed ten-workload suite. Historical records keep stored normalized values.
- `app/build.gradle.kts` is set to versionCode 17 / versionName 0.8.0. Application ID and memory suite code paths are retained.

## Not completed — Android/device validation still required

- No Android Gradle build or APK packaging was performed in this container because Android SDK/NDK components are not installed.
- No Android ARM64/ARMv7/x86_64 cross-build or installation on a handset was performed.
- No Exynos Galaxy S8 or Nokia 8 throughput, frequency, temperature, thermal-throttling or hotplug results have been measured here. Host raw rates are not device calibration data.
- The ten new workload metrics need device-side review for runtime, thermal behaviour, stability and useful throughput spread. The FP32 LBM metric is lattice-cell updates/s, not a claimed peak GFLOP/s result. The finite-element/tensor kernels are FP64, and the network/compression tests measure event/input throughput rather than pure arithmetic rates.
- The 0.8.0 S8 single-core and multi-core reference values must be established from valid Exynos Galaxy S8 runs. Only after the supplied calibration evidence is reviewed should 0.8.1 embed the new baseline and geometric-mean score.

Host-native passing tests validate C++ compilation, workload execution on host Linux, host affinity semantics and native JNI result/progress contracts. They do not prove Android ABI compatibility, Android scheduler/cpuset behaviour, ARM code generation, handset workload balance, thermal stability or comparability with official SPEC results.

## 0.7.6 progress-reporting validation

- Native suite progress is an atomic counter in 0..5000 units, with 1000 units assigned to each of the five single-core workloads.
- The native worker updates that counter during its existing 20 ms placement-check slices across warm-up and measurement. It does not add benchmark work or change the timed windows.
- Kotlin polls the native counter from a separate short-lived thread while the synchronous JNI suite call is running. It maps the five-lane fractional progress into the combined benchmark's overall progress, so a combined run moves from the 50% multi-core boundary toward 100% during the single-core phase.
- The host-native regression checks monotonic live progress, observes updates beyond the halfway point, and requires the suite to finish at 5000/5000. It passed under GCC 14.2 and Clang 17.
- The full production native shared library also compiled under GCC and Clang with C++17, `-O3`, `-fPIC`, `-Wall -Wextra -Werror`; `nm` confirmed the new `BenchmarkNative_getSingleCoreSuiteProgress` JNI symbol is exported by both builds.
- `BenchmarkNative.kt` compiled independently with the available Kotlin compiler. Full `MainActivity.kt` / Gradle Android compilation and handset testing were not performed because no Android SDK is configured in this environment.

## 0.7.5 implementation validation

- Replaced five separate standard single-core JNI calls with one `runSingleCoreSuite` call. It creates one dedicated native worker, pins that worker once before public workload construction, and executes all five workloads serially on the same thread and CPU.
- The worker confirms the singleton affinity mask and selected execution CPU before measurement. During warm-up and timed work, each kernel runs in 20 ms slices; after each slice the worker verifies both `sched_getcpu()` and `sched_getaffinity()`. Any placement loss invalidates the current lane and prevents the remaining lanes from running on another core.
- Added cooperative cancellation through a native atomic flag. The worker checks it between slices; the host regression triggered cancellation during the first lane and verified the suite returned a cancelled result.
- The host harness deliberately narrowed the JNI caller's affinity mask to one CPU and selected another schedulable CPU for the suite. All five result lanes reported the selected CPU at measurement start/end and singleton effective masks at warm-up/measurement checkpoints. The JNI caller's original narrowed mask remained unchanged.
- Production `benchmark_engine.cpp` compiled as a host shared library with GCC 14.2 and Clang 17 using C++17, `-O3`, `-fno-exceptions`, `-Wall -Wextra -Werror`, JNI headers and host zlib. The full native smoke harness also compiled and passed with both compilers. It covered all five CPU kernels, one-worker single-core suite execution, cancellation, multi-core all-possible-CPU placement, simultaneous prebench, per-core profiling, memory execution, AES known-answer validation and sparse CPU-list parsing.
- The host suite regression used a 200 ms warm-up and 2,000 ms measured interval per single-core workload. It verifies host Linux affinity semantics, not Android vendor hotplug behaviour or Android cpuset dynamics.
- No Android Gradle/NDK APK build or handset test was possible in this container because Android SDK/NDK components are not installed. Nokia 8 and Exynos S8 testing remain essential to determine whether the vendor kernel keeps the selected CPU online throughout the entire suite.

## 0.7.0 implementation validation status

## 0.7.0 implementation validation status

- Implemented against the actual 0.6.3 source archive. Android UI changes, mode selection, CPU target selection, Developer override routing, settings/about/device information screens and Gradle release metadata were reviewed in source.
- The production native C++ source and `tests/native_workload_smoke.cpp` compiled with both GCC and Clang using `-Wall -Wextra -Werror`; both smoke harness runs passed. They exercised the existing CPU workloads, prebench, selected-core path, memory path, CPU inventory, AES known-answer test and CPU-list parser. The native engine was not changed in 0.7.0.
- A standalone Kotlin parser pass was attempted, but this container has no Android SDK `android.jar`, so Android framework symbols and generated `BuildConfig` cannot be resolved by that check. No Android Gradle/APK build was completed in this environment.
- No Android handset or emulator test was performed here. The 0.7.0 UI, EGL GPU query, vendor sysfs frequency visibility, standard automatic target and Developer override still require the device verification sequence in `TESTING.md`.

# 0.5.0 / 0.5.1 / 0.6.0 / 0.6.1 / 0.6.2 / 0.6.3 validation report

## 0.6.3 implementation validation

- The selected single-core path reads `/sys/devices/system/cpu/possible` and accepts a target from that set even when it is absent from the transient online/runnable snapshot.
- It creates exactly one native worker for the selected target, runs an untimed activation workload while retrying affinity every 50 ms for up to 2,500 ms, and confirms that the effective affinity mask is a singleton containing the requested CPU.
- The measured workload instance is created after successful pinning. Placement is checked after warm-up, at measurement start and at measurement end. Failed activation returns `selected_cpu_activation_failed` and cannot produce a valid score.
- The host regression narrows the calling thread to CPU 0 and then runs a selected-core benchmark on another schedulable CPU. The worker successfully pins to the selected CPU, and the caller's affinity mask remains unchanged.
- `tests/native_workload_smoke.cpp` compiled and passed with GCC and Clang using `-Wall -Wextra -Werror`. A Clang UndefinedBehaviorSanitizer build and execution also passed. The smoke harness includes all five public CPU workloads, multi-core placement, prebench, selected-core placement, memory workload, AES known-answer validation and sparse CPU-list parsing.
- The Android Gradle/NDK build and Nokia 8 hotplug behaviour remain device validation requirements; no Android SDK/NDK or handset is available in this environment.
- Multi-core execution, the simultaneous prebench, per-core classifier, workload kernels, S8 scoring references, cooldown and memory implementation were not changed.

## 0.6.2 implementation validation

- Multi-core CPU workload selection now uses `/sys/devices/system/cpu/possible`, with exactly one worker per parsed possible CPU ID; the Kotlin `requestedThreads` hint cannot reduce the native multi-core worker count. A host regression deliberately supplied a thread hint of 1 and verified all 5 possible CPUs were still targeted.
- Every worker starts together, runs the actual selected public workload during an activation window of up to 2,500 ms, and retries affinity to its assigned CPU every 50 ms.
- Warm-up and measurement are released only after the entire possible-CPU set is successfully pinned. Failure to activate any target produces an invalid result with the target CPU list, rather than a partial-core score.
- An explicit regression confirmed single-core execution still creates exactly one worker pinned to the selected CPU. The memory JNI regression confirmed its existing two-worker runnable-CPU path is unchanged.
- GCC and Clang compiled the production native engine as host shared libraries with C++17, `-O3`, `-fno-exceptions`, `-Wall -Wextra -Werror`. Both full JNI smoke-test executables passed all five CPU workloads, all-possible-CPU worker placement checks, the single-core regression, memory workload execution, core profiling, AES known-answer validation and sparse CPU-list parsing.
- The full native smoke suite also passed under UndefinedBehaviorSanitizer with recovery disabled. The Kotlin edits passed compiler parsing with no syntax diagnostics, but a full Kotlin/Gradle compile was not possible because this environment has no Android SDK/NDK and no Android app classpath.
- The Android ARM build and Nokia 8 hotplug behaviour remain device checks. Confirm that the 8-entry `possible` list creates eight multi-core workers, that CPUs 6 and 7 become pinnable under the 2,500 ms activation load, and that all eight appear in the warm-up and timed-measurement CPU arrays. The run must be invalid if any possible CPU remains unavailable.

## 0.6.1 implementation validation

- Added a native simultaneous prebench regression to the production-source host harness. It supplies two schedulable CPU IDs and verifies that the prebench creates one worker per supplied CPU, preserves each worker's target CPU placement at measurement start/end, and returns independent positive compiler/IR, AES and SGEMM throughput values.
- GCC and Clang compiled the production native engine with `-Wall -Wextra -Werror`; both builds completed without warnings. The full GCC native workload/JNI regression harness passed, including the expanded-affinity regression from 0.6.0, all five CPU workloads, the existing independent per-core profile, memory workload execution, AES known-answer validation and sparse CPU-list parsing.
- The simultaneous test uses a host test list of two currently schedulable CPUs and a shortened 500 ms activation window. It verifies that both targets receive separate workers and separate successful workload measurements. It does not simulate an offline CPU becoming online.
- The complete native smoke harness also passed under UndefinedBehaviorSanitizer with recovery disabled.
- The Android ARM build and Nokia 8 hotplug behaviour remain device checks. Confirm that the 8-entry `possible` list creates eight prebench workers, that CPUs 6 and 7 become online/pinnable under the 2,500 ms activation load, and that each is individually measured before assigning its topology tier. A CPU still excluded by the app's cpuset must remain unprofiled rather than receive a fabricated score.
- The host harness does not validate Android's `core_ctl` response, Android cgroup policy, thermal behaviour or actual Exynos/Snapdragon measurements.

Validation performed in the available Linux development container. The native tests use the host x86-64 CPU and host JNI headers; they are not an Android ARM build or a handset test.

## Completed checks

### Native production compilation

- Compiled `benchmark_engine.cpp` as a host shared library using GCC, host zlib, pthreads and OpenJDK 21 JNI headers.
- GCC 14.2 host build flags: `-std=c++17 -O3 -ffp-contract=fast -fno-exceptions -fPIC -Wall -Wextra -pthread -shared`.
- Also compiled the production shared-library source with Clang 17 using the equivalent C++17, optimisation, no-exception and warning flags.
- Both production host builds completed with no warnings or errors.

### Host-native regression harness

- Compiled `tests/native_workload_smoke.cpp` against the production `benchmark_engine.cpp` source with `-Wall -Wextra`; compilation completed with no warnings or errors.
- Executed all five production CPU suite workload paths. Each returned nonzero completed work:
  - Video encoding
  - Min-cost route optimisation
  - AES-256 CTR software
  - Ray tracing
  - Molecular dynamics
- AES-256 block encryption passed the FIPS-197 known-answer test:
  - Key: `000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f`
  - Plaintext: `00112233445566778899aabbccddeeff`
  - Expected ciphertext: `8ea2b7ca516745bfeafc49904b496089`
- The separate classifier compiler/IR parser and lowering smoke test returned a nonzero result.
- Sparse CPU-list parsing preserved the IDs in `0-3,8,10-11`.

### JNI and affinity checks on host

- Host-side JNI harness invoked production entry points for CPU inventory, memory information, per-core profiling, CPU suite execution and memory execution. It provides a minimal host `JNIEnv` implementation for `NewStringUTF`; it does not run inside ART or a real JVM.
- Core profiler returned positive compiler/AES/SGEMM rates, remained on the requested CPU, restored affinity and left the JNI caller's affinity mask unchanged.
- Core profile thread CPU time was approximately 99.9% of measured wall time in the final smoke runs (validity threshold: 85%).
- CPU and memory multi-worker JNI tests matched the expected host CPU IDs at worker start and end.
- All five public workload IDs were each exercised through the JNI runner with `warmupMs=2000` and `measuredDurationMs=2000`. Each call reported `ok=true`, positive throughput, correct warm-up/start/end CPU placement, a measured interval of at least 1.99 seconds and total call wall time of at least 3.99 seconds.
- Memory JNI smoke returned positive throughput and correct worker placement. The host test uses a small working set and is only an execution/affinity check.
- The full host-native smoke harness also passed with UndefinedBehaviorSanitizer enabled and `halt_on_error=1`. AddressSanitizer could not reserve its shadow address range under the container's 4 GiB virtual-memory limit, so no ASan result is claimed.

### Device-facing source integration

- Kotlin JNI declaration and the native entry point both use the updated five-argument CPU runner: workload, worker count, warm-up duration, measurement duration and target CPU.
- TB-4 reference storage uses a separate preference namespace and five-sample per-workload median calibration; it does not load TB-3 data.
- The public CPU workload names and raw throughput formatters were updated while the history parser retains 0.4.0 and earlier workload labels.
- Core classifier code remains in a separate `CoreProfileWorkload` implementation, independent of the public CPU suite IDs.

## Not completed — requires an Android development environment or device

- No Android Gradle build or APK packaging was performed in this container.
- No Android NDK cross-build was performed for ARM64, ARMv7 or x86_64.
- No install or runtime test was performed on the Exynos Galaxy S8 or Snapdragon 835 Nokia 8 from this environment.
- Core classification, Android affinity behaviour, real DVFS ramp-up, per-core busy behaviour, thermal throttling and device benchmark throughput still require handset validation.
- Kotlin was not compiled against the Android SDK here. The Android SDK/platform `android.jar` and full Gradle environment are not installed.
- Memory results have not been recalibrated; the native host memory test is not a device performance baseline.

The host tests validate native compilation, the five workload code paths, AES-256 correctness, JNI JSON contracts, host affinity handling and basic execution timing. They do not prove Android ABI compatibility, ARM code generation, Android runtime correctness, handset performance, long-run thermal stability or comparability with official SPEC scores.


## 0.5.1 changes and limits

- The fixed TB-4.1 reference is source-defined per workload and returns the same constants on every device. The result-screen calibration action and phone-model gate have been removed.
- The reference constants are reconstructed from rounded screenshot values. They reproduce the displayed S8 multi-core subtest points (504 / 507 / 587 / 511 / 538) and aggregate (528.513 → 529), but are not the unavailable original full-precision five-run medians.
- The app label, in-app title and launcher resources are now Insomniac. Application ID remains unchanged to preserve upgrade compatibility and on-device history.
- Internal Android version metadata is versionCode 9 / versionName 0.5.1; the app's home screen does not display the version number.
- This environment has no Android SDK, Android NDK or Gradle installation, so APK assembly and on-device installation cannot be claimed here. The Windows build helper remains the supported APK build route.

## 0.6.0 implementation validation

The 0.6.0 source changes were recompiled and exercised after the affinity-expansion implementation and its regression test were added.

### Native build and runtime checks

- GCC 14.2 compiled the updated production `benchmark_engine.cpp` as a host shared library with C++17, optimisation, `-fno-exceptions`, pthreads and `-Wall -Wextra`; no compiler warnings or errors were emitted.
- Clang 17 independently compiled the same updated production source as a host shared library with the equivalent warning and optimisation settings; no compiler warnings or errors were emitted.
- The updated `tests/native_workload_smoke.cpp` harness compiled cleanly with GCC and ran successfully.
- A temporary `kotlinc` smoke harness was generated from the production `median`, `splitCpuGroups` and `classifyCpus` method bodies. It passed the exact 100/150/200 → LITTLE/BIG/PRIME example, a two-tier LITTLE/BIG case and the guard that merges four candidate groups down to three. This is an isolated classifier compile, not a full Android/Kotlin app build.
- The same native smoke harness also passed when built with UndefinedBehaviorSanitizer (`-fsanitize=undefined`, `halt_on_error=1`).
- The new expanded-affinity regression deliberately narrows the calling thread to one CPU while the effective task cpuset allows more. The disposable-thread probe recovered the full original schedulable set, and the test verified that the caller's narrowed affinity mask was left unchanged.
- CPU inventory, memory information, all five CPU workload paths, per-core profile placement/restoration, 2-second warm-up plus 2-second measured worker execution, multi-worker CPU placement, memory worker placement, AES-256 known-answer validation, compiler-pipeline parsing and sparse CPU-list parsing all passed.

### Android/device checks still required

- The environment has no Android SDK, Android NDK or Gradle installation. The Android app's Kotlin sources and Android ARM native binaries were therefore not built here; only the updated C++ engine was compiled for the host x86-64 architecture.
- No Android runtime test was possible. In particular, the expanded-affinity mechanism must be verified on the Nokia 8 with its stock hotplug policy, where CPUs 6 and 7 previously appeared online but restricted. The expected result is that every CPU admitted by the app's effective cpuset is profiled and used; a CPU still excluded by that cpuset must remain SYSTEM RESTRICTED.
- Verify the measured four-second inter-test rests on a handset, including the multi-core/single-core phase boundary. There is no cooldown after the final CPU workload, and the memory suite's one-second cooldown policy has not been changed.
- Validate LITTLE/BIG/PRIME classification on a real three-tier processor. The synthetic expected example is ascending profile centers 100, 150 and 200 → LITTLE, BIG and PRIME. Two-tier processors should remain LITTLE/BIG.
- The 0.5.1 TB-4.1 score reference, all five public CPU workload kernels, memory algorithms, app ID and history format were not intentionally changed by 0.6.0.

Host-native passing tests do not establish Android cgroup behaviour, actual Nokia hotplug recovery, ARM code generation, thermal behaviour or handset benchmark validity. Those remain explicit release-device checks.
