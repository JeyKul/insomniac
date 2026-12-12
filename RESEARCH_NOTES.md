# Research and implementation notes

## 0.8.0 SPEC CPU2017-inspired workload expansion

Research checked on 2026-12-07. The new IDs 5–9 were selected from official SPEC CPU2017 workload descriptions to add a heavier FP32 simulation and distinct FP64, sparse-solver, control-flow/event and compression workloads. These are original, reduced Insomniac kernels; they do not contain SPEC source or input data and are not official SPEC runs.

| SPEC program | Published workload area | Insomniac 0.8.0 kernel | Implementation boundary |
|---|---|---|---|
| `519.lbm` | Lattice-Boltzmann fluid dynamics | D3Q19 FP32 lattice-fluid step with BGK collision, periodic boundaries and obstacle bounce-back | Original reduced fluid domain and generated obstacle map |
| `507.cactuBSSN` | Numerical relativity / BSSN evolution | Eight coupled FP64 fields with 3D finite-difference derivatives and predictor/corrector updates | Reduced coupled-field solver, not Einstein equations or a BSSN code port |
| `510.parest` | Parallel finite-element solver | Synthetic heterogeneous 3D sparse diffusion operator with diagonally preconditioned conjugate-gradient solves | Original small solver with generated source fields, not optical tomography software |
| `520.omnetpp` | Discrete-event network simulation | Deterministic 64-node priority-queue packet/event model with congestion-aware forwarding and bounded retry events | Original graph and event rules, not OMNeT++ or its models |
| `557.xz` | Data compression | In-memory zlib DEFLATE at best-compression level with decompression and byte-for-byte verification | Not XZ/LZMA; use of zlib is explicit |

Official SPEC program descriptions: https://www.spec.org/cpu2017/Docs/benchmarks/519.lbm.html, https://www.spec.org/cpu2017/Docs/benchmarks/507.cactuBSSN.html, https://www.spec.org/cpu2017/Docs/benchmarks/510.parest.html, https://www.spec.org/cpu2017/Docs/benchmarks/520.omnetpp.html and https://www.spec.org/cpu2017/Docs/benchmarks/557.xz.html. SPEC's overview and run rules explain that the suite uses prescribed programs, inputs, validators and reporting conventions: https://www.spec.org/cpu2017/Docs/index.html and https://www.spec.org/cpu2017/Docs/runrules.html.

The 0.8.0 expanded suite is a calibration build. The prior five-workload TB-4.1 score reference is disabled for new runs; only raw throughput is retained until the S8 ten-workload references are reviewed and embedded in 0.8.1. The separate startup core profiler and memory benchmark are intentionally unchanged.

## 0.7.0 standard single-core selection and settings architecture

The standard CPU benchmark no longer exposes an arbitrary single-core selector or a single-core-only mode. Its combined mode chooses the highest `performanceIndex` among CPUs that have a valid startup prebench result and are currently online and permitted by the app. It then uses the existing one-worker native target path and retains exclusive-affinity/start/end placement validation. This is deliberately stricter than choosing the highest historical profile regardless of current availability: the normal score lane must target a CPU that is presently runnable.

The manual possible-CPU selector is retained only in Settings → Developer → Single Core Benchmark Override. That path remains explicitly experimental because Android hotplug and cpuset policy are controlled by the platform. Override runs use a distinct history marker and measurement-engine tag.

Settings also exposes About (generated app/build metadata) and Phone Info (best-effort system properties, CPU state and cpufreq values, GPU renderer via EGL, and RAM). Hardware fields that are blocked or not provided by a vendor kernel are displayed as unavailable; they are not inferred from the marketing device name.

## Historical notes

# Workload design research notes — 0.5.0

Research checked on 2026-12-07. The public CPU kernels in ThroughputBench are independently implemented workload analogues. They are **not** SPEC CPU2017 source ports and do not produce official SPEC results.

## SPEC CPU2017 selection

The official SPEC CPU2017 benchmark index describes integer and floating-point workloads drawn from full applications. The 0.5.0 selection focuses on a compact mix of integer application logic and floating-point simulation/rendering:

| SPEC CPU2017 workload | Official workload area | ThroughputBench 0.5.0 analogue |
|---|---|---|
| `525.x264` | Video compression | 8×8 integer-pel block motion estimation, residual transforms, quantisation and bit-cost accounting |
| `505.mcf` | Route planning | Repeated min-cost-flow solves using a residual graph, edge capacities/costs and shortest augmenting paths |
| `511.povray` | Ray tracing | FP64 ray/sphere intersections, shadow tests, shading and one-bounce reflection |
| `508.namd` | Molecular dynamics | FP64 Lennard-Jones pair-force calculations and particle integration |
| — | No SPEC CPU2017 crypto workload selected | Supplemental software AES-256 CTR kernel |

SPEC CPU2017 contains more programs than these five. The shortlist is an intentional mobile-oriented compromise: two integer/application workloads, one cryptography workload, and two floating-point workloads. The crypto test is explicitly outside the SPEC set rather than being mislabelled as a SPEC workload.

Official workload index: https://www.spec.org/cpu2017/Docs/index.html

SPEC's own scoring and run rules require use of its prescribed harness, input sets, validation and reporting conventions. An independently implemented kernel inspired by an application category cannot claim SPEC compliance or SPEC score comparability. Official run rules: https://www.spec.org/cpu2017/Docs/runrules.html

SPEC source and input distribution is subject to its licensing and redistribution rules. This project does not package SPEC benchmark sources, reference inputs, validators or run harness files.

## Implementation boundaries

- The video kernel models expensive integer-pel motion search and block transform/quantisation work; it is not the x264 encoder and does not produce a standards-compliant H.264 bitstream.
- The route kernel solves a deterministic small min-cost-flow graph; it is not the SPEC `mcf` binary, its full input, or its complete workload.
- AES-256 CTR is a portable software implementation, deliberately not dispatched to ARM Crypto Extensions. The FIPS-197 block known-answer test validates the AES-256 primitive. The CTR benchmark measures a software-only path.
- The ray tracer is an original small FP64 scene and kernel, not POV-Ray.
- The molecular-dynamics kernel uses an original periodic particle system and Lennard-Jones interactions; it is not NAMD.
- Each workload returns completed work units, and the runner consumes output/checksums. Setup is outside the measured window.
- Every individual workload begins with a synchronised 2-second warm-up and has a measured window of at least 2 seconds. This allows CPU DVFS time to ramp without making a mobile run excessively long.
- From 0.6.2 onward, public CPU multi-core mode uses one independently pinned worker per CPU listed in the kernel's `possible` CPU list. The 0.6.1 and earlier worker-selection path used the online/runnable set. This is a throughput workload rather than an implementation of SPEC's official rate/speed harness.

## Separate core-classification profiler

The core classifier remains independent of the five public benchmark IDs and code. Its pinned profile retains the established compiler/IR, AES and SGEMM kernels, repeated samples, median throughput, CPU-time busy ratio and affinity validation. The ordered measured groups map to LITTLE/BIG for two tiers and LITTLE/BIG/PRIME for three. This is intentional: changing the public benchmark mix must never alter the classification signal. The classifier identifies relative performance tiers only, not a physical core design.

## Calibration history

The 0.5.0 development build introduced score generation `TB-4` and a temporary in-app calibration control. It collected five complete S8 Exynos 8895 CPU 4 single-core suite results and derived a median reference independently for each workload. That development-only workflow was removed in 0.5.1: the fixed TB-4.1 per-workload references were reconstructed from the user's supplied result screenshots, documented with their rounding limitation, and embedded in the app. Release 0.6.0 preserves those fixed constants and the scoring formula without recalibration.


## CPU hotplug and process affinity research (0.6.0)

The previous inventory path used `sched_getaffinity()` on the calling thread as the CPU list for benchmark eligibility. That can conflate a thread's current affinity mask with the full set the task may use. The 0.6.0 path keeps `/sys/devices/system/cpu/present` (or its documented fallbacks) and `/sys/devices/system/cpu/online` as inventory/state sources, then starts a disposable thread, requests affinity to the full online set with `sched_setaffinity()`, and reads the effective mask back with `sched_getaffinity()`. This reveals CPUs permitted by the task's effective cpuset even when the caller's inherited mask is narrower. The native benchmark runner independently repeats this discovery before selecting multi-core workers.

Linux documents that the effective CPU set is limited by the CPUs physically online and by any cpuset constraints; a request outside the permitted intersection can fail, and the kernel can silently constrain affinity to the task's cpuset. AOSP's task profile configuration also demonstrates that Android assigns tasks to cpusets such as background, foreground and top-app, each with its own CPU list. These are system-level controls, not app-level switches. As a result, Insomniac can expand a thread's mask only within the CPUs the app's task group is permitted to use. It cannot safely or legitimately force a physically offline CPU online or override cpuset policy without elevated/system privileges.

References:
- Linux `sched_setaffinity(2)`: https://man7.org/linux/man-pages/man2/sched_setaffinity.2.html
- Linux `cpuset(7)`: https://man7.org/linux/man-pages/man7/cpuset.7.html
- AOSP `task_profiles.json` (cpuset CPU lists for background/foreground/top-app): https://android.googlesource.com/platform/system/core/+/refs/heads/main/libprocessgroup/profiles/task_profiles.json


## Simultaneous all-possible-CPU prebench (0.6.1)

The 0.6.0 per-core prebench iterated only CPUs that were already online and app-runnable at inventory time. That meant its workload could never itself create the parallel demand needed for a vendor hotplug policy to bring additional CPUs online. In 0.6.1, the native prebench reads `/sys/devices/system/cpu/possible` and creates one worker for every listed CPU ID. A synchronized start launches all workers together. Workers first attempt to pin to their assigned logical CPU; a worker whose target is not yet pinnable remains runnable, executes short slices of the existing compiler/IR, AES and SGEMM profiler kernels, and retries affinity every 50 ms during the 2,500 ms activation interval.

After activation, each worker that successfully pinned to its target waits at a common measurement gate and then runs the existing three independent per-core kernels, preserving the existing warm-up, repeated sampling, median calculation, CPU-time busy ratio, exact start/end CPU validation and affinity restoration. Workers that cannot pin by the end of activation return without a profile; their load is not misrepresented as a score for the target CPU. The app then re-reads CPU inventory so CPUs brought online during activation can be classified. The prebench does not write sysfs, override cpusets or require root.

This design is intended to give Android/vendor hotplug policy demand before measuring individual CPUs. It is not proof that every device will online every possible CPU: a CPU that remains disabled by system policy, cpuset configuration or vendor thresholds will remain unprofiled. The Nokia 8 stock-hotplug test is required to validate the behaviour on-device.


## Selected single-core activation (0.6.3)

The 0.6.2 selected-core path still checked `discover_runnable_cpus()` before starting and performed a single affinity attempt. This allowed the UI's stale online/runnable snapshot to reject a selected CPU before the native worker could activate it; a failed initial pin was not retried. In 0.6.3 the CPU inventory exposes the kernel `possible` membership, the selector permits every possible CPU, and `runWorkload(targetCpu >= 0)` validates the target against that possible set. It creates exactly one dedicated worker. The worker captures its inherited affinity, runs an untimed instance of the selected workload while retrying `sched_setaffinity()` every 50 ms for up to 2,500 ms, and proceeds only when `sched_getaffinity()` confirms a singleton mask containing the target CPU. The activation instance is then discarded and the measured workload is constructed/first-touched while pinned. Normal warm-up and timed measurement follow, with start, warm-up-end and end CPU observations all checked against the selected ID. The worker restores its inherited affinity before exiting on activation failure. Multi-core and memory execution are unchanged. This remains subject to Android's effective cpuset and kernel hotplug policy; the app does not force CPUs online or bypass system restrictions.

## Possible-CPU multi-core execution (0.6.2)

The 0.6.1 per-core prebench successfully activates and profiles CPUs listed in `/sys/devices/system/cpu/possible`, but the public multi-core CPU runner still selected workers from `discover_runnable_cpus()`. That meant the public workload could begin with fewer workers than the successful prebench had identified. In 0.6.2, the public CPU multi-core path now selects the full possible-CPU list and starts one worker per ID. Each worker executes the actual selected public workload while retrying affinity to its assigned CPU every 50 ms for up to 2,500 ms. The shared warm-up and timed measurement are released only after all workers are pinned. The worker count, requested CPU list and observed placements are included in the native result. If the full possible set cannot be pinned, the run is invalidated rather than silently producing a partial score. The selected-CPU single-core path and separate memory runner are not changed.
