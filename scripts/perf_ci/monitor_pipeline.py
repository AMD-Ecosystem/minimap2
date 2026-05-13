#!/usr/bin/env python3
"""
monitor_pipeline.py — poll SLURM job states and push live status to the dashboard.

Usage:
    python3 monitor_pipeline.py <jobs_file>
    python3 monitor_pipeline.py <jobs_file> --interval 120

The jobs file is a key=value text file written by submit.sh:
    RUN_TAG=20260512T235626Z
    DATA_DIR=/home/.../minimap2-perf-tracking
    build_mi300x=301113
    build_mi355x=301114
    bench_mi300x=301115
    bench_mi355x=301116
    publish=301117

Polls every POLL_INTERVAL seconds. On each state change, updates
dashboard/pipeline_status.json in DATA_DIR and pushes to perf-tracking-dashboard.
Exits when all jobs reach a terminal state.

Run this inside a tmux/screen session on ctr2-alola-login-01 so it survives
SSH disconnects.
"""

import argparse
import json
import os
import signal
import subprocess
import sys
import time
from datetime import datetime, timezone
from pathlib import Path

TERMINAL = frozenset([
    "COMPLETED", "FAILED", "CANCELLED", "TIMEOUT",
    "NODE_FAIL", "OUT_OF_MEMORY",
])

# Job keys in the order they appear in the pipeline
KNOWN_JOBS = ["build_mi300x", "build_mi355x", "bench_mi300x", "bench_mi355x", "publish"]

JOB_DISPLAY = {
    "build_mi300x": "Build MI300X",
    "build_mi355x": "Build MI355X",
    "bench_mi300x": "Bench MI300X",
    "bench_mi355x": "Bench MI355X",
    "publish":      "Publish",
}

STATUS_FILE_REL = "dashboard/pipeline_status.json"
MAX_RUNS = 20  # cap history in pipeline_status.json


# ── SLURM queries ────────────────────────────────────────────────────────────

def query_job(job_id: str) -> tuple[str, str | None]:
    """Return (state, elapsed) for a SLURM job. squeue first, then sacct."""
    if not job_id:
        return "N/A", None

    # squeue — job still active (PENDING or RUNNING)
    try:
        out = subprocess.check_output(
            ["squeue", "-j", job_id, "-h", "-o", "%T|||%M"],
            text=True, stderr=subprocess.DEVNULL,
        ).strip()
        if out:
            state, _, elapsed = out.partition("|||")
            return state.strip(), elapsed.strip() or None
    except subprocess.CalledProcessError:
        pass

    # sacct — job finished
    try:
        out = subprocess.check_output(
            ["sacct", "-j", job_id, "-X", "--noheader", "--format=State,Elapsed"],
            text=True, stderr=subprocess.DEVNULL,
        ).strip()
        if out:
            parts = out.split()
            # sacct sometimes appends "+" to state (e.g. "RUNNING+")
            return parts[0].rstrip("+"), (parts[1] if len(parts) > 1 else None)
    except (subprocess.CalledProcessError, FileNotFoundError):
        pass

    return "UNKNOWN", None


# ── Pipeline state derivation ────────────────────────────────────────────────

def derive_pipeline_state(jobs: dict) -> str:
    states = {info["state"] for info in jobs.values() if info["state"] != "N/A"}
    hard_fail = {"FAILED", "CANCELLED", "TIMEOUT", "NODE_FAIL", "OUT_OF_MEMORY"}

    if jobs.get("publish", {}).get("state") == "COMPLETED":
        # Publish completed — check if any upstream bench failed
        return "partial" if states & hard_fail else "completed"
    if states & hard_fail:
        return "failed"
    if "RUNNING" in states:
        return "running"
    if all(s in ("COMPLETED", "N/A") for s in states):
        # All non-N/A jobs completed but publish hasn't run yet → still running
        return "running"
    return "pending"


# ── Status file I/O ──────────────────────────────────────────────────────────

def load_status(path: Path) -> dict:
    if path.exists():
        try:
            with open(path) as f:
                return json.load(f)
        except (json.JSONDecodeError, OSError):
            pass
    return {"updated_at": None, "runs": []}


def save_status(path: Path, data: dict) -> None:
    tmp = path.with_suffix(".tmp")
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(tmp, "w") as f:
        json.dump(data, f, indent=2)
    tmp.replace(path)


def update_run_entry(status: dict, run_tag: str, jobs: dict,
                     pipeline_state: str, comparison_status: str | None,
                     git_commit: str | None) -> None:
    """Upsert the run entry for run_tag in status['runs'] (newest first)."""
    now = datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    status["updated_at"] = now

    entry = {
        "run_tag": run_tag,
        "submitted_at": _run_tag_to_iso(run_tag),
        "git_commit": git_commit,
        "pipeline_state": pipeline_state,
        "comparison_status": comparison_status,
        "jobs": jobs,
    }

    # Replace existing entry or prepend
    runs = status.get("runs", [])
    for i, r in enumerate(runs):
        if r.get("run_tag") == run_tag:
            runs[i] = entry
            return
    runs.insert(0, entry)
    status["runs"] = runs[:MAX_RUNS]


def _run_tag_to_iso(tag: str) -> str:
    """Convert '20260512T235626Z' to '2026-05-12T23:56:26Z'."""
    try:
        dt = datetime.strptime(tag, "%Y%m%dT%H%M%SZ")
        return dt.strftime("%Y-%m-%dT%H:%M:%SZ")
    except ValueError:
        return tag


# ── Git operations ───────────────────────────────────────────────────────────

def git_push(data_dir: Path, message: str) -> bool:
    """Stage, commit, and push pipeline_status.json. Returns True on success."""
    rel = STATUS_FILE_REL
    try:
        subprocess.run(
            ["git", "-C", str(data_dir), "add", rel],
            check=True, capture_output=True,
        )
        # Only commit if there are staged changes
        diff = subprocess.run(
            ["git", "-C", str(data_dir), "diff", "--cached", "--quiet"],
            capture_output=True,
        )
        if diff.returncode == 0:
            return True  # nothing changed, skip push

        # Pull latest before committing to avoid diverge
        subprocess.run(
            ["git", "-C", str(data_dir), "pull", "--rebase", "origin",
             "perf-tracking-dashboard"],
            check=True, capture_output=True,
        )
        subprocess.run(
            ["git", "-C", str(data_dir), "commit", "-m", message],
            check=True, capture_output=True,
        )
        subprocess.run(
            ["git", "-C", str(data_dir), "push", "origin", "perf-tracking-dashboard"],
            check=True, capture_output=True,
        )
        return True
    except subprocess.CalledProcessError as e:
        print(f"  WARNING: git operation failed: {e}", file=sys.stderr)
        return False


# ── Comparison status lookup ─────────────────────────────────────────────────

def read_comparison_status(data_dir: Path, run_tag: str) -> str | None:
    """Read comparison_status from benchmark_history.json for this run."""
    history_path = data_dir / "dashboard" / "benchmark_history.json"
    if not history_path.exists():
        return None
    try:
        with open(history_path) as f:
            history = json.load(f)
        # history is a list of records; find one where run_tag matches
        # (publish_job.sh sets run_tag in each record)
        for record in reversed(history):
            if record.get("run_tag") == run_tag:
                return record.get("comparison_status")
    except (json.JSONDecodeError, OSError, KeyError):
        pass
    return None


# ── Main polling loop ────────────────────────────────────────────────────────

def fmt_state(state: str, elapsed: str | None) -> str:
    suffix = f" ({elapsed})" if elapsed else ""
    return f"{state}{suffix}"


def poll_and_report(job_ids: dict, data_dir: Path, run_tag: str,
                    interval: int) -> None:
    """Main loop: poll every interval seconds until all jobs terminal."""
    status_path = data_dir / STATUS_FILE_REL
    prev_states: dict[str, str] = {}
    git_commit: str | None = None
    comparison_status: str | None = None

    def handle_sigint(sig, frame):
        print("\nInterrupted — final status push...")
        _do_push(status_path, data_dir, job_ids, run_tag, git_commit,
                 comparison_status, force=True)
        sys.exit(0)

    signal.signal(signal.SIGINT, handle_sigint)

    print(f"Monitoring run: {run_tag}")
    print(f"Jobs: {', '.join(f'{k}={v}' for k,v in job_ids.items() if v)}")
    print(f"Poll interval: {interval}s  |  Status file: {status_path}")
    print("-" * 60)

    while True:
        now_str = datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
        jobs: dict[str, dict] = {}
        changed = False

        for key in KNOWN_JOBS:
            job_id = job_ids.get(key, "")
            if not job_id:
                jobs[key] = {"id": None, "state": "N/A", "elapsed": None}
                continue
            state, elapsed = query_job(job_id)
            jobs[key] = {"id": job_id, "state": state, "elapsed": elapsed}
            if prev_states.get(key) != state:
                changed = True
                prev_states[key] = state

        pl_state = derive_pipeline_state(jobs)

        # After publish completes, read comparison status from history
        if (jobs.get("publish", {}).get("state") == "COMPLETED"
                and comparison_status is None):
            comparison_status = read_comparison_status(data_dir, run_tag)
            if comparison_status:
                changed = True

        # Print summary line
        print(f"[{now_str}] {pl_state.upper()}", end="  ")
        for key in KNOWN_JOBS:
            info = jobs[key]
            if info["state"] == "N/A":
                continue
            label = JOB_DISPLAY.get(key, key)
            print(f"{label}:{fmt_state(info['state'], info['elapsed'])}", end="  ")
        if comparison_status:
            print(f"Comparison:{comparison_status}", end="")
        print()

        # Push if anything changed
        if changed:
            _do_push(status_path, data_dir, jobs, run_tag, git_commit,
                     comparison_status, force=False, pl_state=pl_state)

        # Exit when all terminal
        active = [k for k in KNOWN_JOBS
                  if jobs.get(k, {}).get("state") not in TERMINAL | {"N/A", None}]
        if not active:
            print(f"\nAll jobs terminal. Final state: {pl_state.upper()}")
            _do_push(status_path, data_dir, jobs, run_tag, git_commit,
                     comparison_status, force=True, pl_state=pl_state)
            print("Done.")
            return

        time.sleep(interval)


def _do_push(status_path: Path, data_dir: Path, jobs: dict, run_tag: str,
             git_commit: str | None, comparison_status: str | None,
             force: bool, pl_state: str | None = None) -> None:
    if pl_state is None:
        pl_state = derive_pipeline_state(jobs)
    status = load_status(status_path)
    update_run_entry(status, run_tag, jobs, pl_state, comparison_status, git_commit)
    save_status(status_path, status)
    msg = f"monitor: update pipeline status {run_tag} ({pl_state})"
    ok = git_push(data_dir, msg)
    if ok:
        print(f"  → Pushed: {msg}")


# ── Entry point ──────────────────────────────────────────────────────────────

def read_jobs_file(path: Path) -> dict:
    result = {}
    with open(path) as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            key, _, val = line.partition("=")
            result[key.strip()] = val.strip()
    return result


def main() -> None:
    parser = argparse.ArgumentParser(
        description="Poll SLURM pipeline status and push to dashboard.",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=__doc__,
    )
    parser.add_argument("jobs_file", type=Path,
                        help="Path to .jobs file written by submit.sh")
    parser.add_argument("-i", "--interval", type=int, default=300,
                        help="Poll interval in seconds (default: 300)")
    args = parser.parse_args()

    if not args.jobs_file.exists():
        print(f"ERROR: jobs file not found: {args.jobs_file}", file=sys.stderr)
        sys.exit(1)

    cfg = read_jobs_file(args.jobs_file)

    run_tag = cfg.get("RUN_TAG") or cfg.get("run_tag")
    data_dir = Path(cfg.get("DATA_DIR") or cfg.get("data_dir", ""))
    if not run_tag:
        print("ERROR: RUN_TAG not found in jobs file", file=sys.stderr)
        sys.exit(1)
    if not data_dir or not data_dir.exists():
        print(f"ERROR: DATA_DIR not found or missing: {data_dir}", file=sys.stderr)
        sys.exit(1)

    job_ids = {k: cfg[k] for k in KNOWN_JOBS if k in cfg}

    poll_and_report(job_ids, data_dir, run_tag, args.interval)


if __name__ == "__main__":
    main()
