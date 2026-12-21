# Insomniac CPU workload notes (updated for 0.9.3b)

This document describes what the app actually runs. All datasets are generated locally and deterministically from the workload seed. Setup, allocation and data generation occur before the measured interval. The kernels are original reduced workloads inspired by application classes in SPEC CPU2017; none is an official SPEC port or result.

| ID | Kernel | Working set / dimensions | Timed unit | Output / validity check |
|---:|---|---|---|---|
| 0 | Video encoder | 320×176 luma frames, three-frame input | pixels processed | Output frame and transform/quantisation state consumed into checksum |
| 1 | Min-cost route | Deterministic directed route graph and repeated demand set | completed min-cost-flow solves | Residual flow/cost and solver state consumed |
| 2 | AES-256 CTR | 64 KiB plaintext buffer per pass (0.9.0: 1 MiB) | bytes encrypted | Ciphertext consumed with a 64-bit fold; ARMv8 Crypto Extensions / AES-NI when present, portable software AES otherwise; FIPS-197 known-answer and hardware-vs-software equality tests |
| 3 | Ray tracer | 256×144 image and deterministic sphere scene | pixels traced | Rendered pixels consumed into checksum |
| 4 | Molecular dynamics | 192 particles, pairwise Lennard-Jones forces and integration batches | pair interactions | Energy/position/velocity state consumed into checksum |
| 5 | FP32 D3Q19 LBM | 36×32×28 cells; 19 populations per cell; two FP32 population fields, obstacle field and precomputed pull-neighbour map | lattice-cell updates | Population field sampled into checksum; solid-node bounce-back and periodic upstream mapping |
| 6 | Coupled tensor-field evolution | 30×26×22 grid; eight coupled fields with stage/derivative buffers | field-cell updates (eight fields per cell per time step) | Evolved field values sampled into checksum; FP64 predictor/corrector step |
| 7 | Finite-element tomography | 30×26×22 degrees of freedom; six-neighbour sparse operator; four synthetic sources | DOF-iterations | PCG residual norm and reconstructed solution samples consumed into checksum |
| 8 | Discrete-event network simulation | 64 nodes, six directed neighbours per node, 16,000 generated packets per scenario | processed events (forwarding and retry events) | Delivery/latency/event statistics and event-state checksum; hop limit 22; one retry branch per route hop at most |
| 9 | High-compression pipeline | 768 KiB input with text-like, structured and pseudorandom regions; bundled zlib 1.3.1 DEFLATE best-compression, reused streams | input bytes compressed and decompressed | Full byte-for-byte decompression comparison; output checksum |

## New workload implementation notes

### ID 5 — FP32 lattice-fluid simulation

A D3Q19 lattice Boltzmann step uses 19 discrete velocity directions and their standard rest/axis/diagonal weighting structure. Each non-obstacle cell pulls upstream populations, reconstructs density and velocity, computes equilibrium populations and applies a single-relaxation-time BGK collision. Periodic wrapping is used at the domain boundaries; solid cells use bounce-back treatment. All population buffers and arithmetic in this kernel are `float` / FP32. The reported rate is cell updates per second, not a claimed hardware-peak GFLOP/s figure.

This borrows the computational pattern of SPEC CPU2017 `519.lbm`, but uses a much smaller generated mobile workload and an original implementation.

### ID 6 — Coupled tensor-field evolution

Eight spatial fields are coupled through their neighbours, cyclic field coupling, damping and diffusion-like Laplacian terms. Each time step computes field derivatives, a predictor stage and a corrector update over a 3D grid. The state and arithmetic use FP64. This is a reduced finite-difference stress kernel inspired by the computational class of `507.cactuBSSN`, not a solution of Einstein's equations and not a BSSN code port.

### ID 7 — Finite-element tomography solver

A heterogeneous positive-definite nearest-neighbour diffusion operator is applied over a 3D grid. Four source fields are reconstructed with a diagonally preconditioned conjugate-gradient iteration. The solver repeatedly applies the sparse operator, performs dot products and updates residual/search vectors. It reports the number of degree-of-freedom iterations completed; the residual and solution samples are consumed. It is inspired by the iterative finite-element reconstruction class of `510.parest`, but is an original reduced synthetic problem, not an optical-tomography application.

### ID 8 — Discrete-event network simulation

A priority queue schedules packet events on a deterministic 64-node graph. Each event performs queue accounting, neighbour-cost evaluation, congestion-weighted next-hop selection, latency scheduling and delivery/hop-limit accounting. A normal event can create one retry branch; retry events remain marked as retries as they advance, preventing recursive retry branching. Event processing is sliced in bounded batches so the native single-core runner can return to its 20 ms affinity/cancellation checks. The model is inspired by discrete-event network simulation in `520.omnetpp`; it is not OMNeT++ or a port of its network model.

### ID 9 — High-compression in-memory data pipeline

The kernel compresses a 768 KiB generated mixed-entropy buffer with zlib's DEFLATE implementation at best-compression level (since 0.9.3b the app's own bundled zlib 1.3.1, not the device's system library, with one deflate and one inflate stream reused through `deflateReset`/`inflateReset`), decompresses it, checks the complete output against the original input and consumes a checksum. The displayed metric is input MB/s for the complete compression/decompression/verification round trip. It is inspired by the compute-intensive in-memory compression workload class of `557.xz`, but it uses zlib/DEFLATE rather than XZ/LZMA.

## Interpreting raw rates

Raw rates are only comparable between identical Insomniac versions, device/software configurations and run modes. The workload set and denominators changed in 0.8.0; do not compare its values or any geometric mean to the old five-workload TB-4.1 points. Single-core and multi-core throughput are separate calibration references. Multi-core throughput aggregates work from one worker per possible CPU, provided every worker passes affinity validation.

## Memory tests (0.9.3b)

- **Cache working-set sweep:** STREAM TRIAD (`a = b + s*c`) with three private arrays per worker, 4 KiB to 4 MiB per array in powers of two (12 KiB to 12 MiB working set per core). Multi-core runs use the same per-core footprint on every present CPU that could be pinned.
- **Large-array streaming:** COPY, SCALE, ADD, TRIAD on 8-32 MiB arrays (from the device's cache size), one set of arrays split between workers, 1.5 s each.
- **Latency sweep:** a single random cycle through every 64-byte line of the buffer, built with Fisher-Yates, chased with dependent loads (16x unrolled). One untimed lap, calibration to at least 12 ms, then the best of three ~40 ms rounds, discarding a round if the thread was moved. Sizes 4 KiB to 256 MiB (at most 1/8 of RAM) in 2^k and 1.5 x 2^k steps. Large sizes include TLB misses, like other full-random latency tests (for example tinymembench's random read test).
