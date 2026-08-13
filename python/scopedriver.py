"""Thin orchestrator for the scopedriver Rust CLI.

Discovers the compiled `scopedriver` binary and wraps it in Python
calls. Python is used only for orchestration and data analysis;
all DSP happens inside the Rust exe.
"""

from __future__ import annotations

import json
import shutil
import subprocess
from pathlib import Path


def find_binary() -> str:
    exe = shutil.which("scopedriver")
    if exe:
        return exe
    return str(Path(__file__).resolve().parent.parent / "target" / "release" / "scopedriver")


BIN = find_binary()


def _run(*args: str, check: bool = True) -> dict:
    proc = subprocess.run(
        [BIN, *args],
        capture_output=True,
        text=True,
        check=False,
    )
    if proc.returncode != 0:
        err = proc.stderr.strip() or proc.stdout.strip() or f"exit {proc.returncode}"
        if check:
            raise RuntimeError(err)
    return json.loads(proc.stdout)


def brands() -> list[str]:
    return _run("brands")["brands"]


def detect(addr: str, port: int = 5025, timeout_ms: int = 5000) -> str:
    return _run("detect", addr, "--port", str(port), "--timeout-ms", str(timeout_ms))["brand"]


def query(brand: str, addr: str, cmd: str, port: int = 5025) -> str:
    return _run("query", brand, addr, cmd, "--port", str(port))["reply"]


def waveform(brand: str, addr: str, channel: str, port: int = 5025) -> list[float]:
    return _run("waveform", brand, addr, channel, "--port", str(port))["samples"]


def all_waveforms(brand: str, addr: str, port: int = 5025) -> dict:
    return _run("all-waveforms", brand, addr, "--port", str(port))


def _sample_file(samples: list[float]) -> Path:
    import tempfile

    f = tempfile.NamedTemporaryFile(delete=False, suffix=".json", mode="w")
    json.dump(samples, f)
    f.close()
    return Path(f.name)


def fft(samples: list[float], sample_rate: float) -> dict:
    f = _sample_file(samples)
    try:
        return _run("signal", "fft", str(f), str(sample_rate))
    finally:
        f.unlink(missing_ok=True)


def psd(samples: list[float], sample_rate: float) -> dict:
    f = _sample_file(samples)
    try:
        return _run("signal", "psd", str(f), str(sample_rate))
    finally:
        f.unlink(missing_ok=True)


def stats(samples: list[float]) -> dict[str, float]:
    f = _sample_file(samples)
    try:
        return _run("signal", "stats", str(f))["stats"]
    finally:
        f.unlink(missing_ok=True)


def thd(samples: list[float], fundamental_hz: float, sample_rate: float) -> float:
    f = _sample_file(samples)
    try:
        return _run(
            "signal",
            "thd",
            str(f),
            str(fundamental_hz),
            str(sample_rate),
        )["thd_percent"]
    finally:
        f.unlink(missing_ok=True)
