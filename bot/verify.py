"""Verify an Insomniac result file (docs/RESULT_FORMAT.md).

    python verify.py result.insomniac.json [--cli /path/to/insomniac] [--allow-debug]

Returns a Report: status `verified` / `checked`, or raises VerifyError with
the reason the file is rejected.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
import subprocess
import sys
from dataclasses import asdict, dataclass, field
from datetime import datetime, timedelta, timezone
from pathlib import Path

from attestation import AttestationError, load_roots, verify_attestation

HERE = Path(__file__).resolve().parent
FORMAT = "insomniac-result/1"
PROOF_VERSION = 1
PROOF_PORTABLE = {0, 1, 2, 8, 9}  # INS_PROOF_PORTABLE_MASK 0x307
RELEASE_SIGNERS = {"13a087e110506783a58f1716cc851344aa26ab7ba2e4c1122c0f2c19759a1a77"}  # CN=Insomniac, O=Nightshot
DEBUG_SIGNERS = {"4d680488eb6433bd3dfb9a4b09a75f90b28ad66df6c505b2c5c946716b7f1ae8"}    # Android debug key (testing)

# TB-9.5: Nokia 8 (SD835) multi-core throughput = 800 points; core/src/engine.cpp.
CPU_SCORE_VERSION = "TB-9.5-NOKIA8-SD835"
CPU_REFERENCE = [227977500.0, 17796.0, 10572978750.0, 34170000.0, 447506250.0,
                 21294000.0, 61306400.0, 45436125.0, 22678312.0, 147895625.0]
CPU_SECTIONS = {"integer": ([0, 1, 8, 9], 0.48), "float": ([3, 4, 5, 6, 7], 0.48), "crypto": ([2], 0.04)}
# GPU-0.2: Galaxy S24 Ultra (Vulkan) = 1000 points; gpu/src/gpu_shared.hpp.
GPU_SCORE_VERSION = "GPU-0.2"
GPU_REFERENCE = [894.6e6, 73.37e9, 189.5e6, 21.11e9, 128.6e9, 95.76]
GPU_TESTS = ["geometry", "texture", "shader", "compute", "bandwidth", "scene"]

MAX_AGE = timedelta(days=30)
TOLERANCE = 2e-3  # relative; files carry 6 decimals


class VerifyError(Exception):
    pass


@dataclass
class Report:
    status: str                      # verified, checked
    kind: str
    run_id: str
    seed: str
    platform: str
    device: dict
    scores: dict
    score_version: str
    api: str | None = None
    tags: list[str] = field(default_factory=list)
    attestation: dict | None = None
    notes: list[str] = field(default_factory=list)

    def headline(self) -> str:
        if self.kind == "gpu":
            api = {"vulkan": "Vulkan", "opengl": "OpenGL"}.get(self.api or "", self.api or "")
            return f"GPU {self.scores.get('gpu', 0):.0f} ({api})"
        parts = []
        if self.scores.get("single"):
            parts.append(f"Single-core {self.scores['single']:.0f}")
        if self.scores.get("multi"):
            parts.append(f"Multi-core {self.scores['multi']:.0f}")
        return " · ".join(parts)

    def device_name(self) -> str:
        d = self.device
        name = " ".join(x for x in (d.get("manufacturer", ""), d.get("model", "")) if x).strip()
        chip = (d.get("gpu") if self.kind == "gpu" and self.platform != "android" else "") or d.get("soc") or d.get("cpu") or ""
        return f"{name} ({chip})" if chip and name else (name or chip or "unknown device")


# ---------------------------------------------------------------- parsing

def split_file(text: str) -> tuple[dict, str]:
    """The decoded document and the exact payload text."""
    try:
        doc = json.loads(text)
    except json.JSONDecodeError as e:
        raise VerifyError(f"not a JSON file: {e}") from e
    if not isinstance(doc, dict) or doc.get("format") != FORMAT:
        raise VerifyError("not an Insomniac result file")
    at = text.find('"payload":')
    if at < 0:
        raise VerifyError("no payload")
    start = at + len('"payload":')
    while start < len(text) and text[start] in " \t\r\n":
        start += 1
    _, end = json.JSONDecoder().raw_decode(text, start)
    return doc, text[start:end]


def close(a: float, b: float) -> bool:
    return abs(a - b) <= TOLERANCE * max(abs(a), abs(b), 1.0)


def geomean(values: list[float]) -> float:
    if not values or any(v <= 0 for v in values):
        return 0.0
    return math.exp(sum(math.log(v) for v in values) / len(values))


# ---------------------------------------------------------------- checks

def check_scores(p: dict) -> list[str]:
    notes = []
    kind, tests, scores = p.get("kind"), p.get("tests"), p.get("scores")
    if not isinstance(tests, list) or not isinstance(scores, dict):
        raise VerifyError("payload has no tests or scores")
    if kind == "cpu":
        if p.get("scoreVersion") != CPU_SCORE_VERSION:
            raise VerifyError(f"unsupported CPU score version {p.get('scoreVersion')}")
        for phase in ("multi", "single"):
            rows = {t["id"]: t for t in tests if t.get("phase") == phase}
            claimed = float(scores.get(phase, 0) or 0)
            if not rows:
                if claimed:
                    raise VerifyError(f"{phase}-core score without tests")
                continue
            if sorted(rows) != list(range(10)):
                raise VerifyError(f"{phase}-core run does not have all ten workloads")
            per = {}
            for i, t in rows.items():
                expected = 800.0 * float(t["throughput"]) / CPU_REFERENCE[i]
                if not t.get("valid") or expected <= 0:
                    raise VerifyError(f"{phase}-core workload {i} is invalid")
                if not close(float(t["score"]), expected):
                    raise VerifyError(f"{phase}-core workload {i}: score does not match its throughput")
                per[i] = expected
            total = math.exp(sum(w * math.log(geomean([per[i] for i in ids])) for ids, w in CPU_SECTIONS.values()))
            if not close(claimed, total):
                raise VerifyError(f"{phase}-core score {claimed:.1f} does not match its workloads ({total:.1f})")
    elif kind == "gpu":
        if p.get("scoreVersion") != GPU_SCORE_VERSION:
            raise VerifyError(f"unsupported GPU score version {p.get('scoreVersion')}")
        if p.get("api") not in ("vulkan", "opengl"):
            raise VerifyError("unknown GPU API")
        rows = {t["id"]: t for t in tests if t.get("phase") == "gpu"}
        if sorted(rows) != list(range(6)):
            raise VerifyError("GPU run does not have all six tests")
        per = []
        for i, t in sorted(rows.items()):
            expected = 1000.0 * float(t["throughput"]) / GPU_REFERENCE[i]
            if not t.get("valid") or expected <= 0:
                raise VerifyError(f"GPU test {GPU_TESTS[i]} failed")
            if not close(float(t["score"]), expected):
                raise VerifyError(f"GPU test {GPU_TESTS[i]}: score does not match its throughput")
            per.append(expected)
        if not close(float(scores.get("gpu", 0) or 0), geomean(per)):
            raise VerifyError("GPU score does not match its tests")
    else:
        raise VerifyError(f"unknown result kind {kind!r}")
    return notes


def check_time(p: dict, now: datetime) -> None:
    try:
        created = datetime.strptime(p["createdAt"], "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=timezone.utc)
    except (KeyError, ValueError) as e:
        raise VerifyError("missing or malformed createdAt") from e
    if created > now + timedelta(hours=1):
        raise VerifyError("result is dated in the future")
    if now - created > MAX_AGE:
        raise VerifyError(f"result is older than {MAX_AGE.days} days")


def check_proof(doc: dict, seed: str, cli: Path) -> None:
    proof = doc.get("proof")
    if not isinstance(proof, dict) or proof.get("seed") != seed:
        raise VerifyError("proof does not belong to this payload (file edited?)")
    if proof.get("proofVersion") != PROOF_VERSION:
        raise VerifyError(f"unsupported proof version {proof.get('proofVersion')}")
    try:
        out = subprocess.run([str(cli), "proof", seed], capture_output=True, text=True, timeout=120, check=True).stdout
        expected = {w["id"]: w["digest"] for w in json.loads(out)["workloads"]}
    except (OSError, subprocess.SubprocessError, ValueError, KeyError) as e:
        raise RuntimeError(f"cannot run the engine proof with {cli}: {e}") from e
    got = {w.get("id"): w.get("digest") for w in proof.get("workloads", []) if isinstance(w, dict)}
    for i in sorted(PROOF_PORTABLE):
        if got.get(i) != expected.get(i):
            raise VerifyError(f"engine proof mismatch (workload {i}): not produced by the Insomniac engine")


def verify_text(text: str, cli: Path, allow_debug: bool = False, now: datetime | None = None) -> Report:
    now = now or datetime.now(timezone.utc)
    doc, payload_text = split_file(text)
    payload = payload_text.encode("utf-8")
    p = json.loads(payload_text)
    seed = hashlib.sha256(payload).hexdigest()
    check_time(p, now)
    notes = check_scores(p)
    check_proof(doc, seed, cli)

    app = p.get("app", {})
    report = Report(status="checked", kind=p["kind"], run_id=str(p.get("runId", "")), seed=seed,
                    platform=app.get("platform", ""), device=p.get("device", {}), scores=p["scores"],
                    score_version=p["scoreVersion"], api=p.get("api"), notes=notes)
    if p["kind"] == "cpu" and not (p["scores"].get("single") and p["scores"].get("multi")):
        report.tags.append("partial run")

    att = doc.get("attestation")
    if app.get("platform") == "android" and att:
        try:
            a = verify_attestation(att, payload, load_roots(HERE / "google_roots.pem"), RELEASE_SIGNERS,
                                   DEBUG_SIGNERS if allow_debug else set())
        except AttestationError as e:
            raise VerifyError(f"attestation failed: {e}") from e
        report.status = "verified"
        report.attestation = asdict(a)
        report.tags.append("StrongBox" if a.strongbox else "TEE")
        if a.device_locked is False or a.boot_state not in (None, "verified"):
            report.tags.append("unlocked bootloader")
        if a.debug_build:
            report.tags.append("debug build")
    elif app.get("platform") == "android":
        report.notes.append("this phone cannot attest keys in hardware: proof only")
    return report


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("file", type=Path)
    ap.add_argument("--cli", type=Path, default=Path("insomniac"), help="Insomniac CLI used to recompute the proof")
    ap.add_argument("--allow-debug", action="store_true", help="accept debug-signed Android builds (testing)")
    args = ap.parse_args()
    try:
        report = verify_text(args.file.read_text(encoding="utf-8"), args.cli, args.allow_debug)
    except VerifyError as e:
        print(f"REJECTED: {e}")
        return 1
    print(json.dumps(asdict(report), indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
