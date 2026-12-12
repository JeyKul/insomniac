# Changelog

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
