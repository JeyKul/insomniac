# Insomniac 0.9.3b Beta — device verification plan

## 0.9.3b acceptance (corrective release)

Install a build signed with the same key as the installed app using `adb install -r` to keep history. Confirm version 0.9.3b and version code 20.

1. **Startup target:** after the startup profile finishes, the CPU home screen shows "Single-core target: CPU N · TIER". On the Nokia 8 this should be a big core (lowest ID of the big cluster). On a device with a prime core it should be the prime core.
2. **Hotplug device (mpdecision/msm_hotplug):** with hotplug enabled, run `Single Core + Multi Core` several times. The single-core lanes must run on the startup target even if it was offline when the phase started. No run may be voided by the cooldown between lanes. Multi-core should normally show all cores. If a core cannot be onlined, the results show "Multi-core ran on N of M CPUs" and still produce a score.
3. **Keep screen on:** start a CPU run and leave the phone untouched beyond the screen timeout. The screen must stay on until the results appear, then follow the normal timeout again. Repeat during the startup profile and a memory run.
4. **Crypto:** the AES-256 CTR row shows "ARMv8 Crypto Extensions" on ARMv8 devices with the crypto extensions (SD835, Exynos 8895/9810), and no suffix or "Software" on ARMv7 devices. Expect AES throughput to rise by well over an order of magnitude on ARMv8 CE devices, so their aggregates rise too.
5. **Compression/route/network:** confirm all three complete and validate. Changes against 0.9.0 come from the bundled zlib and from the removed allocations and per-event clock reads.
6. **Memory:** the cache sweep shows 11 rows from 12 KiB to 12 MiB per core. The latency sweep runs from 4 KiB to 256 MiB (less on devices with under 2 GiB RAM) and shows the L1/L2/L3/DRAM steps. Multi mode runs latency on the startup target.
7. **Score Builder and Developer override:** unchanged flows. Verify they still run, the override can still pick any CPU, and Score Builder results are stored as before.
8. **History:** 0.9.0 runs still open and score as before. New runs show the new rows.

# Insomniac 0.9.0 Beta — device verification plan (previous release)

The 0.9.0 source introduces a Compose/Material 3 presentation layer and new Score Builder workflow while preserving the ten native CPU workloads and 0.8.1 Nokia 8 calibration. Host-native tests do not replace the Android build or handset acceptance checks below.

## 0.9.0 beta acceptance

Build from the extracted project root in PowerShell:

```powershell
cd android; .\build-debug.ps1
```

Install over the existing application using `adb install -r`; do not uninstall, so the existing history and preferences remain available. Confirm application ID `dev.nightshot.throughputbench`, version 0.9.0 and version code 19.

1. **UI and navigation:** verify the new Material 3 layout on both a light-theme and dark-theme device setting. Check CPU/Memory tabs, Settings, About app, Phone Info, Developer settings and system Back navigation. Check a narrow phone layout and larger text scaling. The home and ordinary result screens must not show pin-attempt diagnostics, affinity masks, raw worker CPU lists, debug notes or developer-only text.
2. **About attribution:** open Settings → About app. Confirm it shows Insomniac, Nightshot, version 0.9.0 beta, and credits JeyKul / StudyDroid with a repository link. The acknowledgement must describe the implementation as independent rather than copied source.
3. **Developer build details:** open Settings → Developer settings → Build information. Confirm application ID, version code, build type/date, AGP, Gradle, Kotlin, Compose BOM, SDK levels, NDK, CMake and native C++ standard are populated.
4. **Normal CPU run:** run `Single Core + Multi Core` and `Multi Core only`. Confirm all ten workloads execute and valid results are saved. The Nokia 8 Snapdragon 835 Multi-Core reference should be near 800; Single-Core should be near 204, subject to normal frequency, temperature and run-to-run variation.
5. **Expandable results:** tap the orange Single-Core panel and red Multi-Core panel. Confirm each expands into Integer, Floating Point, Crypto and Video / Media category scores. Expand each category and verify the corresponding individual workloads, normalized score and raw throughput/unit. Single-Core appears above Multi-Core.
6. **Scoring integrity:** verify each workload uses its own Nokia 8 Multi-Core reference denominator and the overall/category aggregates use geometric means. Confirm the app ID, calibration file and raw throughput units remain unchanged from 0.8.1. Compare a second device using the same installed release.
7. **CPU cooldown setting:** open Settings and test 0, 1 and 10 seconds. Confirm the selected value persists after app restart and is applied between Multi-Core workload lanes, at the multi-to-single phase boundary, and between Single-Core workload lanes. Zero should remove these rest intervals. Confirm the Memory benchmark retains its own existing one-second timing and is not modified by the CPU setting.
8. **Score Builder selection:** open Settings → Developer settings → Score Builder. Select a possible CPU for Single-Core collection. Confirm that after the first valid Single-Core result, the chosen CPU is locked for the remaining Single-Core samples; the user must not be able to mix CPU cores in one optimized Single-Core aggregate. Multi-Core samples remain separate.
9. **Score Builder ordering and delay:** run a few workloads in a deliberately unusual order, then set the rest delay to zero and to a short non-zero value. Confirm workloads can be triggered individually in arbitrary order, progress is shown while a run executes, and the next run waits for the configured interval after the preceding completed measurement. Confirm delay setting and collected best results survive process restart.
10. **Score Builder best-of behavior:** repeat a workload. Confirm the stored value remains the higher valid throughput and invalid affinity results are rejected. The progress counter should count unique workload/mode combinations, out of 20.
11. **Score Builder result:** complete all 20 combinations. Confirm the generated screen displays the Insomniac badge, “Score Builder” label, and the exact disclaimer: “This test has been optimized by the user for peak performance. It should not be compared to the results of the regular benchmark.” Confirm it is tagged separately in history. Opening the same optimized result again must not create duplicate history entries; a materially improved best-result set may create a new entry.
12. **Score Builder reset:** verify “Clear collected results” clears the 20 collected samples and rest-period state but leaves saved benchmark history intact. “Build another optimized score” should start a fresh collection.
13. **Memory benchmark/history:** test full, cache-only and stream-only paths, CPU selection modes, result details, history opening, deleting one run and clearing history. Confirm memory timings and raw throughput remain separate from CPU scoring.
14. **Regression and device checks:** verify startup CPU profiling, automatic strongest-runnable CPU selection, Developer single-core override, cancellation, progress beyond the 50% transition, Phone Info and upgrade-in-place history preservation. Test at least the Nokia 8 Snapdragon 835 and one other Android device.

The 16 KB ELF page-size warning shown on some newer Android versions is not claimed as resolved by 0.9.0. It remains a required native-linker, APK-alignment and 16 KB runtime test gate for 1.0.0.
---

The host-native tests in `tests/native_workload_smoke.cpp` are regression checks, not a substitute for Android Gradle/NDK builds or handset testing. The 0.8.1 baseline uses the Nokia 8 Snapdragon 835 three-run aggregate supplied for 0.8.0. Keep power mode, battery state, ambient temperature and cooling conditions reasonably consistent when comparing devices.

## 0.8.1 installation and scoring verification

```powershell
cd android; .\build-debug.ps1
```

1. Extract the archive to a project folder such as `C:\Users\fanve\Desktop\Insomniac-0.8.1`, open that root in PowerShell, and run the build script. Install over the existing app with `adb install -r`; do not uninstall. Confirm application ID `dev.nightshot.throughputbench` and About version 0.8.1 / code 18.
2. On the Nokia 8, run `Multi only`. Confirm all ten subtests display normalized scores. The reference Multi-Core score is 800, and each individual Multi-Core workload reference is 800; a fresh run may differ slightly from the three-run reference due to DVFS, temperature and normal run-to-run variance.
3. Run `Single Core + Multi`. Confirm all ten single-core workloads have individual scores, the Multi-Core aggregate is close to 800, and the Single-Core aggregate is close to 204. The single-core target CPU and affinity validation must be visible and valid; note the actual CPU selected by the prebench rather than assuming a fixed CPU ID.
4. Check the individual workload details: both the normalized points and the original raw throughput with its unit should be visible. The ten workload IDs must remain in the same order and no score should be missing for IDs 5–9.
5. Open Benchmark History. Confirm the new 0.8.1 run carries score generation `TB-8.1-NOKIA8-SD835`. If a 0.8.0 raw-throughput run is already present, it may now be normalized against this baseline when viewed; previously stored historical normalized scores must remain unchanged.
6. Install the same build on another device and run the same modes. Compare each workload against the Nokia 8 reference through the shared score scale; the geometric-mean aggregate should summarize the ten ratios. Do not expect every workload to scale identically across SoCs.
7. Confirm no native workload, 2-second warm-up/measurement window, 4-second multi-core inter-test cooldown, single-core no-inter-lane-cooldown behavior, affinity validation, CPU selection, memory benchmark, or package identity changed in 0.8.1.

## Historical 0.8.0 installation and workload verification

The following 0.8.0 steps document the original raw-throughput validation build. They are retained for historical reference; the S8 calibration procedure below is obsolete and was superseded by the Nokia 8 baseline in 0.8.1.

```powershell
cd android; .\build-debug.ps1
```

1. Extract the archive to `C:\Users\fanve\Desktop\Insomniac-0.8.0`, open that project root in PowerShell, and run the build script below. Install the generated APK over the existing app with `adb install -r`; do not uninstall. Confirm application ID remains `dev.nightshot.throughputbench` and About reports version 0.8.0 / code 17.
2. Confirm CPU home still offers only `Single Core + Multi` and `Multi only`. The public list now contains ten workloads. Memory benchmarking, its CPU-selection modes and stored memory history must remain separate and unchanged.
3. Run `Multi only`. Confirm there are ten results, IDs 0–9, all with positive raw throughput and workload-appropriate units. The new IDs are FP32 lattice-fluid simulation, coupled tensor-field evolution, finite-element tomography solver, discrete-event network simulation and high-compression DEFLATE pipeline. Verify every possible-CPU worker is included in multi-core affinity validation.
4. Open each result accordion and check that raw rates and workload labels are not missing or interchanged. ID 5 must be labelled FP32 lattice-cell updates/s; ID 6 field-cell updates/s; ID 7 finite-element DOF-iterations/s; ID 8 network events/s; ID 9 MB/s of input processed by a compression/decompression/round-trip pipeline.
5. Run `Single Core + Multi`. Confirm ten multi-core and ten single-core result rows are returned. The single-core phase must use one worker pinned to the strongest currently runnable prebench core for all ten workloads. Check the target CPU ID and tier in the result screen; on the S8 it should be one of the high-performance Exynos 8895 cores, not a LITTLE core. Confirm each lane passes exclusive affinity validation.
6. Observe the progress bar. It should reach about 50% after the ten multi-core workloads, pause during the 4-second phase transition, then advance through all ten single-core workloads to 100%. The lane labels must include workloads 5–9, not stop at molecular dynamics.
7. Open Developer → Single Core Benchmark Override. It should expose the same ten-workload suite, use the requested CPU where pinning is permitted, and clearly invalidate the suite if placement is lost. This diagnostic is not the preferred S8 reference path; use standard automatic single-core results for calibration.
8. Confirm each app run uses a 2-second warm-up and 2-second measurement per workload. Multi-core workloads retain the 4-second cooldown between them; the combined run adds one phase-transition cooldown. The single-core ten-workload suite has no inter-lane cooldown. Expect a combined run to take roughly two minutes plus setup/UI overhead.
9. Confirm new CPU results say `0.8.0 calibration run`, display raw throughput, show no normalized points or aggregate score, and store score version `TB-5.0-CALIBRATION`. Old history entries must retain their historical score and workload labels.
10. Check Phone Info still displays the phone model, SoC, GPU, RAM and per-core frequencies when exposed by firmware. Confirm startup per-core profiling/classification still works and uses its unchanged internal compiler/IR, AES and SGEMM kernels.

## Historical 0.8.0 S8 calibration capture (superseded)

1. Use the Exynos Galaxy S8 / Exynos 8895. Record Android build, app version, battery level/state, power mode, ambient temperature and whether the device is actively cooled. Keep those conditions consistent for all samples.
2. Run the standard `Single Core + Multi` benchmark, not Developer override. Confirm all ten multi-core lanes and all ten single-core lanes pass affinity validation. Confirm the selected single-core CPU is in the S8's high-performance cluster (normally CPUs 4–7), and record the actual selected CPU ID from the results/history.
3. Expand the MULTI-CORE and SINGLE-CORE result sections and capture screenshots showing all ten raw throughputs and their units. Capture enough screenshots that each single- and multi-core workload is legible; do not crop out the mode, selected CPU or affinity-validity status.
4. Repeat the complete combined run for several samples (preferably five), allowing the device to return to a comparable thermal state between runs. Do not mix Developer override results, failed-affinity runs, other devices or runs from a different app version into the reference sample set.
5. Send the screenshots together with a note of the selected single-core CPU ID/tier and the run conditions. 0.8.1 will use the reviewed per-workload S8 reference throughput values and a geometric mean over all ten normalized subtests. The 0.8.0 version itself remains raw-throughput-only.
6. Do not use the old five-workload TB-4.1 values as denominators. They belong to a different workload generation and are intentionally disabled in 0.8.0.

## 0.8.0 host regression coverage

The native smoke harness should pass under GCC and Clang. It checks all ten workload IDs, one persistent single-core worker across ten lanes, singleton affinity masks, monotonic progress from 0 to 10,000 including the >5,000 transition, final completion, cancellation, multi-core worker placement, simultaneous prebench, per-core profiling, memory execution, AES-256 known-answer correctness and CPU-list parsing. The single-core suite's shortened host-test interval is not used by the app; the app passes 2,000 ms for both warm-up and measurement.

## 0.7.6 release verification
### 0.7.6 progress-bar regression

1. Start a `Single Core + Multi` CPU benchmark.
2. The progress bar should reach approximately 50% after the five multi-core workloads.
3. During the phase-transition cooldown it may remain at the same percentage; once the single-core suite begins, it must advance continuously through all five workload names instead of remaining at 50%.
4. Confirm the percentage passes 50%, continues toward 100%, and reaches 100% before the results screen appears.
5. Repeat with the Developer single-core override. Its progress should advance from 0% through the same five workloads.


1. Install 0.7.6 over 0.7.0 with `adb install -r`; do not uninstall. Confirm existing CPU/memory history remains intact and the package ID is still `dev.nightshot.throughputbench`.
2. Open CPU home. Confirm the only choices are `Single Core + Multi` and `Multi only`; there is no standard single-core selector and no single-core-only mode.
3. Run `Single Core + Multi`. Confirm the single-core phase refreshes CPU availability after the multi-core phase-transition cooldown, selects the strongest currently runnable profiled CPU, and uses one persistent native worker for all five single-core workloads. The worker must pin before constructing any workload, and its effective affinity mask must remain the singleton selected CPU. During warm-up and measurement, verify periodic CPU/mask checks; a hotplug/placement loss must invalidate the lane and stop the suite instead of allowing continued work on a fallback core. Verify CANCEL interrupts the suite between 20 ms slices.
4. Run `Multi only`; confirm all possible-CPU workers, target IDs and multi-core scoring behave as in 0.6.3.
5. Open the gear menu. Confirm Developer, About and Phone Info are present. Verify About's version is 0.7.6 / code 16 and that build date, build type and compilation kit fields are populated.
6. In Phone Info, compare model/board/SoC/CPU/GPU/RAM fields with Android settings and trusted device specifications. Verify current/min/max CPU frequencies where sysfs exposes cpufreq values; unavailable values must be labelled unavailable rather than fabricated.
7. In Developer, run the override on a currently online core and then on an offline/restricted possible CPU. Both must use one worker for the five-workload suite. The online case should score only if exclusive affinity is retained throughout; the unavailable case must report the pin/placement error and withhold points. The override must not execute a preliminary unpinned workload or claim to force the CPU online. Confirm history marks successful override records as `DEVELOPER_OVERRIDE`.
8. Confirm the memory suite, its all-accessible-CPU / one-selected-CPU modes, and its saved results remain unchanged.
9. Confirm the app upgrades in place and retains the newest-50 history behaviour, deletion and clear-all actions.

## 1. Upgrade and history preservation

1. Build 0.5.0 and install over the existing app with `adb install -r`; do not uninstall.
2. Confirm existing 0.2.x / 0.3.x / 0.4.0 history remains visible.
3. Open an old 0.4.0 result. Confirm its workload names, raw units and saved TB-3 subtest scores remain historical. It must not be renamed to any 0.5.0 workload.
4. Confirm new 0.5.0 CPU records carry measurement engine `TB-5.0` and score generation `TB-4`.
5. Confirm individual deletion, clear-all confirmation and newest-50 retention still work.

## 2. Startup per-core classifier regression

The public CPU benchmark suite was replaced, but the startup profiler must remain a separate frozen code path.

1. On the Exynos Galaxy S8, confirm all eight present CPU IDs are visible. The 0.4.0 results showed CPUs 0–3 around profile index 38–42 and CPUs 4–7 around 154–157. Re-run after 0.5.0 to confirm the same clear separation remains.
2. Observe per-core CPU use during startup. The app should profile one CPU at a time; the progress text identifies the active CPU.
3. A valid profile requires at least 85% measured thread CPU time relative to elapsed wall time.
4. Verify CPU 4's profile remains materially above CPU 0's in the independent compiler/IR, AES and SGEMM kernels. These are classifier probes, not current public score workloads.
5. On the Nokia 8, confirm CPU inventory distinguishes present, online and app-pinnable CPUs. Test a configuration where the UI thread's inherited affinity mask is narrower than the app's effective cpuset; all online CPUs admitted by the disposable-thread expanded affinity mask should profile successfully.
6. Confirm two measured groups map to LITTLE/BIG and three measured groups map to LITTLE/BIG/PRIME in ascending performance order. Example profile centers 100, 150 and 200 must classify LITTLE, BIG and PRIME. Ambiguous results remain UNCLASSIFIED; a homogeneous device may be UNIFORM.
7. Confirm genuinely offline CPUs remain visible but unprofiled after the prebench, and online-but-unpinnable CPUs are labelled SYSTEM RESTRICTED. The standard single-core target is automatically chosen from valid prebench profiles among currently runnable CPUs. The separate Developer override can attempt other possible CPUs but must not be expected to override the app's cpuset.
8. Confirm REFRESH CPU PROFILE picks up CPUs that change online state after the initial inventory read.
9. Confirm no continuous background CPU polling remains after startup.

## 3. CPU workload suite

Run the standard `Single Core + Multi` mode and `Multi only` mode. Separately test the Developer single-core override. The 0.5.0 workload list is:

- Video encoding — x264-inspired integer-pel motion estimation, block transform/quantisation and bit-cost accounting; reports MPix/s.
- Route optimisation — MCF-inspired min-cost-flow solves; reports solves/s.
- AES-256 CTR (software) — portable software AES-256 block encryption in counter mode; reports MB/s.
- Ray tracing — POV-Ray-inspired FP64 rendering kernel; reports MPix/s.
- Molecular dynamics — NAMD-inspired FP64 Lennard-Jones pair-force/integration kernel; reports million pair interactions/s.

These are independently implemented workload analogues, not the SPEC CPU2017 programs or official SPEC runs. AES-256 is supplemental because SPEC CPU2017 does not include a dedicated crypto workload.

For every result, check:
- Raw throughput is nonzero and the UI shows workload-appropriate units.
- The displayed values are rounded, while history retains full precision.
- Worker CPU IDs match the requested set at start and end.
- Standard single-core mode pins exactly one worker to the strongest currently runnable CPU with a valid prebench index. Developer override pins exactly one worker to the manually selected possible CPU.
- CPU multi-core mode uses one worker per possible CPU and reports all target IDs; the memory suite continues using its existing runnable-CPU worker set. The Developer override uses the single-worker direct-affinity attempt for its selected possible CPU.
- Each workload's 2-second warm-up is excluded from throughput; every measured interval is at least 2 seconds.
- Invalid affinity suppresses normalized scoring.
- The checksum/output consumption prevents dead-code elimination.

## 4. TB-4 S8 reference calibration (0.5.0 only — historical)

The 0.5.0 public suite is a new workload generation. It must not reuse 0.4.0 TB-3 baseline values.

1. On the Exynos Galaxy S8, choose single-core mode and CPU 4.
2. Run the complete five-workload CPU suite.
3. On the result screen, press `ADD S8 CPU 4 REFERENCE SAMPLE (0/5)`.
4. Repeat the CPU 4 single-core run and sample action until the counter reaches 5/5.
5. For 0.5.0 only: verify the app reports TB-4 reference calibrated and normalized points become visible. This temporary calibration workflow is removed in 0.5.1.
6. The stored reference is the per-workload median across the five raw-throughput samples.
7. This was the evidence-capture step for the 0.5.0 calibration. The supplied screenshots were subsequently used to construct the fixed 0.5.1 reference.

Keep the S8 in the same power mode and use consistent, reasonable cooldowns between full-suite runs. Do not mix CPU 0, multi-core results or another phone into the reference. If a run has invalid affinity, do not add it as a reference sample.

This temporary 0.5.0 calibration workflow is obsolete in 0.5.1. The fixed TB-4.1 reference is now embedded in the application.

## 5. Thermal and timing behaviour

- Every individual workload begins with a synchronised 2-second DVFS warm-up on every worker.
- Each workload then has a 2-second timed measurement.
- Every pair of successive CPU subtests is separated by at least 4,000 ms, including the multi-core/single-core phase boundary. Verify no cooldown follows the final subtest.
- The whole suite is still a sustained load. Record temperatures and external frequency/utilisation observations when diagnosing throttling.
- A temperature rise alone does not establish benchmark validity. Use raw throughput, observed worker placement, per-core utilisation, timing and frequency behaviour together.
- Watch for throughput degradation across later workloads or repeated full-suite runs; distinguish normal DVFS response from thermal throttling.

## 6. Memory suite regression

1. Confirm CPU and Memory remain separate and memory never contributes to CPU points.
2. Run the cache working-set TRIAD sizes: 16 KiB, 64 KiB, 256 KiB, 1 MiB and 4 MiB per array.
3. Run large-array COPY, SCALE, ADD and TRIAD.
4. Verify start/end worker placement checks still work.
5. Confirm memory reports logical bytes moved by the kernel, not measured physical DRAM-bus traffic.
6. Confirm memory values remain uncalibrated.

## 7. App and UI

- CPU home shows the compact five-workload summary, 2-second DVFS warm-up, 2-second measurement and 4-second inter-test cooldown note.
- The top-left gear opens Settings with Developer, About and Phone Info.
- CPU home exposes only `Single Core + Multi` and `Multi only`; it has no manual CPU selector or single-core-only mode.
- The standard single-core lane displays and uses the strongest currently runnable CPU with a valid startup prebench index.
- Developer → Single Core Benchmark Override lists possible CPUs, including offline or currently restricted IDs. It attempts exclusive pinning and invalidates the score when placement cannot be established.
- About reports developer/build metadata. Phone Info reports device/SoC/GPU/RAM data and per-core frequencies only when the operating system exposes them.
- CPU and Memory home screens remain separate.
- Phone Info reads frequency values only when the page is opened/refreshed; no continuous background polling is introduced.
- Historical run labels, units and normalized values remain tied to their original score generation.


## 0.5.1 fixed-baseline verification

1. Install the 0.5.1 APK over 0.5.0 with `adb install -r`; do not uninstall. Confirm the launcher label and icon show Insomniac.
2. Confirm CPU selection, profiling, CPU benchmarks, memory benchmarks and existing history/settings are retained.
3. Confirm no calibration button or five-sample calibration prompt is shown.
4. Confirm the baseline version in newly stored CPU records is `TB-4.1` and the measurement engine remains `TB-5.0`.
5. On the original S8, repeat CPU 4 single-core measurements and compare each workload against the fixed references. Small deviations from exactly 100 are expected because the screenshot-derived references use rounded published values.
6. On the same S8, repeat multi-core and confirm aggregate is close to 529 under matching thermal, power and governor conditions.
7. On other devices, verify scores are calculated for all five valid subtests without requiring a local calibration step.


## 0.6.1 release verification

1. Install 0.6.1 over 0.6.0 with `adb install -r`; confirm history and preferences remain intact.
2. Run the full CPU suite. Use timestamps or progress observations to verify at least 4.0 seconds between the end of one CPU subtest and the start of the next, including the transition from multi-core to single-core.
3. Verify that the cooldown is absent after the last CPU workload and that memory suite timing is unchanged.
4. On a device with three distinct core-performance classes, verify that the lowest, middle and highest groups are LITTLE, BIG and PRIME. On a two-class SoC, verify LITTLE and BIG only.
5. On a device with eight possible CPUs, verify that `/sys/devices/system/cpu/possible` lists eight IDs and the prebench reports eight workers. The workers must activate together, not run as a sequential per-core loop.
6. On the Nokia 8 with stock hotplug restored, observe whether CPUs 6 and 7 become online/pinnable during the 2,500 ms activation window. Confirm that each successful worker's compiler/IR, AES and SGEMM rates are individually measured and that the post-prebench inventory reflects the newly online CPUs.
7. Verify that CPUs that remain offline or excluded by the app's effective cpuset remain unprofiled, rather than receiving fabricated per-core results. The prebench must not write CPU sysfs files or require root.
8. Confirm multi-core benchmark execution, the four-second CPU subtest cooldown, memory timing, CPU workload raw throughputs, score baselines, single-core reference 100 and multi-core reference 529 remain unchanged.


## 0.6.2 multi-core CPU worker verification

1. Install 0.6.2 over 0.6.1 with `adb install -r`; confirm history and preferences remain intact.
2. Check `/sys/devices/system/cpu/possible` on the test phone. The native result's `targetCpus` array and `threadsUsed` must correspond to every listed possible CPU, not merely the online/runnable set visible before the run.
3. Run each of the five public CPU workloads in multi-core mode. Confirm one worker is created per possible CPU and every worker is pinned to its corresponding CPU before the shared warm-up starts.
4. On the Nokia 8 with stock hotplug restored, verify that CPU6 and CPU7 are activated during the workload's up-to-2,500 ms affinity retry window. Confirm the resulting `executionCpus`, `warmupCpusEnd` and `executionCpusEnd` arrays cover all eight CPU IDs.
5. The benchmark must not begin its timed measurement until all possible-CPU workers have pinned successfully. If any possible CPU remains unavailable, the result must be marked invalid rather than silently scored with fewer workers.
6. Confirm single-core runs still use only the selected CPU. Confirm the prebench, PRIME/BIG/LITTLE classification, 4-second inter-test cooldown, S8 baseline, workload kernels and memory benchmark are unchanged.
7. New CPU result records use engine identifier `TB-6.2`; existing records remain unchanged and new memory records continue using `TB-6.0`.


## 0.6.3 selected single-core activation verification

1. Install 0.6.3 over 0.6.2 with `adb install -r`; confirm history and preferences remain intact.
2. Open the CPU selector and verify all IDs in `/sys/devices/system/cpu/possible` remain selectable, including IDs marked OFFLINE or not currently pinnable.
3. Select a CPU that is online and confirm the run creates exactly one worker, reports `targetCpus: [selectedId]`, and reports that same ID in `warmupCpusEnd`, `executionCpus` and `executionCpusEnd`.
4. On the Nokia 8, select a possible CPU that hotplug may have offline at run start. Verify the single worker retries affinity during the 2,500 ms activation window and the benchmark proceeds only after the worker's effective affinity mask is exactly that CPU.
5. If activation fails, verify the run is invalid, no normalized score is stored, and the native result reports `selected_cpu_activation_failed` rather than an undefined/ambiguous placement.
6. Run multi-core mode and confirm its all-possible-CPU worker placement is unchanged.
7. Verify the four-second CPU subtest cooldown, single-core scoring, multi-core scoring and memory benchmark remain unchanged.
