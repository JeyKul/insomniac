# Roadmap

## Done
- Windows GUI (Win32, Windows 7+, crash-isolated worker process, run logs with system info), with the GPU scene.
- Linux GUI (Dear ImGui + GLFW built in, glibc only), same worker design, CPU/memory/GPU.
- GPU benchmark on Vulkan or OpenGL (ES 3.1 / 4.3 core), selectable everywhere, same tests and
  references; OpenGL shaders generated from the Vulkan GLSL sources.
- Android keeps the screen awake and dims it during benchmark runs.
- Hotplug-safe CPU runners (multi-core runs on the cores that come online,
  single-core waits up to 4 s with wake load). See `tests/hotplug_sim.sh`.
- Shared engine (`core/`) used by Android and the desktop CLI; vendored zlib
  1.3.1; identical timing rules, seeds and flags on every platform.
- CI builds Linux x86_64/arm64, Windows x64/ARM64 (single static `.exe`) and Android.
  Tags `vX.Y.Z-alpha.N` / `-beta.N` / `X.Y.Z` publish to GitHub Releases.

- Upstream 0.9.7 merged into the shared engine (hardware AES, TB-9.5 weighted
  scores, latency sweep, combined hotplug handling). Vector launcher icon with
  themed-icon support.

## Next
- Pin one LLVM/clang version across all CI builds (Android NDK, clang-cl, Linux) so codegen matches exactly.
- Engine-owned allocator for workloads that allocate (route planning, network sim) so OS heap speed does not skew results.
- **Android release signing key**: add repo secrets
  `INSOMNIAC_KEYSTORE_BASE64`, `INSOMNIAC_KEYSTORE_PASSWORD`, `INSOMNIAC_KEY_ALIAS`,
  `INSOMNIAC_KEY_PASSWORD`. Until then CI ships a debug-signed APK whose key
  changes per run (updates need an uninstall).

## Lowest priority (deferred)
- **macOS**: universal CLI build. `runner_portable.inc` already supports Apple
  (QoS placement, sysctl topology); the CMake has the universal-binary flags.
  Needs a CI job on `macos-14` (10x minute cost on private repos).
- **iOS**: SwiftUI app calling the C API in `core/include/insomniac/insomniac.h`
  (XcodeGen project, unsigned `.ipa` for sideloading).
