#!/usr/bin/env python3
"""Audit fixed-structure exception ablation and generate its manuscript row."""
import argparse
import hashlib
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
EXCEPTION_EDGE_KIND = 4  # cfg::EdgeKind::Exception
METRICS = ("true_positives", "false_positives", "false_negatives", "true_negatives")


def read(path):
    return json.loads(path.read_text())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--results", type=Path,
                        default=ROOT / "experiments/results/exception-flow-control")
    args = parser.parse_args()
    root = args.results.resolve()
    reports = {mode: read(root / mode / "fixed-mapping-report.json")
               for mode in ("none", "exception-flow")}
    full, ablated = reports["none"], reports["exception-flow"]
    assert full["evaluation_universe"] == ablated["evaluation_universe"]
    assert full["python_version"] == ablated["python_version"] == "3.10"
    assert full["complete"] and ablated["complete"]
    structures = []
    full_files = sorted((root / "none/artifacts/insensitive").glob("*/analysis.json"))
    ablated_files = sorted((root / "exception-flow/artifacts/insensitive").glob("*/analysis.json"))
    assert [p.parent.name for p in full_files] == [p.parent.name for p in ablated_files]
    for left, right in zip(full_files, ablated_files):
        f, a = read(left), read(right)
        assert f["code_objects"] == a["code_objects"], left.parent.name
        fg = {g["code"]: g for g in f["cfg"]}
        ag = {g["code"]: g for g in a["cfg"]}
        assert fg.keys() == ag.keys()
        for code, graph in fg.items():
            other = ag[code]
            assert graph["blocks"] == other["blocks"], (left.parent.name, code)
            ordinary = lambda g: sorted((e["source"], e["target"], e["kind"])
                                       for e in g["edges"] if e["kind"] != EXCEPTION_EDGE_KIND)
            assert ordinary(graph) == ordinary(other), (left.parent.name, code)
            assert not any(e["kind"] == EXCEPTION_EDGE_KIND for e in other["edges"])
            structures.append({"case": left.parent.name, "code": code,
                               "blocks": len(graph["blocks"]),
                               "non_exception_edges": len(ordinary(graph)),
                               "removed_exception_edges": sum(e["kind"] == EXCEPTION_EDGE_KIND for e in graph["edges"])})
    fq = {q["id"]: q for q in full["queries"]}
    aq = {q["id"]: q for q in ablated["queries"]}
    assert fq.keys() == aq.keys()
    transitions = []
    for key, before in fq.items():
        after = aq[key]
        assert before["expected_objects"] == after["expected_objects"]
        assert before["status"] == after["status"] == "measured"
        fp0, fp1 = set(before["negative_hits"]), set(after["negative_hits"])
        fn0, fn1 = set(before["missing_objects"]), set(after["missing_objects"])
        p0, p1 = set(before["predicted_objects"]), set(after["predicted_objects"])
        if before["component"] == "cfg":
            assert p1 <= p0, (key, p1 - p0)
        if p0 != p1:
            transitions.append({"query": key, "case": before["case"], "component": before["component"],
                                "lost_predictions": sorted(p0-p1), "added_predictions": sorted(p1-p0),
                                "new_fp": sorted(fp1-fp0), "removed_fp": sorted(fp0-fp1),
                                "new_fn": sorted(fn1-fn0), "removed_fn": sorted(fn0-fn1)})
    metrics = {}
    for component in ("pta", "cg", "cfg", "cdg", "ddg", "all"):
        b = full["overall"] if component == "all" else full["groups"]["component/"+component]
        a = ablated["overall"] if component == "all" else ablated["groups"]["component/"+component]
        for m in (a, b):
            assert m["complete"]
            assert abs(m["precision"] - m["true_positives"] / (m["true_positives"]+m["false_positives"])) < 1e-12
        for report, metric in ((full, b), (ablated, a)):
            selected = [q for q in report["queries"]
                        if component == "all" or q["component"] == component]
            assert sum(len(set(q["expected_objects"]) & set(q["predicted_objects"]))
                       for q in selected) == metric["true_positives"]
            assert sum(len(q["missing_objects"]) for q in selected) == metric["false_negatives"]
            assert sum(len(q["negative_hits"]) for q in selected) == metric["false_positives"]
        metrics[component] = {"full": b, "ablated": a,
                              "delta": {name: a[name]-b[name] for name in METRICS}}
    manifest = read(root / "source-manifest.json")
    for path, expected in manifest["sha256"].items():
        assert hashlib.sha256((ROOT/path).read_bytes()).hexdigest() == expected, path
    summary = {"schema_version": 1, "python_version": "3.10", "policy": "insensitive",
               "cases": len(full_files), "code_objects_checked": len(structures),
               "removed_exception_edges": sum(x["removed_exception_edges"] for x in structures),
               "structure_equal_except_exception_edges": True,
               "cfg_prediction_subset": True, "metrics": metrics,
               "evaluation_universe": full["evaluation_universe"]}
    (root / "summary.json").write_text(json.dumps(summary, indent=2, sort_keys=True)+"\n")
    (root / "structural-audit.json").write_text(json.dumps(structures, indent=2, sort_keys=True)+"\n")
    (root / "candidate-transitions.json").write_text(json.dumps(transitions, indent=2, sort_keys=True)+"\n")
    cfg, overall = metrics["cfg"], metrics["all"]
    delta = lambda n: f"{n:+d}" if n else "0"
    row = ("Exception flow & CFG & " + f"{cfg['full']['precision']*100:.2f}\\% & "
           + f"{cfg['ablated']['precision']*100:.2f}\\% & "
           + " & ".join(delta(m["delta"][key]) for m in (cfg, overall)
                        for key in ("false_positives", "false_negatives")) + " " + chr(92)*2)
    (root / "table-row.tex").write_text(row+"\n")
    print(json.dumps(summary, indent=2, sort_keys=True))


if __name__ == "__main__":
    main()
