#!/usr/bin/env python3
"""Prepare three disjoint samples of real bundled bytecode without analyzer output.

Select artifacts, then inventory every function. This does not select a fixed
number of functions or generate semantic labels. Package code is never executed.
"""
from __future__ import annotations

import argparse
import collections
import hashlib
import json
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[3]
BASE = ROOT / "benchmarks/real_bytecode_accuracy/artifact"
SEED = "CPyGraph-real-bytecode-accuracy-v1"
VERSIONS = {"3.10", "3.11", "3.12", "3.13", "3.14"}


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def save(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, indent=2, sort_keys=True) + "\n")


def rank(path):
    return hashlib.sha256((SEED + "\0" + path).encode()).hexdigest()


def functions(decoded):
    return [c for c in decoded["codes"] if c["flags"] & 2]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cpython-root", required=True, type=Path,
                        help="directory containing cpython-VERSION/bin/python")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if args.output.exists():
        parser.error("Use a fresh output directory.")
    inventory_path = BASE / "sampling/inputs/inventory.jsonl"
    rows = [json.loads(line) for line in inventory_path.read_text().splitlines()]
    grouped = collections.defaultdict(list)
    for row in rows:
        if row["python_version"] in VERSIONS:
            grouped[row["package"]].append(row)
    package_order = sorted(grouped, key=lambda p: (-sum(r["size_bytes"] for r in grouped[p]), p))
    samples = [{"id": f"sample-{i:02}", "status": "artifact_selection_fixed_function_annotation_pending",
                "artifacts": []} for i in range(1, 4)]
    package_records = []
    worker = Path(__file__).with_name("decode.py")
    decoded_packages = {}
    for package in package_order:
        counts = collections.Counter(r["python_version"] for r in grouped[package])
        version = max(counts, key=lambda v: (counts[v], tuple(map(int, v.split(".")))))
        inputs = [r for r in grouped[package] if r["python_version"] == version]
        interpreter = args.cpython_root / f"cpython-{version}/bin/python"
        decoded = json.loads(subprocess.run(
            [str(interpreter), str(worker), "--decode-worker"], input=json.dumps(inputs),
            text=True, capture_output=True, check=True, timeout=120).stdout)
        eligible = sorted((f for f in decoded if functions(f)),
                          key=lambda f: rank(f["input"]["relative_path"]))
        if not eligible:
            raise ValueError(f"{package}: no function-containing file; revise the package allocation")
        decoded_packages[package] = eligible
        package_records.append({"package": package, "python_version": version,
                                "supported_files": len(grouped[package]),
                                "supported_bytes": sum(r["size_bytes"] for r in grouped[package]),
                                "runtime_files": len(inputs), "eligible_files": len(eligible),
                                "eligible_file_order": [f["input"]["relative_path"] for f in eligible]})
    # Cover the eleven packages once, then repeat only four to fill fifteen
    # package slots. Round-robin allocation spreads size ranks across samples.
    if len(package_order) != 11:
        raise ValueError("This frozen selection expects eleven packages; revise the design for a new corpus")
    slots = package_order + package_order[:4]
    memberships = [slots[index::3] for index in range(3)]
    used = collections.Counter()
    for sample, members in zip(samples, memberships):
        sample["packages"] = members
        allocation = {p: min(2, len(decoded_packages[p]) - used[p]) for p in members}
        if not all(allocation.values()):
            raise ValueError("No unused file available for a selected package")
        # Singleton packages contribute one file. Fill their spare file slots
        # from the largest member with capacity.
        while sum(allocation.values()) < 10:
            for package in package_order:
                if package in members and used[package] + allocation[package] < len(decoded_packages[package]):
                    allocation[package] += 1
                    break
            else:
                raise ValueError("Insufficient distinct artifacts to fill the sample")
        for package in members:
            selected = decoded_packages[package][used[package]:used[package] + allocation[package]]
            used[package] += allocation[package]
            for file in selected:
                append_artifact(sample, file, package, args.output)
    manifest = {
        "schema_version": 3, "status": "artifact_samples_prepared_ground_truth_pending",
        "seed": SEED, "inventory_sha256": sha(inventory_path),
        "scripts": {f"experiments/rq1/real_bytecode_accuracy/{p.name}": sha(p)
                    for p in (Path(__file__), worker)},
        "supported_files": sum(len(v) for v in grouped.values()), "supported_packages": len(grouped),
        "selection_rule": {
            "packages": "sort all eleven by supported pyc bytes descending; append the first four; assign the fifteen slots round-robin to three samples",
            "runtime": "most supported files per package; ties by highest version",
            "eligibility": "at least one code object with CO_NEWLOCALS; no function-size or function-count threshold",
            "artifacts": "two unused seeded SHA256-ranked files per member where available; fill singleton shortfalls from the largest member with remaining files; process samples in order",
            "overlap": "different five-package sets cover all eleven packages; four packages recur twice; no artifact recurs",
            "functions": "inventory all function code objects; function/query selection is pending, with no fixed function quota",
        },
        "package_ranking": [{"package": p, "supported_files": len(grouped[p]),
                             "supported_bytes": sum(r["size_bytes"] for r in grouped[p])} for p in package_order],
        "selected_packages": package_records,
        "package_memberships": {s["id"]: s["packages"] for s in samples},
        "samples": [s["id"] for s in samples],
    }
    save(args.output / "selection.json", manifest)
    lines = ["# Real-bytecode sample inventory", "",
             "These counts describe functions present in the sampled files, not selected or scored queries.", "",
             "| Sample | Packages | Files | All functions | Synchronous functions | Async functions |",
             "|---|---:|---:|---:|---:|---:|"]
    summaries = []
    for sample in samples:
        fs = [f for a in sample["artifacts"] for f in a["function_inventory"]]
        async_count = sum(f["async_limitation"] for f in fs)
        sample["inventory_counts"] = {"packages": len({a["package"] for a in sample["artifacts"]}),
                                      "artifacts": len(sample["artifacts"]), "functions": len(fs),
                                      "synchronous_functions": len(fs) - async_count,
                                      "async_functions": async_count}
        summaries.append({"sample": sample["id"], **sample["inventory_counts"]})
        lines.append(f"| {sample['id']} | 5 | 10 | {len(fs)} | {len(fs)-async_count} | {async_count} |")
        save(args.output / "samples" / (sample["id"] + ".json"), sample)
    lines += ["", "| Sample | Package membership |", "|---|---|"]
    for sample in samples:
        lines.append(f"| {sample['id']} | " + ", ".join(p.split('/')[1] for p in sample["packages"]) + " |")
    lines += ["", "The samples use different five-package sets covering all eleven eligible packages.",
              "Four packages recur twice; no file recurs. This is the minimum package overlap for fifteen slots.",
              "Function selection, semantic annotation, author review, and accuracy runs remain pending.", ""]
    (args.output / "sample-summary.md").write_text("\n".join(lines))
    print(json.dumps(summaries, sort_keys=True))


def append_artifact(sample, file, package, output):
    row = file["input"]
    cid = f"real.{package.split('/')[1]}.{row['sha256'][:12]}"
    function_inventory = [{
        **{k: c[k] for k in ("id", "qualified_name", "first_line", "instruction_count", "flags")},
        "async_limitation": bool(c["flags"] & (128 | 512)),
        "annotation_status": "pending_function_selection",
    } for c in functions(file)]
    sample["artifacts"].append({
        "case": cid, "package": package, "python_version": row["python_version"],
        "path": row["path"], "relative_path": row["relative_path"],
        "sha256": row["sha256"], "size_bytes": row["size_bytes"],
        "function_inventory": function_inventory,
        "disassembly": f"disassembly/{cid}.json",
    })
    save(output / "disassembly" / (cid + ".json"), file)


if __name__ == "__main__":
    main()
