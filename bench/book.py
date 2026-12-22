#!/usr/bin/env python3
"""Compare the two order books on a generated feed and, if given, a real one."""
from argparse import ArgumentParser
from pathlib import Path
from statistics import median
from tempfile import TemporaryDirectory
import json
import platform
import subprocess

RESULTS = ("messages", "checksum", "stocks", "adds", "executions", "executions_first_in_line",
           "executions_at_another_price", "cancels", "deletes", "replaces", "executed_shares",
           "live_orders", "peak_live_orders")


def compare(binary, feed, until, trials):
    def run(engine, *args):
        limit = ["--until", until] if until else []
        return json.loads(subprocess.check_output(
            [binary, "book", "--input", str(feed), "--engine", engine, *limit, *args]))

    reference = run("simple")  # warm file cache; do not report this trial
    # Alternate the books, so that a slow spell on the machine affects both.
    rows = {"fast": [], "simple": []}
    for _ in range(trials):
        for engine in rows:
            rows[engine].append(run(engine))
    # One clock read before and after every message; a separate run, because it slows
    # the replay down.
    sampled = {engine: run(engine, "--sample-every", "1") for engine in rows}
    for row in rows["fast"] + rows["simple"] + list(sampled.values()):
        for key in RESULTS:
            if row[key] != reference[key]:
                raise ValueError(f"inconsistent {key}: {row[key]} vs {reference[key]}")

    per_message = {engine: [row["elapsed_ns"] / row["messages"] for row in rows[engine]] for engine in rows}
    return {
        "until": until, "trials": trials, **{key: reference[key] for key in RESULTS},
        "median_load_ns": median(row["load_ns"] for row in rows["fast"]),
        "median_ns_per_message": {engine: round(median(per_message[engine]), 1) for engine in rows},
        "ns_per_message": {engine: [round(x, 1) for x in per_message[engine]] for engine in rows},
        "service_ns": {engine: sampled[engine]["service_ns"] for engine in rows},
    }


def main():
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("--events", type=int, default=1_000_000)
    parser.add_argument("--trials", type=int, default=7)
    parser.add_argument("--feed", type=Path, help="unpacked Nasdaq ITCH 5.0 file")
    parser.add_argument("--until", help="stop the real feed after this time, HH:MM:SS")
    args = parser.parse_args()
    if args.trials < 1 or not 1 <= args.events <= 5_000_000:
        parser.error("need at least one trial and 1..5000000 events")
    binary = str(args.binary.resolve())
    result = {"os": platform.system(), "arch": platform.machine()}
    with TemporaryDirectory() as folder:
        feed = Path(folder) / "generated.itch"
        with feed.open("wb") as output:
            subprocess.run([binary, "generate", "--format", "itch", "--events", str(args.events),
                            "--seed", "42"], check=True, stdout=output)
        result["generated"] = compare(binary, feed, None, args.trials)
    if args.feed:
        result["real"] = compare(binary, args.feed, args.until, args.trials)
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
