# Changelog

## 0.9.7-alpha.6 — Score Builder queue, desktop result files

- Score Builder: Run all 20 (single core, then multi core), Run all single, Run all multi, with the rest period between queued runs and a Stop button. Runs stay on the Score Builder screen, so the list no longer jumps to the top.
- Windows and Linux GUIs: Save results writes a readable report (throughput like 3.22 G pixels/s) and, after a complete run, the .insomniac.json result file for @ins0_mniacbot. New Send to Telegram button opens the bot and shows the file.

## 0.9.7-alpha.5 — Send to Telegram

- "Send to Telegram" on CPU, GPU, memory and Score Builder results: hands the result file to Telegram (only Telegram apps, forks included). The first tap opens the @ins0_mniacbot chat so it can be started; Telegram cannot preselect a chat, so you pick the bot from the list. "Share result file" stays for everything else.

## 0.9.7-alpha.4 — memory and Score Builder results

- Memory results: "Share result file" on the memory results screen. The file holds every measurement of the run (cache sweep, STREAM kernels, latency points); the bot checks it and the results site lists it on the Memory board (ranked by STREAM TRIAD, full charts on the result page). The CLI writes the same file with `insomniac memory --result <file>`.
- Score Builder results: "Share optimized result file". Listed on their own Optimized board, never mixed with single runs.
- Samsung phones add their colour code to result files (from the product code), so the results site can show the official photo in the right colour.
- The scoring scale is shown as TB-9.5 everywhere (stored identifier unchanged).

## 0.9.7-alpha.3 — OpenGL ES 3.0 / OpenGL 3.3

- Third GPU API, selectable everywhere: OpenGL ES 3.0 on Android, OpenGL 3.3 core on desktops, for GPUs and drivers without ES 3.1 / GL 4.3 (Galaxy S4/S5, Note 3, Nexus 5, older PCs). Same shader sources; the scene's bloom and sun shafts run as fragment passes generated from the compute shaders (frame 300 matches Vulkan, PSNR 50 dB). The compute test needs compute shaders and is reported as not supported; the GPU score of the other five tests carries its own score version `GPU-0.2-GL3`.
- Float render targets are detected by trying them, not only by extension strings (some ES 3.0 drivers support them unadvertised). Without packed-float support the scene renders in RGBA16F, as on Vulkan.
- Android picks the first API that works when none was chosen (Vulkan, OpenGL ES, OpenGL ES 3.0).

## 0.9.7-alpha.2 — result files, Android 5.0+

- Android now runs from Android 5.0 (API 21) instead of 7.0. Vulkan exists from Android 7, so older phones run the GPU suite on OpenGL ES 3.1 (the default there). Arrow glyphs that Android 5 fonts lack are now vector icons.
- "Share result file" on CPU and GPU results: a readable `*.insomniac.json` for the Insomniac Telegram bot, with the engine proof of its exact payload and, from Android 7, a hardware key attestation (official app, key in TEE/StrongBox; unlocked bootloaders work and are tagged). See docs/RESULT_FORMAT.md. The CLI writes the same file with `--result <file>`.
- The GPU results screen uses the same score cards as the CPU results.
- Results the bot accepts are published at https://jeykul.github.io/insomniac-results/.

## GPU benchmark: selectable OpenGL backend

- New OpenGL backend for the GPU benchmark: OpenGL ES 3.1 on Android, OpenGL 4.3 core on Windows and Linux (Linux falls back to ES 3.1 when there is no desktop GL). It runs the same six tests as Vulkan: geometry, texture & fill, shader math, compute, bandwidth and the Sakura scene.
- Same workloads on both APIs. Test definitions, sizes, the batching and timing loop, scene animation, camera, the texture pack and the S24 Ultra references moved into `gpu/src/gpu_shared.hpp`, which both backends use. OpenGL shaders are generated from the Vulkan GLSL sources by `tools/compile_shaders_gl.py`; every output is validated with glslangValidator. The Vulkan SPIR-V is byte-identical to before.
- Render targets keep Vulkan's memory layout. Depth is remapped in the generated vertex shaders, and the front-face convention is matched with `glFrontFace(GL_CW)`. Frame 300 rendered by both APIs on the same GPU differs by noise only (PSNR 50 dB).
- Both APIs are scored against the same Vulkan reference, so scores compare directly. Measured on a Radeon RX 6700 XT (Mesa), GL is within 2% of Vulkan on every test. On a Galaxy S24 Ultra (Adreno 750), GL matches Vulkan on every test except geometry, where the Adreno GL driver reaches about half the Vulkan triangle rate.
- Selectable everywhere: a "Graphics API" choice in the app's GPU section (remembered; Watch mode uses it too), Vulkan and OpenGL entries in the Windows and Linux GUIs' GPU list, and `--api vulkan|opengl` in the CLI. C API: `ins_gpu_set_api`, `ins_gpu_get_api`, `ins_gpu_api_name`.
- Nothing links against a GL library: EGL, GLES, libGL and opengl32.dll are opened at run time, so the binaries start on systems without OpenGL. The Windows exes only gain GDI32 imports, which are on the Windows 7 allowlist.

## 0.9.7 on the shared engine — upstream 0.9.3b–0.9.7 merged into core/

Upstream Insomniac-Android 0.9.7 (0.9.3b, 0.9.5, 0.9.5b, 0.9.5c, 0.9.7) merged
into the cross-platform layout. Android, the desktop CLI and the Windows GUI run
the same engine and score the same way.

- Engine (`core/`): all upstream workload changes (bundled zlib with `Z_PREFIX`,
  allocation-free route planning, batched network clock, per-thread checksum
  sinks, T-table software AES, hardware AES-256 CTR via ARMv8 Crypto Extensions
  or AES-NI). AES detection works on Linux/Android (HWCAP), Windows
  (`IsProcessorFeaturePresent` / CPUID) and Apple Silicon.
- Scoring: `TB-9.5-NOKIA8-SD835` references and the 0.9.5b section-weighted
  overall score (Integer 48%, FP 48%, Crypto 4%) in the C API
  (`ins_aggregate_score`), used by the CLI and the Windows GUI.
- Hotplug, a combination of both implementations: upstream's placement model
  (single-core lanes verified in 20 ms slices with re-pinning, cpuset-restricted
  CPUs detected within 300 ms, light integer-spin wake load ramped one helper at
  a time, multi-core runs on the pinned subset and re-pins moved workers) plus
  this repo's adaptive multi-core activation window (ends immediately when every
  CPU is pinned; otherwise waits at least 4 s, stops 1 s after the last CPU came
  online, at most 8 s) and wake helpers widened to every online CPU.
- Memory: cache sweep from 4 KiB per array with private arrays per worker,
  batched STREAM clock reads, and the new pointer-chase latency sweep
  (`ins_run_latency_point`), on every platform.
- Android: upstream 0.9.7 app (leaderboard, Compare, keep-screen-on during the
  prebench, placement diagnostics) plus this repo's dimming during runs. New
  launcher icon: vector adaptive icon with a monochrome layer for Android 13+
  themed icons; red on near-black when unthemed (`artwork/insomniac-icon.svg`).
- Tests: `hotplug_sim.sh` now also simulates sysfs online state and cpuset
  restriction; the root-only real-kernel simulator lives in
  `tools/hotplug_vm_sim.cpp`.
- versionCode 24 / versionName 0.9.7 for local builds (CI derives both from the tag).

## 0.9.7 — local leaderboard and Compare

- The CPU results screen has three tabs: Results (unchanged), Single Core and Multi Core. The Single Core and Multi Core tabs show a bar chart of reference devices (overall score only), sorted from lowest to highest, with the SoC in a small line under each name, and your run pinned on top and highlighted whatever its score.
- Tap a bar to expand it: it shows the four category scores (Integer, FP, Crypto, Media) and, on reference devices, a Compare button.
- Compare opens its own screen: overall score and each category, your device against the chosen device for the tab's mode, with the difference in percent (+25% = your score is 1.25x theirs), green for an advantage and red for a disadvantage. Back returns to the leaderboard tab.
- Reference devices live in the bundled assets/leaderboard.json (works offline): Galaxy S3 (Exynos 4412), S5 (Snapdragon 801 MSM8974AC), Honor 9 Lite (Kirin 659), S6 Edge+ (Exynos 7420), Tab A7 2020 (Snapdragon 662), S7 Edge (Exynos 8890), Nokia 8 (Snapdragon 835), S8 (Exynos 8895), Note 9 (Exynos 9810), all at stock frequencies on 0.9.5c (scale TB-9.5).
- Runs scored on an older scale, or lanes without a complete score, are shown with the leaderboard but not placed on it. The tabs also appear on saved CPU runs in Benchmark history.
- Score Builder and developer single-core override screens are unchanged (no leaderboard tabs there).
- versionCode 24 / versionName 0.9.7.

## 0.9.5c — faster portable AES fallback

- The software AES used on CPUs without AES instructions (ARMv7 such as Krait, Cortex-A7/A9/A15, ARMv8 cores without Crypto Extensions, 32-bit x86) is now a 32-bit T-table implementation (four 1 KiB tables built once at start-up) instead of byte-by-byte S-box and MixColumns. Plain 32-bit loads, shifts and XORs only: no NEON, works on every ARMv7 core.
- Verified: FIPS-197 AES-256 known-answer vector, byte-identical CTR output against the previous implementation (5 counter bases, 64 KiB), on x86-64, ARMv7 and ARM64 (qemu). About 7x faster in the same harness (x86-64 37 -> 248 MB/s; qemu ARMv7 8.8 -> 72, ARM64 10.7 -> 75 MB/s).
- ARMv8 Crypto Extensions and AES-NI devices are unaffected (same code path). The implementation label for fallback devices reads "Software (T-table)".
- Scores below 10 now show one decimal (for example 3.4) instead of rounding to 0, 1 or 2. Stored values were never rounded.
- AES scores from no-crypto devices on 0.9.5 / 0.9.5b are not comparable with 0.9.5c; the TB-9.5 baseline, workload formula and section weights are unchanged.
- versionCode 23 / versionName 0.9.5c.

## 0.9.5b — section-weighted overall score

- Overall Single-Core and Multi-Core scores are a weighted geometric mean of three sections: Integer 48% (video encoding, route planning, network simulation, compression), Floating Point 48% (ray tracing, molecular dynamics, LBM, tensor, FEM) and Crypto 4% (AES-256 CTR). Each section is the plain geometric mean of its workloads. Video counts as integer: its kernel is integer SAD motion search and quantisation (SPEC CPU2017 also files x264 under Integer).
- Replaces the flat AES-5% weighting of the first 0.9.5 build. A CPU without AES instructions (about 40x slower AES) loses about 14% overall instead of about 31% with ten equal weights.
- Nokia 8 reference: Multi-Core 800 (every workload 800), Single-Core about 192.
- Workload scores, the TB-9.5 references and the on-screen category lanes are unchanged. Runs saved before 0.9.5 keep their equal-weight overall score. Score Builder untouched.
- versionCode 22 / versionName 0.9.5b.

## 0.9.5 — Nokia 8 re-baseline (TB-9.5)

- New baseline `TB-9.5-NOKIA8-SD835`: each workload's reference is the Nokia 8 Multi-Core throughput measured with 0.9.3b (hardware AES 10,573 MB/s, network 22.68 M events/s, route 17,796 solves/s, and so on). The Nokia 8 now scores exactly 800 on every Multi-Core workload and overall; its Single-Core aggregate computes to about 198 (194 with equal weights).
- AES-256 CTR is normalised like every other workload: 10,573 MB/s Multi-Core = 800. CPUs without AES instructions get a low crypto score.
- Workload formula unchanged (800 x throughput / reference).
- Overall Single-Core and Multi-Core scores are now a weighted geometric mean: AES counts 5%, the other nine workloads 95% split equally (10.56% each), after Geekbench 5's 5% crypto weight. A CPU without AES instructions (about 40x slower AES) loses about 17% of its overall score instead of about 31% with equal weights. Category scores stay unweighted, so the Crypto category still shows the full gap.
- Saved runs from older versions keep their stored scores and their equal-weight overall score (old scale, not comparable).
- 0.9.3b-r2 fix included: the startup prebench again ramps every core with the profile kernels for the full 2.5 s before measuring (core classification), while pinning offline cores still uses the minimal load.
- versionCode 21 / versionName 0.9.5.

## 0.9.3b — corrective engine release (hotplug, OS independence, crypto, memory)

Corrective fixes that work alongside the existing system. Scoring references
(Nokia 8 SD835, `TB-8.1-NOKIA8-SD835`), the scoring formula, the ten workload
kernels' algorithms, the Score Builder UI/flow/logic and Developer settings
are unchanged. Scores recalibrate only where a workload now measures the CPU
more faithfully (AES with crypto extensions, the bundled zlib, removed
per-event clock reads and per-iteration allocations).

**Hotplug and placement (mpdecision / msm_hotplug / core_ctl kernels)**
- Single-core target is chosen once from the startup prebench, while every
  CPU was activated and measured: strongest core, lowest CPU ID among cores
  of the same tier within 5%. It is no longer re-picked after the multi-core
  phase from whichever cores happen to be online, so an unplugged big core no
  longer silently moves the test to a LITTLE core. The main screen shows the
  target. Developer settings manual selection is unchanged. If no startup
  profile exists the 0.9.0 rule is used as a fallback.
- Pinning: an online CPU is pinned immediately with no load at all. Only an
  offline CPU gets activation load: the pinning thread runs the lightest busy
  loop (dependent integer multiplies, no SIMD/FP/memory traffic) between 10 ms
  pin retries, and one helper thread is added every 150 ms only while the CPU
  stays offline. Everything stops the moment the pin succeeds. No pin attempt
  is ever made from an idle thread.
- A CPU that is online but refused by the cpuset for 300 ms is reported as
  `restricted` instead of being retried until timeout.
- Single-core lanes are measured in 20 ms slices. A slice during which the
  kernel moved the thread (hot-unplug, cpuset change) is discarded, the core
  is re-pinned (woken if needed), re-warmed for 250 ms, and measurement
  continues until the full verified duration is collected. The inter-test
  cooldown is a plain sleep: no placement check, no abort. The suite fails a
  lane only if the core cannot be brought back within the wake budget.
- Multi-core targets every present CPU (`/sys/devices/system/cpu/present`;
  `possible` only as fallback), activates them in parallel and ends the
  activation as soon as all are pinned (usually a few ms instead of 0.9.0's
  fixed 2.5 s; 2.5 s remains the ceiling). If some CPUs cannot be brought
  online or are cpuset-restricted, the run proceeds on the pinned subset
  instead of failing the whole workload; the result screen says how many
  cores ran and which were unavailable/restricted. Workers that the kernel
  moves mid-run are re-pinned at the next 20 ms slice and their work still
  counts (`placementEvents` records how often).
- The startup prebench and the multi-core memory test use the same
  activation procedure (also with the light activation load).
- The screen is kept on (`FLAG_KEEP_SCREEN_ON`) during every benchmark run
  and the startup prebench, and released when nothing runs. Screen-off moved
  the app out of the top-app cpuset and voided runs. This also applies while
  a Score Builder measurement runs (no Score Builder code was changed).

**OS independence and workload fidelity**
- Workload 9 (compression) uses a bundled, unmodified zlib 1.3.1 built with
  the app (`Z_PREFIX`, hidden symbols) instead of the device's system libz,
  and reuses one deflate and one inflate stream with `deflateReset` /
  `inflateReset`. Output is byte-identical to `compress2` at the same level.
  `libz.so` is no longer a dependency of the native library.
- Workload 1 (route planning): the graph is flattened to CSR once and all
  solver buffers are preallocated and reused; no allocation per solve.
  Results are identical to 0.9.0 for every tested seed.
- Workload 8 (network): one clock read per 256-event batch instead of per
  event (a system call on kernels without a vDSO clock for the process).
- Workload 2 (AES-256 CTR): ARMv8 Cryptography Extensions (AESE/AESMC) on
  arm64 and on ARMv8 CPUs running the 32-bit build, AES-NI on x86-64, and the
  unchanged portable software AES elsewhere (ARMv7 Krait/Cortex-A15/A9, or
  ARMv8 parts without the crypto unit). Selected at run time from
  HWCAP/HWCAP2/CPUID. The pass is 64 KiB and the ciphertext is consumed with
  a 64-bit fold instead of a byte-serial FNV hash. The result row shows the
  implementation used.
- Per-thread checksum sinks: workers accumulate into a private sink and
  publish once at the end, instead of an atomic RMW on a shared global per
  iteration.

**Memory benchmark**
- Cache sweep starts at 4 KiB per array (12 KiB working set, inside any L1D)
  and doubles to 4 MiB per array (12 MiB). 0.9.0 started at 48 KiB.
- Multi-core cache sweep gives every worker its own arrays, so the per-core
  footprint matches the label (0.9.0 split one set of arrays between
  threads). Labels show the working set per core.
- New latency sweep: dependent random pointer chase, one load per 64-byte
  line in a single random cycle, 4 KiB to 256 MiB (1/8 of RAM on small
  devices) in 2^k and 1.5 x 2^k steps, best of three ~40 ms rounds per size.
  Runs on the selected CPU, or the startup single-core target in multi mode.
  Included in the full memory suite and selectable on its own.
- Large-array STREAM tests now batch passes so the clock is read at most
  every ~1 MiB of traffic. Memory records use engine tag `TB-6.3`.
- Byte sizes such as 1.5 MiB are no longer rounded to "2 MiB".

**Metadata**
- versionCode 20 / versionName 0.9.3b. minSdk 24 (Android 7.0) and
  targetSdk 28 are unchanged. Standard CPU records use `TB-9.3`, override
  records `TB-9.3-OVERRIDE`; Score Builder records keep their existing tag.
- New per-result fields: `tolerantPlacement`, `coresExpected`,
  `placementEvents`, `repins`, `discardedSlices`, `unavailableCpus`,
  `restrictedCpus`, `aesImplementation`, and `latencyNs` for memory. Older
  history records load with the previous validity rules.

## 0.9.0 — first beta / interface and feature overhaul

- Replaced the previous imperative screen presentation with a native Jetpack Compose and Material 3 UI. Added an Insomniac red/orange visual identity, light/dark themes, Android 12+ dynamic tonal surfaces and consistent Material-styled controls.
- Removed ordinary-screen affinity masks, pin-attempt diagnostics, execution CPU dumps and developer-oriented notes. Detailed device information remains available in Phone Info; experimental pinning controls remain in Developer settings.
- Rebuilt CPU results as expandable Single-Core and Multi-Core score panels, category aggregates and individual workload throughput rows. Added Integer, Floating Point, Crypto and Video / Media groupings.
- Added a persistent 0–10 second CPU subtest cooldown setting. The same setting applies between multi-core workloads, at the multi-to-single phase boundary, and between single-core workload lanes; memory-suite timing remains independent.
- Added experimental Developer → Score Builder. It collects the best valid individual result for each of ten single-core and ten multi-core workloads in arbitrary order, supports a 0–600 second rest delay, locks all single-core samples to one selected CPU, and persists collection progress.
- Score Builder results are tagged separately, carry the user-facing optimized-result disclaimer, and are not represented as a regular benchmark run. Re-opening an unchanged completed result does not append duplicate history; improved best measurements can create a new history record.
- Added Material 3 confirmation dialogs for destructive history and Score Builder actions.
- Credited JeyKul / StudyDroid in Settings → About app. The repository was used as an architectural and design reference; no StudyDroid source code was copied into Insomniac.
- Preserved application ID, the 0.8.1 Nokia 8 Snapdragon 835 calibration, all ten native CPU workload kernels, startup core profiling, JNI interfaces except the cooldown parameter required by the new setting, memory benchmark kernels, and existing history storage.
- Updated release metadata to versionCode 19 / versionName 0.9.0.
- Host-native GCC and Clang regression tests pass. Android Gradle/Compose compilation, APK packaging and physical-device validation remain pending in an Android SDK/NDK environment.

## 0.8.1 — Nokia 8 ten-workload calibration

- Added the Nokia 8 Snapdragon 835 ten-workload calibration using the user-provided three-run aggregate throughput values from 0.8.0. Reference values are the rounded throughput figures shown in the result screenshots.
- Each workload score is normalized against that same workload's Multi-Core reference throughput: `800 × measured throughput / reference throughput`. This makes the reference Multi-Core score 800 for each workload.
- Single-Core and Multi-Core overall scores are the geometric mean of all ten valid workload scores. The Nokia 8 reference Single-Core aggregate computes to approximately 203.85 points (displayed as 204); the Multi-Core aggregate is 800.
- Extended the active score aggregation and individual score labels from the original five workloads to all ten. No workload kernel, benchmark timing, cooldown, affinity, CPU profiling, memory benchmark, or package identity change is included.
- Updated release metadata to versionCode 18 / versionName 0.8.1 and the About/result copy to identify the Nokia 8 baseline.

## 0.8.0 — ten-workload CPU expansion / calibration release

- Expanded the public CPU suite from five to ten independent workload IDs, preserving IDs 0–4 and adding IDs 5–9: FP32 D3Q19 lattice-Boltzmann fluid simulation, coupled tensor-field evolution, sparse finite-element tomography/PCG, discrete-event network simulation and an in-memory high-compression DEFLATE round trip.
- New workload classes are original reduced kernels inspired by SPEC CPU2017 `519.lbm`, `507.cactuBSSN`, `510.parest`, `520.omnetpp` and the compression class of `557.xz`. The BSSN/Parest/OMNeT++ kernels are algorithmic analogues; ID 9 uses zlib DEFLATE rather than XZ/LZMA. No SPEC source or reference data is included and no official SPEC results are claimed.
- Added `BENCHMARKS.md` with the actual algorithms, working sets, timed units and output-validation behaviour for all ten tests.
- Disabled the old five-workload TB-4.1 normalisation for new runs. Version 0.8.0 records ten raw throughputs only; new S8 single-/multi-core references and the aggregate score are deferred to 0.8.1 calibration.
- Extended CPU result parsing, history name mapping, single-core suite iteration, progress tracking, labels and raw-throughput formatting for workload IDs 5–9. Single-core progress now covers 0–10,000 units.
- Fixed a discrete-event network retry-state bug found by a deterministic host stress case: retry events now retain their retry state while forwarding and cannot recursively branch. Event processing is sliced into 256-event batches so affinity/cancellation checks remain responsive. LBM solid-neighbour handling now applies local bounce-back during pull streaming.
- Preserved the separate startup core profiler, standard/Developer single-core pinning architecture, multi-core worker topology, memory benchmark algorithms and application ID. Bumped to versionCode 17 / versionName 0.8.0. Standard CPU records use `TB-8.0`; Developer override records use `TB-8.0-OVERRIDE`.
- Host validation: GCC 14.2 and Clang 17 production shared-library builds passed with C++17 and `-Wall -Wextra -Werror`; the expanded native smoke suite passed under both compilers, including all ten workload kernels, all ten single-core result lanes, monotonic 0–10,000 progress, affinity checks, cancellation, multi-core workers, prebench, memory and AES-256 known-answer validation. Android Gradle/NDK build and handset testing remain outstanding in this environment.

## 0.7.6

- Fixed the CPU benchmark progress display freezing at 50% during the multi-core to single-core transition. The single-core native suite now publishes atomic fractional progress while each workload's warm-up and measurement windows are running; the UI polls and maps that progress into the combined run's overall progress instead of waiting for the synchronous JNI suite call to return.
- The progress counter advances monotonically across the five single-core workloads, updates the current workload name and within-workload percentage, and reaches 100% after the five lanes return. Multi-core execution, automatic core selection, affinity behavior, single-core worker lifetime, workload kernels, timing windows, cooldowns, scoring, memory benchmarking and history format are unchanged.
- Added a host-native regression test that observes live progress during execution, verifies monotonic progression past the 50% boundary, and requires a final 5000/5000 progress state. Bumped to versionCode 16 / versionName 0.7.6. Standard CPU records use `TB-7.6`; Developer override records use `TB-7.6-OVERRIDE`.

## 0.7.5

- Reworked standard and Developer single-core execution into one native single-core suite call. The app creates one dedicated worker, obtains exclusive affinity before constructing any public workload, and keeps that same worker pinned for the complete five-workload suite. This removes five separate thread creations and five independent affinity negotiations from one single-core score.
- The worker confirms it is executing on the requested CPU after affinity is applied. During warm-up and measurement it runs the public kernels in 20 ms slices, checking `sched_getcpu()` and the effective `sched_getaffinity()` mask after each slice. If the CPU goes offline, the effective mask changes, or the worker moves, the current lane is invalidated and the suite stops; remaining lanes are marked not run rather than being measured on a fallback core.
- Affinity setup retries scheduler operations only; there is no benchmark load on an arbitrary CPU while waiting. The worker waits briefly for scheduler migration after a successful affinity call instead of treating an immediate pre-migration `sched_getcpu()` observation as proof that pinning failed. Pin attempts, errno, effective mask counts, observed CPU IDs and per-lane errors are retained in result details.
- Preserved cancellation: the native worker polls a cancellation flag between 20 ms workload slices, so the suite can stop promptly rather than making the user wait for all five tests to finish.
- Standard automatic single-core selection is refreshed after the multi-core phase-transition cooldown. It chooses the strongest profiled CPU that is online and permitted when the single-core suite actually begins. The single-core workloads run consecutively on that one CPU; the four-second multi-core inter-test cooldowns and multi-to-single phase-transition cooldown remain.
- The 2-second warm-up, 2-second measurement, all five workload kernels, S8 score references, multi-core all-possible-CPU worker model, startup prebench, CPU classification, memory benchmark, package ID and history compatibility are unchanged. Standard CPU records use `TB-7.5`; Developer override records use `TB-7.5-OVERRIDE`; memory records retain `TB-6.0`. Bumped to versionCode 15 / versionName 0.7.5.

## 0.7.0

- Removed the manual single-core CPU selector from the standard CPU home screen and removed the single-core-only mode. The only public modes are now `Single Core + Multi` and `Multi only`.
- Standard single-core execution automatically chooses the strongest currently runnable CPU with a valid per-core prebench performance index. The measured workload still requires exclusive affinity and exact start/end placement validation; an invalid lane is not scored.
- Added a Settings gear button to the top-left of the home screen and three sections: Developer, About and Phone Info.
- Added Developer → Single Core Benchmark Override. It uses the same five public single-core workloads and the existing explicit selected-CPU activation/affinity validation path, but is isolated from the standard benchmark flow. Override runs are marked `DEVELOPER_OVERRIDE` and use engine tag `TB-7.0-OVERRIDE` in history.
- Added About metadata for developer, app version/version code, build type/date, Android Gradle Plugin, Gradle, Kotlin, SDK levels, NDK, CMake and C++ standard. Build metadata is generated during Gradle configuration; NDK 27.0.12077973 is now pinned explicitly.
- Added Phone Info reporting for device/build identifiers, SoC/platform properties where exposed, per-core online/restricted state and cpufreq values where readable, GPU renderer/vendor/OpenGL information via EGL, and total/available RAM.
- The independent memory benchmark and its optional single-CPU selector are unchanged. Public CPU workload kernels, profile kernels, tier thresholds, score references, four-second cooldowns and multi-core possible-CPU worker model are unchanged. Standard CPU records use engine tag `TB-7.0`; developer override records use `TB-7.0-OVERRIDE`; memory records retain `TB-6.0`. Bumped to versionCode 14 / versionName 0.7.0.

## 0.6.3

- Single-core CPU workloads now validate the selected CPU against `/sys/devices/system/cpu/possible`, rather than the transient online/runnable set. The native runner creates exactly one dedicated worker for the selected ID.
- The selected-core worker runs an untimed activation workload while retrying affinity every 50 ms for up to 2,500 ms. It starts the normal warm-up and timed measurement only after the kernel accepts an exclusive single-CPU affinity mask and the worker is observed on the selected CPU.
- The CPU selector keeps all possible CPUs selectable, including CPUs currently offline or not pinnable at screen-open time. The native runner reports activation failure instead of returning an undefined-affinity result or scoring a worker that ran on another CPU.
- Multi-core CPU execution, simultaneous prebench and per-core classifier are unchanged. Public workload kernels, S8 scoring references, 2-second warm-up, 2-second measurement, four-second cooldown and memory benchmark are unchanged. CPU records use engine tag `TB-6.3`; memory records retain `TB-6.0`. Bumped to versionCode 13 / versionName 0.6.3.

## 0.6.2

- Changed only the public CPU multi-core worker selection and activation path: multi-core runs now read `/sys/devices/system/cpu/possible` and create exactly one native worker for every listed logical CPU, regardless of which CPUs were already online when the run started.
- All workers start together. Each worker repeatedly attempts to pin to its assigned CPU while continuing to execute the selected public CPU workload on an eligible CPU; the retry/activation window is capped at 2,500 ms. This gives the kernel/vendor hotplug policy a chance to online additional CPUs under the actual benchmark workload.
- Multi-core warm-up and timed measurement begin only after every possible-CPU worker has pinned successfully. If one or more possible CPUs remain unavailable, the run is marked invalid rather than silently reporting a partial-core score. The result records the exact target CPU list and worker count for diagnosis.
- Single-core execution, the simultaneous per-core prebench, Prime/Big/Little classification, all workload kernels, S8 scoring references, four-second CPU subtest cooldown, memory benchmark, UI flow and history format are otherwise unchanged. CPU records use engine tag `TB-6.2`; memory records retain `TB-6.0`. Bumped to versionCode 12 / versionName 0.6.2.

## 0.6.1

- Replaced sequential startup/refresh per-core profiling with a simultaneous all-possible-CPU prebench. The native engine reads `/sys/devices/system/cpu/possible` and creates one worker for every listed CPU ID.
- All workers enter a synchronized activation phase together. Workers initially unable to pin to their target CPU continue running the existing compiler/IR, AES and SGEMM profiler kernels while retrying affinity, allowing the kernel hotplug policy to online eligible CPUs under demand.
- After activation, every successfully pinned worker independently measures its own compiler/IR, AES and SGEMM throughput using the existing per-workload medians, CPU-time utilization check, exact CPU placement validation and affinity restoration.
- CPU inventory is refreshed after the simultaneous prebench so CPUs onlined during activation can be reflected in the topology and LITTLE / BIG / PRIME classification.
- No CPU-suite workload, score baseline, four-second inter-test cooldown, memory benchmark, history format or UI workflow was otherwise changed. Bumped to versionCode 11 / versionName 0.6.1.

## 0.6.0

- Added a mandatory 4,000 ms monotonic cooldown between every pair of CPU subtests, including the multi-core/single-core phase boundary. No delay is added after the final subtest. The separate memory-suite timing is unchanged.
- Changed measured per-core tier labels to LITTLE / BIG for two distinct performance groups, or LITTLE / BIG / PRIME when three groups are independently supported. PRIME is the highest measured group; it is not guessed from CPU names.
- Reworked CPU pin eligibility: the online CPU set is requested from a disposable native thread with `sched_setaffinity()` and the effective mask is read back with `sched_getaffinity()`, rather than treating the UI thread's inherited affinity mask as the full allowed CPU set. This can recover CPUs that are online and permitted by the app's cpuset but absent from the caller's current mask.
- Multi-core workloads independently enumerate online CPUs and repeat pin-eligibility checks before creating workers. Existing start/end placement validation remains in force.
- Offline CPUs and CPUs blocked by Android/Linux system policy remain visible but are not force-enabled. The app does not require root, write CPU sysfs nodes, or bypass cpusets.
- Bumped the app to versionCode 10 / versionName 0.6.0 and the measurement-engine tag to TB-6.0. Scoring baselines and CPU/memory workload kernels are unchanged.

## 0.5.1 — Insomniac identity and fixed S8 reference

- Renamed the installed application and launcher label to **Insomniac**; packaged the supplied red CPU/memory icon for legacy and adaptive Android launchers.
- Kept the application ID `dev.nightshot.throughputbench` so 0.5.1 upgrades 0.5.0 in place and retains existing SharedPreferences history and settings.
- Set internal Android version metadata to versionCode 9 / versionName 0.5.1. The version is not shown in the app's home UI.
- Replaced the temporary five-run calibration workflow with a fixed, built-in Exynos Galaxy S8 CPU 4 reference. No calibration device or calibration control is required on other phones.
- Preserved per-workload normalization and the geometric mean. The five individual S8 subtests are each 100 points; the displayed multi-core subtests are 504, 507, 587, 511 and 538 points, whose geometric mean is 528.513 and rounds to 529.
- Stored the new scoring generation as `TB-4.1`. Existing 0.5.0 saved scores remain intact in history; the native workload engine remains `TB-5.0` because its kernels and timing behavior are unchanged.
- The fixed reference constants are reconstructed from the rounded throughput and subtest-point values visible in the supplied screenshots. The original full-precision calibration samples were not included, so the fixed constants are best estimates rather than a claim to have recovered the hidden sample precision.

## 0.5.0 — SPEC-inspired CPU suite and new calibration generation

- Replaced all five public 0.4.0 CPU workloads with independent application-style kernels: x264-inspired integer video encoding, MCF-inspired min-cost-flow route optimisation, software AES-256 CTR, POV-Ray-inspired FP64 ray tracing and NAMD-inspired FP64 molecular dynamics.
- Documented the distinction between workload inspiration and actual SPEC CPU2017 programs. No SPEC source, dataset, validation or harness material is redistributed. AES-256 is supplemental because SPEC CPU2017 has no dedicated cryptography benchmark.
- Added a synchronised 2-second DVFS warm-up at the beginning of each CPU phase and a minimum 2-second measured interval for every public workload. Subsequent workloads in a phase run without an intentional cooldown.
- Kept the five-workload CPU suite separate from the memory suite and preserved raw throughput with workload-specific units.
- Added AES-256 key expansion/encryption and a FIPS-197 AES-256 known-answer regression test.
- Added the TB-4 calibration generation in a separate preferences namespace. Five valid Exynos Galaxy S8 CPU 4 single-core samples produce per-workload median reference values. The control disappears after calibration; 0.6.0 is intended to remove it after the reference screenshots have been reviewed.
- Preserved the frozen per-core classifier profiler (compiler/IR, AES, SGEMM), profile repetition/median logic, busy-ratio validation, affinity checks and SMALL/MEDIUM/BIG/UNIFORM/UNCLASSIFIED decisions. Its internal kernels are deliberately independent of the public CPU suite.
- Kept CPU inventory, hotplug visibility, single-choice CPU selection, start/end placement validation, memory tests and the existing history store.
- Preserved old 0.2.x–0.4.0 history records and legacy raw-throughput units; 0.4.0 TB-3 calibration is not reused for new TB-4 scores.
- Updated measurement-engine identifier to `TB-5.0`, score generation to `TB-4`, versionCode to 8 and versionName to 0.5.0.

## 0.4.0 — CPU workload and profiling overhaul

- Replaced integer arithmetic, FP32 arithmetic, FP64 arithmetic, SIMD arithmetic and the previous small matrix test with five distinct application-style kernels: synthetic compiler/IR pipeline, DEFLATE, software AES-128 CTR, SGEMM and HDR image processing.
- Added pinned compiler/AES/SGEMM per-core profiling, three timed samples per kernel, median throughput, per-thread CPU-time utilization and strict start/end affinity checks.
- Added measured SMALL / MEDIUM / BIG classification with UNIFORM / UNCLASSIFIED fallbacks.
- Retained separate CPU and memory suites, topology-aware inventory, history and raw throughput display.
- Added TB-3 calibration based on five valid S8 CPU 4 single-core runs.

## 0.3.1

- CPU topology inventory and affinity validation improvements.
- Per-core profile and SMALL/MEDIUM/BIG/UNIFORM performance-tier inference.
- Single-choice core selection and start/end worker placement records.

## 0.3.0

- Split CPU throughput and memory hierarchy/bandwidth into separate suites.
- Added the cache working-set sweep and STREAM-style large-array tests.
- Added TB-2 score cards and history support.
