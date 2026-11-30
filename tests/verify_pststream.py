"""Automated verification suite for PSTStream (Native Engine + ZIP64 + Desktop Runner).

Usage:
    python tests/verify_pststream.py [--pst path/to/sample.pst]
"""

from __future__ import annotations

import argparse
import os
import subprocess
import sys
import tempfile
import time
import zipfile

PROJECT_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
if PROJECT_ROOT not in sys.path:
    sys.path.insert(0, PROJECT_ROOT)

from desktop.engine_runner import ConvertOptions, EngineRunner, find_engine_binary


def test_engine_version_and_selftest(engine_path: str) -> None:
    print(f"[1/3] Testing engine binary: {engine_path}")
    res = subprocess.run([engine_path, "--version"], capture_output=True, text=True, check=True)
    print("      version:", res.stdout.strip())
    assert "pststream" in res.stdout.lower()

    with tempfile.TemporaryDirectory(prefix="pststream_selftest_") as tmp:
        res = subprocess.run([engine_path, "--self-test", tmp], capture_output=True, text=True)
        if res.returncode != 0:
            raise AssertionError(f"--self-test failed (rc={res.returncode}):\n{res.stderr}\n{res.stdout}")
        print("      self-test:", res.stdout.strip())

        zips = sorted(f for f in os.listdir(tmp) if f.endswith(".zip"))
        assert len(zips) >= 2, f"Expected >= 2 split ZIP parts, got {zips}"
        all_names = []
        for zname in zips:
            zpath = os.path.join(tmp, zname)
            with zipfile.ZipFile(zpath, "r") as zf:
                bad = zf.testzip()
                assert bad is None, f"CRC mismatch in {zname}: {bad}"
                for info in zf.infolist():
                    data = zf.read(info.filename)
                    assert b"From: sender@example.com" in data
                    assert "ทดสอบภาษาไทย".encode("utf-8") in data
                    all_names.append(info.filename)
        assert len(all_names) == 5, f"Expected 5 entries across parts, got {len(all_names)}"
        assert any("กล่องขาเข้า/อีเมล_" in n for n in all_names), f"UTF-8 Thai path missing: {all_names}"
        print(f"      ZIP64 validation OK: {len(zips)} parts, {len(all_names)} UTF-8/Thai entries verified")


def test_desktop_runner_error_handling(engine_path: str) -> None:
    print("[2/3] Testing desktop.engine_runner JSON protocol & error reporting")
    runner = EngineRunner(engine_path)
    events = []
    with tempfile.TemporaryDirectory(prefix="pststream_err_") as tmp:
        opts = ConvertOptions(
            input_pst=os.path.join(tmp, "does_not_exist.pst"),
            output_dir=os.path.join(tmp, "out"),
        )
        rc = runner.run(opts, events.append)
        assert rc != 0
        assert any(e.get("type") == "error" for e in events), f"Expected error event, got: {events}"
    print("      EngineRunner JSON error event OK")


def test_real_pst_if_provided(engine_path: str, pst_path: str | None) -> None:
    if not pst_path:
        print("[3/3] Skipping real PST benchmark (pass --pst <file.pst> to run full PST comparison)")
        return
    print(f"[3/3] Running real PST streaming conversion & determinism check: {pst_path}")
    with tempfile.TemporaryDirectory(prefix="pststream_real_") as tmp:
        out_w1 = os.path.join(tmp, "w1")
        out_w4 = os.path.join(tmp, "w4")

        def run_one(out_dir: str, workers: int) -> tuple[float, dict]:
            runner = EngineRunner(engine_path)
            done_ev = {}
            t0 = time.perf_counter()
            opts = ConvertOptions(
                input_pst=pst_path,
                output_dir=out_dir,
                base_name="test",
                max_part_bytes=50 * 1024 * 1024,
                level=1,
                workers=workers,
            )

            def on_ev(ev):
                if ev.get("type") == "done":
                    done_ev.update(ev)
                elif ev.get("type") == "error":
                    raise RuntimeError(ev.get("message"))

            rc = runner.run(opts, on_ev)
            elapsed = time.perf_counter() - t0
            assert rc == 0, f"pststream failed with rc={rc}"
            return elapsed, done_ev

        t1, ev1 = run_one(out_w1, 1)
        t4, ev4 = run_one(out_w4, 4)
        print(f"      1 worker: {ev1.get('items_written')} items in {t1:.2f}s")
        print(f"      4 workers: {ev4.get('items_written')} items in {t4:.2f}s")

        def collect_crcs(folder: str) -> dict[str, tuple[int, int]]:
            crcs = {}
            for name in sorted(os.listdir(folder)):
                if not name.endswith(".zip"):
                    continue
                with zipfile.ZipFile(os.path.join(folder, name), "r") as zf:
                    assert zf.testzip() is None
                    for info in zf.infolist():
                        crcs[info.filename] = (info.file_size, info.CRC)
            return crcs

        c1 = collect_crcs(out_w1)
        c4 = collect_crcs(out_w4)
        assert c1 == c4, f"Mismatch between 1-worker ({len(c1)}) and 4-worker ({len(c4)}) outputs!"
        print(f"      Determinism & integrity OK: {len(c1)} entries identical across 1 vs 4 workers!")


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--engine", default=None, help="Path to pststream binary")
    parser.add_argument("--pst", default=None, help="Optional real .pst file for full verification")
    args = parser.parse_args()

    engine = args.engine or find_engine_binary()
    if not os.path.isfile(engine):
        raise SystemExit(f"Engine binary not found: {engine}")

    test_engine_version_and_selftest(engine)
    test_desktop_runner_error_handling(engine)
    test_real_pst_if_provided(engine, args.pst)
    print("\nALL CHECKS PASSED!")


if __name__ == "__main__":
    main()
