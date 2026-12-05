#!/usr/bin/env python3
"""Automated End-to-End and edge-case test suite for OS Project 2."""

import math
import os
import re
import subprocess
import time
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BIN = ROOT / "os_project2"
SIX_DEC_RE = re.compile(r"^-?\d+\.\d{6}$")


# ---------------------------------------------------------------------------
# Observing the real process tree through /proc (Linux), no change to the program.
# /proc/<pid>/task/<pid>/children lists every child that has not been reaped yet
# (running or zombie), i.e. exactly the "un-reaped workers" bounded by C.
# ---------------------------------------------------------------------------

def proc_children(pid: int):
    try:
        with open(f"/proc/{pid}/task/{pid}/children") as f:
            return [int(x) for x in f.read().split()]
    except (FileNotFoundError, ProcessLookupError, ValueError):
        return []


def proc_state(pid: int):
    try:
        with open(f"/proc/{pid}/stat") as f:
            return f.read().rsplit(")", 1)[1].split()[0]
    except (FileNotFoundError, ProcessLookupError, IndexError):
        return None


def is_our_process(pid: int) -> bool:
    try:
        with open(f"/proc/{pid}/cmdline", "rb") as f:
            return b"os_project2" in f.read()
    except (FileNotFoundError, ProcessLookupError):
        return False


def run_observed(args, cwd: Path, timeout_sec: float = 60.0):
    """Runs the program while sampling its process tree. Returns a dict with the
    exit code, stderr, max simultaneous un-reaped workers, all worker pids seen,
    whether a later worker was seen finished (zombie) while an earlier one of the
    same batch was still running, and processes left behind after main exited."""
    proc = subprocess.Popen([str(BIN)] + args, cwd=str(cwd),
                            stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
    stages, workers = set(), set()
    max_workers = 0
    out_of_order = False
    deadline = time.monotonic() + timeout_sec
    while proc.poll() is None:
        if time.monotonic() > deadline:
            proc.kill()
            proc.wait()
            raise AssertionError(f"Timeout (possible hang/deadlock) for args {args}")
        for st in proc_children(proc.pid):
            stages.add(st)
            ws = proc_children(st)
            if not ws:
                continue
            workers.update(ws)
            max_workers = max(max_workers, len(ws))
            states = [proc_state(w) for w in sorted(ws)]  # pid order = fork order
            for i, si in enumerate(states):
                if si not in (None, "Z") and any(sj == "Z" for sj in states[i + 1:]):
                    out_of_order = True
    stderr = proc.stderr.read()
    proc.stderr.close()
    time.sleep(0.05)
    leftovers = [p for p in stages | workers if is_our_process(p)]
    return {"rc": proc.returncode, "stderr": stderr, "max_workers": max_workers,
            "workers": workers, "out_of_order": out_of_order, "leftovers": leftovers}


def reference_pipeline(text: str, window_size: int):
    """Independent reference implementation of Stage 1 -> Stage 2 -> Stage 3."""
    rows_out = []
    seq = 0
    for raw_line in text.splitlines():
        tokens = raw_line.split()
        if not tokens:
            continue
        x = [float(t) for t in tokens]
        n = len(x)

        # Stage 1: Outlier detection
        mask = [0] * n
        if n >= 50:
            s = sorted(x)
            lower_idx = (n - 1) // 50
            upper_idx = (49 * (n - 1) + 49) // 50
            L = s[lower_idx]
            U = s[upper_idx]
            for i, val in enumerate(x):
                if val < L or val > U:
                    mask[i] = 1

        # Stage 2: Min-Max normalization over all n elements
        a = min(x)
        b = max(x)
        if a == b:
            y = [0.0] * n
        else:
            rng = b - a
            y = []
            for val in x:
                nv = (val - a) / rng
                if nv < 0.0 and nv >= -1e-12:
                    nv = 0.0
                elif nv > 1.0 and nv <= 1.0 + 1e-12:
                    nv = 1.0
                y.append(nv)

        # Stage 3: Windowing & independent outlier repair per complete window
        k = n // window_size
        chunks = []
        for j in range(k):
            start = j * window_size
            w_vals = y[start : start + window_size]
            w_mask = mask[start : start + window_size]
            repaired = list(w_vals)
            for idx in range(window_size):
                if w_mask[idx] == 0:
                    continue
                left = next((p for p in range(idx - 1, -1, -1) if w_mask[p] == 0), None)
                right = next((p for p in range(idx + 1, window_size) if w_mask[p] == 0), None)
                if left is not None and right is not None:
                    repaired[idx] = 0.5 * (w_vals[left] + w_vals[right])
                elif left is not None:
                    repaired[idx] = w_vals[left]
                elif right is not None:
                    repaired[idx] = w_vals[right]
                else:
                    repaired[idx] = 0.0
            chunks.append(repaired)

        rows_out.append((seq, chunks))
        seq += 1
    return rows_out


def verify_output_matches_reference(output_text: str, expected_rows, window_size: int, tol: float = 1e-6):
    lines = output_text.splitlines()
    if not expected_rows:
        assert output_text == "", f"Expected empty output, got {len(lines)} lines"
        return

    idx = 0
    for seq, chunks in expected_rows:
        assert idx < len(lines), f"Missing ROW {seq}"
        parts = lines[idx].split(" ")
        assert len(parts) == 3 and parts[0] == "ROW", f"Bad ROW header: {lines[idx]}"
        assert int(parts[1]) == seq, f"Expected ROW {seq}, got {parts[1]}"
        assert int(parts[2]) == len(chunks), f"Row {seq}: expected {len(chunks)} chunks, got {parts[2]}"
        idx += 1

        for cid, exp_vals in enumerate(chunks):
            assert idx < len(lines), f"Missing CHUNK {cid} for ROW {seq}"
            cparts = lines[idx].split(" ")
            assert len(cparts) == 2 + window_size, (
                f"Row {seq} chunk {cid}: expected {2 + window_size} fields, got {len(cparts)}"
            )
            assert cparts[0] == "CHUNK" and int(cparts[1]) == cid, f"Bad CHUNK header: {cparts[:3]}"
            for k, tok in enumerate(cparts[2:]):
                assert SIX_DEC_RE.match(tok), f"Bad 6-decimal format: '{tok}'"
                assert tok != "-0.000000", "Negative zero formatted in output"
                got = float(tok)
                exp = exp_vals[k]
                assert math.fabs(got - exp) <= tol, (
                    f"Row {seq} chunk {cid} idx {k}: got {got}, expected {exp} (diff={abs(got-exp)})"
                )
            idx += 1

    assert idx == len(lines), f"Trailing extra lines in output: {idx} != {len(lines)}"


def run_cmd(args, cwd: Path, timeout_sec: float = 15.0):
    return subprocess.run(
        [str(BIN)] + args,
        cwd=str(cwd),
        capture_output=True,
        text=True,
        timeout=timeout_sec,
    )


def run_e2e_case(name: str, input_text: str, window_size: int, worker_limit: int, tmpdir: Path):
    in_file = tmpdir / f"{name}.txt"
    in_file.write_text(input_text, encoding="utf-8")
    out_file = tmpdir / "output.txt"
    if out_file.exists():
        out_file.unlink()

    res = run_cmd([str(in_file), str(window_size), str(worker_limit)], cwd=tmpdir)
    assert res.returncode == 0, f"[{name}] failed rc={res.returncode}, stderr={res.stderr}"
    assert out_file.exists(), f"[{name}] output.txt missing"
    expected = reference_pipeline(input_text, window_size)
    verify_output_matches_reference(out_file.read_text(encoding="utf-8"), expected, window_size)


def test_group1_valid_and_invalid_inputs(tmpdir: Path):
    # Empty file and whitespace-only file
    run_e2e_case("empty_file", "", 4, 2, tmpdir)
    run_e2e_case("whitespace_only", "   \n\t \t\n\n", 4, 2, tmpdir)

    # Scientific notation, negative, decimal, leading/trailing dot forms
    run_e2e_case("sci_and_formats", "\n  -3e-1  1.2e-3\t+2.0E1 .5 3. -0.0 1e100 -1e100 \n", 4, 2, tmpdir)

    # Invalid inputs (must fail non-zero and report physical line number)
    invalid_cases = [
        ("bad_nan", "\n\n1.0 NaN 2.0\n", "3"),
        ("bad_inf", "1.0 Infinity\n", "1"),
        ("bad_hex", "1.0\n0x10\n", "2"),
        ("bad_suffix", "12abc\n", "1"),
        ("bad_dot", ".\n", "1"),
        ("bad_exp", "1e+\n", "1"),
        ("over_1e100", "\n2e100\n", "2"),
        ("overflow", "1e500\n", "1"),
        ("underflow", "1e-500\n", "1"),
        ("over_100k", " ".join(["1"] * 100001) + "\n", "1"),
    ]
    for cname, content, expected_line in invalid_cases:
        f = tmpdir / f"{cname}.txt"
        f.write_text(content, encoding="utf-8")
        res = run_cmd([str(f), "4", "2"], cwd=tmpdir)
        assert res.returncode != 0, f"[{cname}] unexpectedly succeeded"
        assert expected_line in res.stderr, f"[{cname}] stderr missing physical line {expected_line}: {res.stderr}"

    # Valid 2-argument invocation (custom W with default C=4)
    valid_f = tmpdir / "cli_ok.txt"
    cli_ok_text = "1 2 3 4 5 6 7 8\n"
    valid_f.write_text(cli_ok_text, encoding="utf-8")
    out_file = tmpdir / "output.txt"
    if out_file.exists():
        out_file.unlink()
    res_two_args = run_cmd([str(valid_f), "4"], cwd=tmpdir)
    assert res_two_args.returncode == 0, f"2-arg CLI failed: {res_two_args.stderr}"
    verify_output_matches_reference(
        out_file.read_text(encoding="utf-8"),
        reference_pipeline(cli_ok_text, 4),
        4,
    )

    # Invalid CLI arguments
    for bad_args in [
        [],
        [""],
        [str(tmpdir / "does_not_exist.txt")],
        [str(valid_f), "1"],
        [str(valid_f), "44101"],
        [str(valid_f), "+10"],
        [str(valid_f), "10.5"],
        [str(valid_f), "10abc"],
        [str(valid_f), "10", "0"],
        [str(valid_f), "10", "5"],
        [str(valid_f), "10", "2", "99"],
    ]:
        res = run_cmd(bad_args, cwd=tmpdir)
        assert res.returncode != 0, f"Bad CLI args {bad_args} unexpectedly succeeded"


def test_group2_outlier_detection(tmpdir: Path):
    # Lengths 1, 49, 50 (no outliers), 51 (0 and 50 outliers), 100 (0 and 99 outliers), plus threshold equality
    eq_row = ["0", "0"] + [str(i) for i in range(1, 97)] + ["99", "99"]
    assert len(eq_row) == 100
    lines = [
        "10",
        " ".join(str(i) for i in range(49)),
        " ".join(str(i) for i in range(50)),
        " ".join(str(i) for i in range(51)),
        " ".join(str(i) for i in range(100)),
        " ".join(eq_row),
    ]
    run_e2e_case("group2_outliers", "\n".join(lines) + "\n", 10, 4, tmpdir)


def test_group3_normalization(tmpdir: Path):
    # Constant array, positive & negative, outlier + trailing tail participation in min/max
    lines = [
        "5 5 5 5 5 5 5 5",
        "-10.0 -2.5 0.0 2.5 10.0",
        # W=4: 6 items -> trailing 2 items contain global min (-50) and global max (50)!
        "0 10 20 30 -50 50",
    ]
    run_e2e_case("group3_norm", "\n".join(lines) + "\n", 4, 2, tmpdir)


def test_group4_window_boundaries(tmpdir: Path):
    w = 10
    lines = [
        " ".join(str(i) for i in range(w - 1)),  # K = 0
        " ".join(str(i) for i in range(w)),      # K = 1
        " ".join(str(i) for i in range(w + 1)),  # K = 1 (1 dropped)
        " ".join(str(i) for i in range(2 * w)),  # K = 2
    ]
    run_e2e_case("group4_boundaries", "\n".join(lines) + "\n", w, 4, tmpdir)

    # K = 0 -> no worker at all: rows of 40,000 values with the default W = 44100.
    k0 = tmpdir / "group4_k0.txt"
    k0.write_text("\n".join(" ".join(str((i + r) % 89) for i in range(40000)) for r in range(5)) + "\n",
                  encoding="utf-8")
    obs = run_observed([str(k0)], tmpdir)
    assert obs["rc"] == 0, obs["stderr"]
    assert not obs["workers"], f"K=0 rows created {len(obs['workers'])} worker(s)"
    out_lines = (tmpdir / "output.txt").read_text(encoding="utf-8").splitlines()
    assert out_lines == [f"ROW {r} 0" for r in range(5)], "K=0 rows must produce only ROW <seq> 0"


def test_group5_outlier_repair_rules(tmpdir: Path):
    # 1. Consecutive outliers (verify repaired outlier isn't reused): W=4, n=100
    # Indices 0..3: [0.0, -1000.0, +1000.0, 50.0], indices 4..99 in [0..50]
    row_consec = [0.0, -1000.0, 1000.0, 50.0] + [float(i % 51) for i in range(96)]
    run_e2e_case("group5_consec", " ".join(str(v) for v in row_consec) + "\n", 4, 2, tmpdir)

    # 2. No healthy neighbor in window 0 (W=2, n=100): indices 0=-1000, 1=+1000, 2..99 in [0..50]
    row_no_healthy = [-1000.0, 1000.0] + [float(i % 51) for i in range(98)]
    run_e2e_case("group5_no_healthy", " ".join(str(v) for v in row_no_healthy) + "\n", 2, 2, tmpdir)

    # 3. Single healthy neighbor & no cross-window neighbor: W=4, n=100
    # Window 0: [10.0, 20.0, 30.0, 1000.0] (rightmost is outlier; window 1 starts with 40.0 which must NOT be used!)
    # Window 1: [40.0, 10.0, 20.0, 30.0], rest in [0..50], plus one low outlier -1000.0 at index 8
    row_edge = [10.0, 20.0, 30.0, 1000.0, 40.0, 10.0, 20.0, 30.0, -1000.0] + [float(i % 51) for i in range(91)]
    assert len(row_edge) == 100
    run_e2e_case("group5_edge_window", " ".join(str(v) for v in row_edge) + "\n", 4, 4, tmpdir)


def test_group6_and_7_workers_large_and_ordering(tmpdir: Path):
    # Group 6: Many chunks (> C) with C=4 and small W=10 -> 20 chunks in 5 batches
    row_many = " ".join(f"{(i % 37) - 18:.3f}" for i in range(200)) + "\n"
    run_e2e_case("group6_many_chunks", row_many, 10, 4, tmpdir)

    # Group 6 (process level): rows of 100,000 values, W=2000 -> 50 windows per row.
    # Window 0 of every row consists only of outliers (+-1000), so its worker does far
    # more repair work than the others: later workers of the same batch finish first.
    w = 2000
    rows = []
    for r in range(3):
        head = [(-1000.0 if i % 2 == 0 else 1000.0) for i in range(w)]
        tail = [float((i * 7 + r) % 101) for i in range(100000 - w)]
        rows.append(" ".join(f"{v:g}" for v in head + tail))
    text = "\n".join(rows) + "\n"
    big = tmpdir / "group6_process.txt"
    big.write_text(text, encoding="utf-8")
    expected = reference_pipeline(text, w)
    total_windows = 3 * (100000 // w)

    for c in (1, 2, 4):
        out_file = tmpdir / "output.txt"
        if out_file.exists():
            out_file.unlink()
        obs = run_observed([str(big), str(w), str(c)], tmpdir)
        assert obs["rc"] == 0, f"C={c}: {obs['stderr']}"
        # Never more than C un-reaped workers, and real concurrency (a full batch of C).
        assert obs["max_workers"] <= c, f"C={c}: saw {obs['max_workers']} un-reaped workers"
        assert obs["max_workers"] == c, f"C={c}: never saw {c} workers at once (no real concurrency)"
        # At most one worker per window (the exact CHUNK count is checked below).
        assert len(obs["workers"]) <= total_windows, f"C={c}: {len(obs['workers'])} workers > windows"
        # Later windows finished before earlier ones, yet the output is in window order.
        if c > 1:
            assert obs["out_of_order"], f"C={c}: out-of-order completion was not observed"
        verify_output_matches_reference(out_file.read_text(encoding="utf-8"), expected, w)
        assert not obs["leftovers"], f"C={c}: processes left after exit: {obs['leftovers']}"

    # Group 7: 100,000-element row with W=44100 (default-sized huge worker pipes) and C=4
    row_100k = " ".join(f"{((i * 17) % 1000) / 100.0 - 5.0:.4f}" for i in range(100000)) + "\n"
    run_e2e_case("group7_100k_w44100", row_100k, 44100, 4, tmpdir)
    run_e2e_case("group7_100k_w10000", row_100k, 10000, 4, tmpdir)

    # Also test the project sample input.txt if available in parent folder
    sample_input = ROOT.parent / "input.txt"
    if sample_input.exists():
        text = sample_input.read_text(encoding="utf-8")
        for w, c in [(44100, 4), (10000, 2)]:
            out_file = tmpdir / "output.txt"
            if out_file.exists():
                out_file.unlink()
            res = run_cmd([str(sample_input), str(w), str(c)], cwd=tmpdir, timeout_sec=30.0)
            assert res.returncode == 0, f"sample input.txt failed for W={w} C={c}: {res.stderr}"
            expected = reference_pipeline(text, w)
            verify_output_matches_reference(out_file.read_text(encoding="utf-8"), expected, w)


def test_group8_safe_output_on_failure(tmpdir: Path):
    out_file = tmpdir / "output.txt"
    sentinel = "EXISTING_VALID_OUTPUT_DO_NOT_OVERWRITE\n"
    out_file.write_text(sentinel, encoding="utf-8")

    bad_file = tmpdir / "bad_midway.txt"
    bad_file.write_text("1 2 3 4\n5 6 bad_token 8\n", encoding="utf-8")

    res = run_cmd([str(bad_file), "4", "2"], cwd=tmpdir)
    assert res.returncode != 0, "Expected failure on bad_token"
    assert out_file.read_text(encoding="utf-8") == sentinel, "Previous output.txt was corrupted!"
    leftover_tmps = list(tmpdir.glob("output.txt.tmp.*"))
    assert not leftover_tmps, f"Temporary files were not cleaned up: {leftover_tmps}"

    # Failure while workers are active: valid 100,000-value rows, then an invalid token.
    # Exit must be non-zero, the old output kept, no temporary file, and no stage or
    # worker process left behind (all children reaped / terminated).
    good = " ".join(str(i % 97) for i in range(100000))
    bad_late = tmpdir / "bad_late.txt"
    bad_late.write_text("\n".join([good] * 4 + ["1 2 x3 4"]) + "\n", encoding="utf-8")
    obs = run_observed([str(bad_late), "1000", "4"], tmpdir)
    assert obs["rc"] != 0, "Expected failure on invalid token after large rows"
    assert "line 5" in obs["stderr"], f"Physical line number missing: {obs['stderr']}"
    assert out_file.read_text(encoding="utf-8") == sentinel, "Previous output.txt was corrupted!"
    assert not list(tmpdir.glob("output.txt.tmp.*")), "Temporary file left after failure"
    assert not obs["leftovers"], f"Processes left after failure: {obs['leftovers']}"


def main():
    assert BIN.exists(), f"Binary not found: {BIN}"
    with tempfile.TemporaryDirectory() as tmp:
        tmpdir = Path(tmp)
        test_group1_valid_and_invalid_inputs(tmpdir)
        print("[PASS] Group 1: Valid and invalid inputs & CLI")
        test_group2_outlier_detection(tmpdir)
        print("[PASS] Group 2: Outlier detection boundaries & thresholds")
        test_group3_normalization(tmpdir)
        print("[PASS] Group 3: Min-Max normalization")
        test_group4_window_boundaries(tmpdir)
        print("[PASS] Group 4: Window boundaries (W-1, W, W+1, 2W)")
        test_group5_outlier_repair_rules(tmpdir)
        print("[PASS] Group 5: Outlier repair rules & window isolation")
        test_group6_and_7_workers_large_and_ordering(tmpdir)
        print("[PASS] Group 6 & 7: Workers, C=4 concurrency, ordering, 100k transfer")
        test_group8_safe_output_on_failure(tmpdir)
        print("[PASS] Group 8: Failure handling & safe output.txt preservation")

    print("All automated End-to-End tests passed!")
    return 0


if __name__ == "__main__":
    sys.exit(main())
