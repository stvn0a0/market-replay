#!/usr/bin/env python3
"""Compare the two order books on a generated feed and, if given, a real one.

With --commit, builds those versions from git and compares them as well, taking turns
so that a slow spell on the machine affects all of them.
"""
from argparse import ArgumentParser
from datetime import datetime, timezone
from pathlib import Path
from statistics import median
from tempfile import TemporaryDirectory
import json
import platform
import subprocess

ENGINES = ("fast", "simple")
# What a replay found, as opposed to how long it took. Older versions report fewer of these.
RESULTS = ("messages", "checksum", "stocks", "adds", "executions", "executions_first_in_line",
           "executions_at_another_price", "cancels", "deletes", "replaces", "executed_shares",
           "live_orders", "peak_live_orders")


def output(*command, **options):
    return subprocess.check_output([str(part) for part in command], text=True, **options).strip()


def build(commit, folder):
    """Builds a commit with its own Makefile and that Makefile's default flags."""
    root = Path(__file__).resolve().parent.parent
    commit = output("git", "-C", root, "rev-parse", f"{commit}^{{commit}}")
    source = folder / commit
    source.mkdir()
    archive = subprocess.Popen(["git", "-C", str(root), "archive", commit], stdout=subprocess.PIPE)
    subprocess.run(["tar", "-x", "-C", str(source)], stdin=archive.stdout, check=True)
    if archive.wait():
        raise RuntimeError(f"cannot read {commit} from git")
    log = output("make", "-C", source, "BUILD=build", "all")
    return source / "build" / "replay", {
        "commit": commit,
        "date": output("git", "-C", root, "show", "-s", "--format=%cI", commit),
        "subject": output("git", "-C", root, "show", "-s", "--format=%s", commit),
        "compile_command": next(line for line in log.splitlines() if "src/main.cpp" in line),
    }


def machine():
    cpu = platform.processor()
    if Path("/proc/cpuinfo").exists():
        cpu = next((line.split(":", 1)[1].strip() for line in Path("/proc/cpuinfo").read_text().splitlines()
                    if line.startswith("model name")), cpu)
    os_name = platform.system()
    if Path("/etc/os-release").exists():
        os_name = platform.freedesktop_os_release()["PRETTY_NAME"]
    clock = Path("/sys/devices/system/clocksource/clocksource0/current_clocksource")
    return {"cpu": cpu, "arch": platform.machine(), "os": os_name, "kernel": platform.release(),
            "clock": clock.read_text().strip() if clock.exists() else None,
            "compiler": output("c++", "--version").splitlines()[0]}


def spread(values):
    return {"min": min(values), "max": max(values),
            "range_percent_of_median": round(100 * (max(values) - min(values)) / median(values), 1)}


def compare(binaries, feed, until, trials, engines):
    def run(name, engine, *args):
        limit = ["--until", until] if until else []
        return json.loads(output(binaries[name], "book", "--input", feed, "--engine", engine, *limit, *args))

    contestants = [(name, engine) for name in binaries for engine in engines]
    # Warm the file cache and learn the results to expect; do not report this trial.
    reference = {name: run(name, engines[-1]) for name in binaries}
    plain = {contestant: [] for contestant in contestants}
    sampled = {contestant: [] for contestant in contestants}
    for trial in range(trials):
        # Every other trial goes backwards, so that nobody always goes first.
        for contestant in contestants[::-1 if trial % 2 else 1]:
            plain[contestant].append(run(*contestant))
            # One clock read before and after every message; a separate run, because it
            # slows the replay down.
            sampled[contestant].append(run(*contestant, "--sample-every", "1"))
    for (name, engine), rows in [*plain.items(), *sampled.items()]:
        for row in rows:
            for key in RESULTS:
                if row.get(key) != reference[name].get(key):
                    raise ValueError(f"inconsistent {key} in {name} {engine}: {row.get(key)}")

    summaries = {}
    for name in binaries:
        per_message = {engine: [round(row["elapsed_ns"] / row["messages"], 1) for row in plain[name, engine]]
                       for engine in engines}
        service = {engine: {key: [row["service_ns"][key] for row in sampled[name, engine]]
                            for key in ("p50", "p95", "p99", "max")} for engine in engines}
        summaries[name] = {
            "until": until, "trials": trials,
            **{key: reference[name][key] for key in RESULTS if key in reference[name]},
            "median_load_ns": median(row["load_ns"] for row in plain[name, engines[0]]),
            "median_ns_per_message": {engine: median(per_message[engine]) for engine in engines},
            "spread_ns_per_message": {engine: spread(per_message[engine]) for engine in engines},
            "ns_per_message": per_message,
            "median_service_ns": {engine: {key: median(values) for key, values in service[engine].items()}
                                  for engine in engines},
            "service_ns": service,
        }
    return summaries


def main():
    parser = ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("binary", type=Path, nargs="?")
    parser.add_argument("--commit", action="append", default=[], help="build and measure this version; repeatable")
    parser.add_argument("--engine", action="append", choices=ENGINES, help="only this book; default: both")
    parser.add_argument("--events", type=int, default=1_000_000)
    parser.add_argument("--trials", type=int, default=7)
    parser.add_argument("--feed", type=Path, help="unpacked Nasdaq ITCH 5.0 file")
    parser.add_argument("--until", help="stop the real feed after this time, HH:MM:SS")
    parser.add_argument("--note", action="append", default=[], help="a remark to save with the results")
    args = parser.parse_args()
    if args.trials < 1 or not 1 <= args.events <= 5_000_000:
        parser.error("need at least one trial and 1..5000000 events")
    if bool(args.binary) == bool(args.commit):
        parser.error("give either a binary or one or more --commit")
    engines = args.engine or list(ENGINES)

    with TemporaryDirectory() as folder:
        versions = {}
        if args.binary:
            binaries = {"replay": args.binary.resolve()}
        else:
            built = [build(commit, Path(folder)) for commit in args.commit]
            binaries = {info["commit"][:7]: binary for binary, info in built}
            versions = {info["commit"][:7]: info for _, info in built}
        generated = Path(folder) / "generated.itch"
        with generated.open("wb") as file:
            subprocess.run([str(next(iter(binaries.values()))), "generate", "--format", "itch",
                            "--events", str(args.events), "--seed", "42"], check=True, stdout=file)
        started = datetime.now(timezone.utc)
        feeds = {"generated": compare(binaries, generated, None, args.trials, engines)}
        if args.feed:
            feeds["real"] = compare(binaries, args.feed, args.until, args.trials, engines)
        finished = datetime.now(timezone.utc)

    result = {"started": started.isoformat(timespec="seconds"), "finished": finished.isoformat(timespec="seconds"),
              "machine": machine(), "notes": args.note}
    if args.feed:
        result["real_feed"] = {"file": args.feed.name, "bytes": args.feed.stat().st_size, "until": args.until}
    if args.binary:
        result.update({feed: summaries["replay"] for feed, summaries in feeds.items()})
    else:
        result["versions"] = {name: {**versions[name], **{feed: summaries[name] for feed, summaries in feeds.items()}}
                              for name in binaries}
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
