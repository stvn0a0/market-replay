#!/usr/bin/env python3
"""Benchmark the public CLI. No dependencies outside Python 3's standard library."""
from argparse import ArgumentParser
from pathlib import Path
from statistics import median
from tempfile import TemporaryDirectory
import json
import platform
import subprocess


def feed(binary, path, count):
    with path.open("wb") as output:
        subprocess.run([binary, "generate", "--events", str(count), "--seed", "42"],
                       check=True, stdout=output)


def run(binary, path, *args):
    output = subprocess.check_output([binary, "run", "--input", str(path), *args])
    return json.loads(output)


def validate(row, reference):
    for key in ("events", "checksum", "symbols", "bid_changes",
                "max_spread_ticks", "final_displayed_size"):
        if row[key] != reference[key]:
            raise ValueError(f"inconsistent {key}: {row[key]} vs {reference[key]}")
    if row["events_per_second"] is None:
        raise ValueError("timer did not advance; use a larger dataset")
    for name in ("service_ns", "dispatch_lag_ns"):
        summary = row[name]
        if summary is not None:
            if not (0 <= summary["p50"] <= summary["p95"] <= summary["p99"] <= summary["max"]):
                raise ValueError(f"unordered {name}: {summary}")


def benchmark(binary, folder, count, repeats):
    big, small, packed = folder / "big.csv", folder / "small.csv", folder / "big.bin"
    feed(binary, big, count)
    subprocess.run([binary, "convert", "--input", str(big), "--output", str(packed)], check=True)
    reference = run(binary, big)  # warm file cache; do not report this trial
    if reference["events"] != count:
        raise ValueError("event count mismatch")
    run(binary, packed)
    # Alternate the formats, so that a slow spell on the machine affects both.
    pairs = [(run(binary, big), run(binary, packed)) for _ in range(repeats)]
    fast, from_binary = [list(rows) for rows in zip(*pairs)]
    profile = run(binary, big, "--sample-every", "1")
    if profile["service_ns"]["samples"] != count:
        raise ValueError("missing service observations")
    for row in fast + from_binary + [profile]:
        validate(row, reference)

    # Use a short, distinct fixture for pacing. Check against its own fast pass.
    feed(binary, small, 2000)
    baseline = run(binary, small)
    cases = [(speed, wait) for speed in ("1", "10") for wait in ("sleep", "hybrid")]
    lags = {case: [] for case in cases}
    for _ in range(repeats):
        for speed, wait in cases:
            row = run(binary, small, "--mode", "paced", "--speed", speed, "--wait", wait)
            validate(row, baseline)
            if row["wait"] != wait or row["dispatch_lag_ns"]["samples"] != 2000:
                raise ValueError("missing dispatch observations")
            lags[speed, wait].append(row["dispatch_lag_ns"])
    paced = [{
        "speed": speed, "wait": wait, "events_per_trial": 2000, "trials": repeats,
        "median_dispatch_lag_ns": {key: median(lag[key] for lag in lags[speed, wait])
                                   for key in ("p50", "p95", "p99", "max")},
        "dispatch_lag_ns": lags[speed, wait],
    } for speed, wait in cases]

    rates = [row["events_per_second"] for row in fast]
    loads = [row["load_ns"] for row in fast]
    binary_loads = [row["load_ns"] for row in from_binary]
    return {
        "os": platform.system(), "arch": platform.machine(), "seed": 42,
        "fast": {
            "events_per_trial": count, "trials": repeats, "checksum": reference["checksum"],
            "events_per_second": rates, "median_events_per_second": median(rates),
            "median_load_ns": median(loads), "elapsed_ns": [row["elapsed_ns"] for row in fast],
            "load_ns": loads,
            "median_binary_load_ns": median(binary_loads), "binary_load_ns": binary_loads,
        },
        "instrumented": profile,
        "paced": paced,
    }


def main():
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("--events", type=int, default=1_000_000)
    parser.add_argument("--trials", type=int, default=7)
    args = parser.parse_args()
    if args.trials < 1 or not 1 <= args.events <= 5_000_000:
        parser.error("need at least one trial and 1..5000000 events")
    with TemporaryDirectory() as folder:
        result = benchmark(str(args.binary.resolve()), Path(folder), args.events, args.trials)
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
