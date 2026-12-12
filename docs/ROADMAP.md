# Roadmap

## Done
- Hotplug-safe CPU runners (multi-core runs on the cores that come online,
  single-core waits up to 4 s with wake load). See `tests/hotplug_sim.sh`.
- Shared engine (`core/`) used by Android and the desktop CLI; vendored zlib
  1.3.1; identical timing rules, seeds and flags on every platform.
- CI builds Linux x86_64, Windows x64/ARM64 (single static `.exe`) and Android.
  Tags `vX.Y.Z-alpha.N` / `-beta.N` / `X.Y.Z` publish to GitHub Releases.

## Next
- **Android release signing key**: add repo secrets
  `INSOMNIAC_KEYSTORE_BASE64`, `INSOMNIAC_KEYSTORE_PASSWORD`, `INSOMNIAC_KEY_ALIAS`,
  `INSOMNIAC_KEY_PASSWORD`. Until then CI ships a debug-signed APK whose key
  changes per run (updates need an uninstall).
- Windows GUI front end (currently CLI only).
- Linux arm64 build (`ubuntu-24.04-arm` runner).

## Lowest priority (deferred)
- **macOS**: universal CLI build. `runner_portable.inc` already supports Apple
  (QoS placement, sysctl topology); the CMake has the universal-binary flags.
  Needs a CI job on `macos-14` (10x minute cost on private repos).
- **iOS**: SwiftUI app calling the C API in `core/include/insomniac/insomniac.h`
  (XcodeGen project, unsigned `.ipa` for sideloading).
