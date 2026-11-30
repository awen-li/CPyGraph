#!/usr/bin/env python3
"""Audit opcode changes for R2.C1 against the archived evaluation headers.

Run from any directory. This reads interpreter metadata and retained artifacts;
it does not rerun CPyGraph or modify archived experiment results.
"""

import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess


ROOT = Path(__file__).resolve().parents[2]
PAPER = ROOT / "CPyGraph-paper"
AUDIT = ROOT / "experiments/audits"
VERSIONS = ("3.10", "3.11", "3.12", "3.13", "3.14")
ARCHIVE_REVISION = "cc8e9c0"


def git(*args):
    return subprocess.check_output(["git", *args], cwd=ROOT, text=True).strip()


def digest(data):
    return hashlib.sha256(data).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cpython-root", type=Path,
                        default=ROOT / "builds/cpython-venvs")
    args = parser.parse_args()
    summary_path = ROOT / "experiments/results/rq2-cc8e9c0/summary.json"
    summary = json.loads(summary_path.read_text())
    archived_metrics = {row["cpython"]: row
                        for row in summary["adapter_extension_metrics"]}
    audit = {
        "code_revision": git("rev-parse", "HEAD"),
        "archived_evaluation_revision": git("rev-parse", ARCHIVE_REVISION),
        "archived_summary": str(summary_path.relative_to(ROOT)),
        "archived_summary_sha256": digest(summary_path.read_bytes()),
        "population": "Names in opcode.opmap with numeric codes 0 through 255",
        "addition_removal_denominator": "Union of names in adjacent releases",
        "renumbering_denominator": "Intersection of names in adjacent releases",
        "versions": [], "transitions": [],
    }
    previous = None
    for version in VERSIONS:
        executable = args.cpython_root / f"cpython-{version}/bin/python"
        metadata = json.loads(subprocess.check_output([
            str(executable), "-I", "-B", "-c",
            "import json,opcode,sys; print(json.dumps({"
            "'version':sys.version,'opmap':opcode.opmap}))",
        ], text=True))
        opmap = metadata["opmap"]
        header_path = (f"cpygraph/bytecode/adapters/python"
                       f"{version.replace('.', '')}/opcodes.h")
        header = subprocess.check_output([
            "git", "show", f"{ARCHIVE_REVISION}:{header_path}"], cwd=ROOT)
        macros = {name: int(code) for name, code in re.findall(
            r"^#define CPYGRAPH_PY\d+_(\w+) (\d+)$",
            header.decode(), re.MULTILINE)}
        # Every official name and numeric code must match the evaluated headers.
        assert all(macros.get(name) == code for name, code in opmap.items())
        assert len(macros) == archived_metrics[version]["generated_opcode_entries"]
        native = {name: code for name, code in opmap.items() if 0 <= code <= 255}
        row = {
            "cpython": version, "interpreter": str(executable),
            "interpreter_version": metadata["version"],
            "interpreter_sha256": digest(executable.read_bytes()),
            "archived_header": header_path,
            "archived_header_sha256": digest(header),
            "archived_header_matches_official_opmap": True,
            "header_only_definitions": {n: c for n, c in macros.items() if n not in opmap},
            "excluded_opmap_entries": {n: c for n, c in opmap.items() if n not in native},
            "opmap": opmap, "native_opcode_count": len(native),
        }
        audit["versions"].append(row)
        if previous is not None:
            old_version, old = previous
            added = sorted(native.keys() - old.keys())
            removed = sorted(old.keys() - native.keys())
            union = old.keys() | native.keys()
            retained = old.keys() & native.keys()
            renumbered = {name: [old[name], native[name]] for name in sorted(retained)
                          if old[name] != native[name]}
            assert len(union) == len(retained) + len(added) + len(removed)
            audit["transitions"].append({
                "from": old_version, "to": version,
                "added": added, "removed": removed,
                "union_count": len(union), "retained_count": len(retained),
                "added_removed_count": len(added) + len(removed),
                "added_removed_percent": 100 * (len(added) + len(removed)) / len(union),
                "renumbered": renumbered,
                "renumbered_percent": 100 * len(renumbered) / len(retained),
            })
        previous = version, native

    output = AUDIT / "r2-version-changes-audit.json"
    output.write_text(json.dumps(audit, indent=2, sort_keys=True) + "\n")
    rows = []
    for item in audit["transitions"]:
        rows.append(
            f"{item['from']}--{item['to']} & {len(item['added'])} & {len(item['removed'])} & "
            f"{item['added_removed_count']}/{item['union_count']} "
            f"({item['added_removed_percent']:.1f}\\%) & "
            f"{len(item['renumbered'])}/{item['retained_count']} \\\\")
    table = r"""% Generated by experiments/rq2/audit_version_changes.py.
\begin{table}[H]
\color{blue}
\centering
\caption{Changes in opcode names and numeric codes across adjacent CPython
releases. The addition/removal share uses the union of names; the renumbering
count uses names retained in both releases.}
\label{tab:version-opcode-changes}
\small
\begin{tabular}{lrrrr}
\toprule
Releases & Added & Removed & Added or removed / union & Renumbered / retained \\
\midrule
""" + "\n".join(rows) + r"""
\bottomrule
\end{tabular}
\end{table}
"""
    (PAPER / "sections/2-motivation/version_changes.tex").write_text(table)
    print(f"Verified {len(audit['versions'])} opcode maps against {ARCHIVE_REVISION}; wrote {output.name}")
    print("\n".join(rows))


if __name__ == "__main__":
    main()
