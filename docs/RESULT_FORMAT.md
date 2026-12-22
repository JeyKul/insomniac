# Insomniac result files

A result file (`*.insomniac.json`) is a readable JSON document that the
Telegram bot (`bot/`) can verify before a result is published. It is written
by the Android app (Share result), the desktop CLI (`--result <file>`) and the
desktop GUIs (saved next to the run logs).

```json
{
  "format": "insomniac-result/1",
  "payload": { ...the result, see below... },
  "proof": { "seed": "<sha256 of the payload text>", "proofVersion": 1, "workloads": [...] },
  "attestation": { ...Android only... }
}
```

## What is signed: the payload text

`payload` is written exactly once, as pretty-printed JSON, directly after
`"payload": `. Everything that is checked refers to the **exact bytes of that
JSON value as they appear in the file** (UTF-8), called the *payload text*.
Re-formatting the file therefore invalidates it; reading it does not. The
bot extracts the payload text by decoding the JSON value that starts after the
first `"payload":` key.

## Payload

| Field | Meaning |
|---|---|
| `kind` | `"cpu"` or `"gpu"` |
| `runId` | random UUID of the run |
| `createdAt` | UTC time the file was written, ISO 8601 |
| `app` | `name`, `version`, `versionCode` (Android), `engine`, `platform` (`android`, `windows`, `linux`), `frontend` (`app`, `cli`, `gui`) |
| `device` | `id`, `manufacturer`, `model`, `soc`, `cpu`, `cores`, `os`, `gpu` (whatever the platform reports; may be empty). `id`: anonymous device ID, the first 16 hex digits of SHA-256(`insomniac-device/1\|` + ANDROID_ID / Windows MachineGuid / Linux machine-id); keeps identical devices of different people apart on the site, never the raw ID |
| `system` | `cpuName`, `architecture`, `vendor`, `identifier` (x86: family/model/stepping; ARM: implementer/architecture/variant/part/revision), `soc` (Linux soc0: family, id, revision), `packages`, `cores`, `threads`, `clusters` (per core type: `name`, `cpus`, `cores`, `minKHz`, `maxKHz`, `baseKHz`, `capacity`, `identifier`, `caches` in bytes), `sharedCaches`, `ramBytes`, `board`, `firmware`, `kernel`, `features` (instruction set extensions). Informational, read without root; 0 or "" when unknown |
| `scoreVersion` | `TB-9.5-NOKIA8-SD835` (CPU), `GPU-0.2` (GPU) or `GPU-0.2-GL3` (GPU on `opengl3`: five tests, no compute; listed separately) |
| `api` | GPU only: `vulkan`, `opengl` (ES 3.1 / GL 4.3) or `opengl3` (ES 3.0 / GL 3.3) |
| `scores` | CPU: `single`, `multi` (0 when that phase did not run). GPU: `gpu` |
| `tests` | one entry per measured test: `phase` (`single`, `multi`, `gpu`), `id`, `name`, `unit`, `throughput` (units/s), `score`, `valid` |
| `settings` | run settings, e.g. `cooldownSeconds` |

Scores are recomputed by the bot from `throughput` with the engine's
reference values (CPU: `800 × throughput / reference`, overall = section
weighted geometric mean; GPU: `1000 × throughput / reference`, overall =
geometric mean). A file whose scores do not match its throughputs is rejected.

## Proof (every platform)

`proof.seed` is the lowercase hex SHA-256 of the payload text.
`proof.workloads` is the output of `ins_result_proof(seed)`: every CPU workload
run for a fixed number of iterations on a dataset derived from the seed, with
a 64-bit checksum of its output. The bot recomputes the proof with the same
engine. Workloads in `INS_PROOF_PORTABLE_MASK` (integer and crypto) must match
bit for bit on every CPU architecture.

The proof shows that the file was produced by the Insomniac engine for exactly
this payload: editing any number changes the seed, and the checksums can only
be produced by running the engine's workloads. It cannot prove that the
measured throughputs themselves are real; on desktops that is what the
plausibility checks and comparison with other results of the same CPU are for.

## Attestation (Android)

```json
"attestation": {
  "alg": "SHA256withECDSA",
  "signature": "<base64 DER ECDSA signature over the payload text>",
  "chain": ["<base64 DER leaf certificate>", "...", "<base64 DER root>"],
  "strongBox": false
}
```

For every result the app creates a fresh EC P-256 key in the Android Keystore
(hardware: TEE or StrongBox) with the attestation challenge set to the SHA-256
of the payload text, signs the payload text with it and exports the key's
attestation certificate chain. The private key never leaves the secure
hardware. The bot checks:

1. the chain verifies up to a Google hardware attestation root;
2. the leaf's KeyDescription: challenge = SHA-256(payload text), security level
   TEE or StrongBox, package `dev.nightshot.throughputbench` signed with the
   official release certificate;
3. the signature verifies with the leaf's public key;
4. root of trust: verified boot state and bootloader lock.

1-3 failing rejects the file. 4 is **information, not a requirement**: rooted
phones, custom kernels and overclocked devices are welcome and are listed as
verified with an "unlocked bootloader" tag, so they can be filtered either way.

This is Android Keystore key attestation, not SafetyNet or Play Integrity: no
Google service is contacted, nothing needs Play Services, and the check runs
offline in the bot. Phones that cannot attest a key still produce a valid file
with the proof only (status `checked`).

## Status

| Status | Meaning |
|---|---|
| `verified` | Android: official app and hardware-backed key (1-3), proof and scores correct. Tagged `unlocked` when the bootloader is unlocked |
| `checked` | proof and scores correct, no hardware attestation (desktop, or a phone without key attestation) |
| rejected | anything else |
