#!/usr/bin/env python3
"""Build prediction-independent, provisional reference queries from native bytecode.

Rules describe local semantic facts and normal CFG postdominance. They do not
constitute human validation or an exhaustive ground truth for Python execution.
"""
from __future__ import annotations
import argparse
import gzip
import collections
import hashlib
import importlib.util
import json
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[3]
BASE = ROOT / "benchmarks/real_bytecode_accuracy/artifact"
COMPONENTS = ("pta", "cg", "cfg", "cdg", "ddg")
RETURNS = {"RETURN_VALUE", "RETURN_CONST", "RAISE_VARARGS", "RERAISE"}
LOADS = {"LOAD_FAST", "LOAD_FAST_BORROW", "LOAD_CONST", "LOAD_SMALL_INT"}
ALLOCATIONS = {"BUILD_LIST", "BUILD_MAP", "BUILD_SET", "BUILD_TUPLE", "BUILD_CONST_KEY_MAP"}


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def save(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, indent=2, sort_keys=True) + "\n")


def branch(instruction):
    op = instruction["opname"]
    return "JUMP" in op or op in {"FOR_ITER", "SEND"}


def conditional(instruction):
    op = instruction["opname"]
    return "IF" in op or op in {"FOR_ITER", "SEND"}


def native_cfg(code):
    ins = code["instructions"]
    by_offset = {i["offset"]: k for k, i in enumerate(ins)}
    leaders = {ins[0]["offset"]}
    for k, i in enumerate(ins):
        if branch(i) and isinstance(i["argval"], int) and i["argval"] in by_offset:
            leaders.add(i["argval"])
        if (branch(i) or i["opname"] in RETURNS) and k + 1 < len(ins):
            leaders.add(ins[k+1]["offset"])
    blocks, owner = {}, {}
    for i in ins:
        if i["offset"] in leaders:
            current = i["offset"]
            blocks[current] = []
        blocks[current].append(i)
        owner[i["offset"]] = current
    edges = []
    for start, body in blocks.items():
        last = body[-1]
        k = by_offset[last["offset"]]
        following = ins[k+1]["offset"] if k+1 < len(ins) else None
        if branch(last):
            target = last["argval"]
            if target in owner:
                outcome = ("false" if ("FALSE" in last["opname"] or "NOT_NONE" in last["opname"] or last["opname"] in {"FOR_ITER", "SEND", "JUMP_IF_NOT_EXC_MATCH"}) else "true")
                edges.append((start, owner[target], outcome if conditional(last) else "normal"))
            if conditional(last) and following is not None:
                edges.append((start, owner[following], "true" if outcome == "false" else "false"))
        elif last["opname"] not in RETURNS and following is not None:
            edges.append((start, owner[following], "normal"))
    return blocks, owner, edges


def dependencies(blocks, edges):
    """Normal-CFG control dependence from the mathematical postdominator definition."""
    exit_node = -1
    succ = {b: set() for b in blocks}
    for a, b, _ in edges:
        succ[a].add(b)
    for b in succ:
        if not succ[b]:
            succ[b].add(exit_node)
    reachable = {exit_node}
    while True:
        new = reachable | {a for a, targets in succ.items() if targets & reachable}
        if new == reachable:
            break
        reachable = new
    if set(blocks) - reachable:
        return None  # Do not invent a termination convention for closed loops.
    pd = {b: set(reachable) for b in blocks}
    pd[exit_node] = {exit_node}
    while True:
        new = {b: {b} | set.intersection(*(pd[t] for t in succ[b])) for b in blocks}
        if all(new[b] == pd[b] for b in blocks):
            break
        pd.update(new)
    return {(a, x, outcome) for a, b, outcome in edges for x in pd[b] - (pd[a] - {a}) if x != exit_node}


class Reference:
    def __init__(self, artifact, sample):
        self.artifact, self.sample = artifact, sample
        self.decoded = json.loads(gzip.decompress((BASE / "samples/disassembly" / (artifact["case"] + ".json.gz")).read_bytes()))
        self.codes = {c["id"]: c for c in self.decoded["codes"]}
        self.facts, self.bindings, self.excluded = [], {}, []
        self.seen = set()
        self.entries = []
        self.property_gaps = []

    def node(self, code, offset=None, role="instruction"):
        key = f"{role}:{code}" + (f"@{offset}" if offset is not None else "")
        self.bindings[key] = {"code": code, "offset": offset, "role": role}
        return key

    def add(self, component, a, b, expected, rule, outcome=None):
        relation = {"pta": "may-point-to", "cg": "may-call", "cfg": "may-transfer-control-to",
                    "cdg": "may-control", "ddg": "may-depend-on"}[component]
        if outcome:
            relation += "-" + outcome
        key = (component, a, relation, b)
        if key in self.seen:
            old = next(f for f in self.facts if (f["component"],f["subject"],f["relation"],f["object"]) == key)
            if old["expected"] != expected:
                raise ValueError(("contradictory reference", key))
            return
        self.seen.add(key)
        self.facts.append({"component": component, "subject": a, "relation": relation, "object": b,
                           "expected": expected, "rule": rule, "review_status": "pending"})

    def build(self):
        for code in self.codes.values():
            if not code["flags"] & 2:
                continue
            why = "async" if code["flags"] & (128 | 512) else "captured_environment" if code["freevars"] else None
            if why:
                self.excluded.append({"code": code["id"], "reason": why})
                continue
            self.entries.append("code:" + code["id"])
            self.function(code)
        self.calls()
        return self

    def function(self, code):
        cid, ins = code["id"], code["instructions"]
        n = lambda offset: self.node(cid, offset)
        block = lambda offset: self.node(cid, offset, "block")
        obj = lambda offset: self.node(cid, offset, "object")
        blocks, owner, edges = native_cfg(code)
        anchor = {b: body[-1]["offset"] for b, body in blocks.items()}
        for a, b, outcome in edges:
            self.add("cfg", block(anchor[a]), block(anchor[b]), True, "native-normal-successor")
        for body in blocks.values():
            last = body[-1]
            if last["opname"] in {"RETURN_VALUE", "RETURN_CONST"} and body is not next(iter(blocks.values())):
                self.add("cfg", block(last["offset"]), block(anchor[next(iter(blocks))]), False, "return-has-no-normal-successor")
        # Exception-table calls have an explicit protected-range-to-handler transfer.
        for i in ins:
            if i["opname"].startswith("CALL") and i["opname"] != "CALL_INTRINSIC_1":
                ranges = [e for e in code["exception_entries"] if e["start"] <= i["offset"] < e["end"]]
                if ranges:
                    region = ranges[0]
                    self.add("cfg", block(i["offset"]), block(region["target"]), True, "protected-call-handler")
        # Exact normal-CFG CDG reference; exceptional and suspended CFGs require separate manual labels.
        if not code["exception_entries"] and not code["flags"] & 32 and not any(i["opname"].startswith("SETUP_") for i in ins):
            deps = dependencies(blocks, edges)
            if deps is not None:
                for a, b, outcome in sorted(deps):
                    self.add("cdg", block(anchor[a]), block(anchor[b]), True, "normal-cfg-postdominance", outcome)
                    opposite = {"true": "false", "false": "true"}.get(outcome)
                    if opposite and (a,b,opposite) not in deps:
                        self.add("cdg", block(anchor[a]), block(anchor[b]), False, "opposite-outcome-absence", opposite)
                if not deps and not any(conditional(i) for i in ins):
                    first = block(anchor[next(iter(blocks))])
                    self.add("cdg", first, first, False, "no-control-dependence")
        allocated = [i for i in ins if i["opname"] in ALLOCATIONS or i["opname"] in {"LOAD_CONST", "LOAD_SMALL_INT", "RETURN_CONST"} and not i["argrepr"].startswith("code:")]
        for i in allocated:
            self.add("pta", n(i["offset"]), obj(i["offset"]), True, "literal-or-allocation-output")
            other = next((j for j in allocated if j["offset"] != i["offset"] and
                          j["opname"] in {"LOAD_CONST", "LOAD_SMALL_INT", "RETURN_CONST"} and
                          i["opname"] in {"LOAD_CONST", "LOAD_SMALL_INT", "RETURN_CONST"} and
                          (j["opname"],j["argval"],j["argrepr"]) != (i["opname"],i["argval"],i["argrepr"])), None)
            if other and i["argrepr"] != other["argrepr"]:
                self.add("pta", n(i["offset"]), obj(other["offset"]), False, "distinct-literal-values")
        for body in blocks.values():
            definitions, values = {}, {}
            for k, i in enumerate(body):
                op, off = i["opname"], i["offset"]
                previous = body[k-1] if k else None
                if op == "STORE_FAST":
                    definitions[i["argval"]] = off
                    values.pop(i["argval"], None)
                    if previous and previous["opname"] in ALLOCATIONS | LOADS:
                        self.add("ddg", n(previous["offset"]), n(off), True, "stack-value-to-local-definition")
                        if previous["opname"] in ALLOCATIONS:
                            values[i["argval"]] = previous["offset"]
                        elif previous["opname"] in {"LOAD_FAST", "LOAD_FAST_BORROW"} and previous["argval"] in values:
                            values[i["argval"]] = values[previous["argval"]]
                elif op.startswith("DELETE_FAST"):
                    definitions.pop(i["argval"], None)
                    values.pop(i["argval"], None)
                elif op in {"LOAD_FAST", "LOAD_FAST_BORROW"}:
                    if i["argval"] in definitions:
                        self.add("ddg", n(definitions[i["argval"]]), n(off), True, "reaching-local-definition-in-block")
                    if i["argval"] in values:
                        self.add("pta", n(off), obj(values[i["argval"]]), True, "local-alias-of-allocation")
                if op == "RETURN_VALUE" and previous and (previous["opname"] in LOADS | ALLOCATIONS or previous["opname"].startswith("CALL")):
                    self.add("ddg", n(previous["offset"]), n(off), True, "stack-value-to-return")
                if op in {"RETURN_VALUE", "RETURN_CONST"}:
                    constant = next((j for j in ins if j["opname"] == "LOAD_CONST" and j["offset"] != off), None)
                    if constant:
                        self.add("ddg", n(off), n(constant["offset"]), False, "literal-does-not-depend-on-return")

        from expanded_reference import extend
        extend(self, code, blocks, edges, dependencies)

    def calls(self):
        module = self.codes["root"]["instructions"]
        stores = collections.Counter(i["argval"] for i in module if i["opname"] in {"STORE_NAME", "STORE_GLOBAL"})
        rebound = {i["argval"] for c in self.codes.values() for i in c["instructions"] if i["opname"] == "STORE_GLOBAL"}
        names = {}
        for k, i in enumerate(module):
            if i["opname"] not in {"STORE_NAME", "STORE_GLOBAL"} or not k or module[k-1]["opname"] != "MAKE_FUNCTION":
                continue
            candidate = next((j for j in reversed(module[max(0,k-3):k-1]) if j["opname"] == "LOAD_CONST" and j["argrepr"].startswith("code:")), None)
            if candidate and stores[i["argval"]] == 1 and i["argval"] not in rebound:
                names[i["argval"]] = str(candidate["arg"])
        pure_arguments = LOADS | {"PRECALL", "PUSH_NULL", "KW_NAMES", "NOP", "EXTENDED_ARG"}
        for entry in self.entries:
            cid = entry[5:]
            code = self.codes[cid]
            ins = code["instructions"]
            for k, i in enumerate(ins):
                if i["opname"] != "LOAD_GLOBAL" or i["argval"] not in names:
                    continue
                arguments_pushed = 0
                for call in ins[k+1:]:
                    if call["opname"] in {"CALL", "CALL_FUNCTION", "CALL_KW", "CALL_FUNCTION_KW"}:
                        # A loaded function can itself be an argument (e.g.
                        # reduce(function, values)). The exact operand count
                        # distinguishes that case from the callable slot.
                        keyword_tuple = int(call["opname"] in {"CALL_KW", "CALL_FUNCTION_KW"})
                        if arguments_pushed != call["arg"] + keyword_tuple:
                            break
                        target = names[i["argval"]]
                        self.add("cg", self.node(cid, call["offset"], "call"), self.node(target, role="function"), True, "direct-fixed-module-function")
                        self.add("cg", self.node(cid, role="function"), self.node(target, role="function"), True, "direct-fixed-module-function")
                        other = next((c for c in sorted(names.values()) if c != target), None)
                        if other:
                            self.add("cg", self.node(cid, call["offset"], "call"), self.node(other, role="function"), False, "different-fixed-function-at-call-site")
                        break
                    if call["opname"] not in pure_arguments:
                        break
                    if call["opname"] in LOADS:
                        arguments_pushed += 1
            # Pure lexical/literal functions cannot introduce a Python call edge.
            if all(i["opname"] in LOADS | {"RESUME", "NOP", "STORE_FAST", "RETURN_VALUE", "RETURN_CONST", "EXTENDED_ARG"} for i in ins):
                self.add("cg", self.node(cid, role="function"), self.node(cid, role="function"), False, "call-free-function")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    OUT = args.output
    if OUT.exists():
        parser.error("Use a fresh output directory; the reviewed reference is immutable.")
    sys.path.insert(0, str(ROOT / "PYGBench/groundtruths"))
    import build
    cases, reports = [], []
    for sample_path in sorted((BASE / "sampling").glob("sample-*.json")):
        sample = json.loads(sample_path.read_text())
        for artifact in sample["artifacts"]:
            ref = Reference(artifact, sample["id"]).build()
            cid = artifact["case"]
            for fact in json.loads((BASE / "reference/supplemental.json").read_text())["facts"]:
                if fact["case"] != cid: continue
                nodes = []
                for field in ("source", "target"):
                    location = fact[field]
                    code = ref.codes[location["code"]]
                    if location["offset"] is not None and not any(i["offset"] == location["offset"] for i in code["instructions"]):
                        raise ValueError("invalid supplemental native offset")
                    nodes.append(ref.node(location["code"], location["offset"], location["role"]))
                ref.add(fact["component"], *nodes, fact["expected"], "inspected-" + fact["feature"])
            components = {}
            for component in COMPONENTS:
                groups = {True: [], False: []}
                for f in ref.facts:
                    if f["component"] != component:
                        continue
                    groups[f["expected"]].append({"subject": f["subject"], "object": f["object"],
                        "relation": f["relation"], "minimum_python": "3.10", "maximum_python": "3.14"})
                queries = build.build_queries(cid, component, groups[True], groups[False])
                # One deterministic simple path per start/polarity, at most eight nodes.
                paths = {True: [], False: []}
                if component != "pta":
                    for polarity in (True, False):
                        adj = collections.defaultdict(set)
                        positive_pairs = {(f["subject"], f["object"]) for f in groups[True]}
                        for f in groups[polarity]:
                            # A negative outcome-labelled CDG edge can coexist
                            # with the same pair under the opposite outcome.
                            # Untyped path labels must not discard that distinction.
                            if not polarity and (f["subject"], f["object"]) in positive_pairs:
                                continue
                            adj[f["subject"]].add(f["object"])
                        for start in sorted(adj):
                            path = [start]
                            while len(path) < 8:
                                choices = sorted(adj[path[-1]] - set(path))
                                if not choices: break
                                path.append(choices[0])
                            if len(path) > 2:
                                paths[polarity].append({"nodes": path})
                    queries += build.build_path_queries(cid, component, paths[True], paths[False])
                for query in queries:
                    if set(query["expected_objects"]) & set(query["forbidden_objects"]):
                        raise ValueError("contradictory query: " + query["id"])
                components[component] = {"applicability": "targeted" if queries else "not_targeted", "queries": queries}
            cases.append({"id": cid, "source": "samples/bytecode/" + cid + ".pyc", "source_sha256": artifact["sha256"],
                          "python_version": artifact["python_version"], "sample": sample["id"],
                          "entry_points": ref.entries, "limitations": [], "category": "real-bytecode",
                          "dimensions": {"sample": sample["id"], "package": artifact["package"]},
                          "components": components, "bindings": ref.bindings})
            save(OUT / "annotations" / (cid + ".json"), {"case": cid, "facts": ref.facts,
                 "excluded_functions": ref.excluded, "property_gaps": ref.property_gaps, "entry_points": ref.entries, "bindings": ref.bindings,
                 "status": "structural_reference_pending_author_review"})
            reports.append({"case": cid, "sample": sample["id"], "functions": len(ref.entries),
                            "excluded_functions": len(ref.excluded),
                            "facts": dict(collections.Counter(f["component"] for f in ref.facts)),
                            "rules": dict(collections.Counter(f["rule"] for f in ref.facts))})
    save(OUT / "oracle.json", {"schema_version": 1, "status": "provisional_not_manually_validated", "cases": cases})
    save(OUT / "coverage.json", reports)
    save(OUT / "freeze.json", {"oracle_sha256": sha(OUT / "oracle.json"),
         "builder_sha256": sha(Path(__file__)), "selection_sha256": sha(BASE / "sampling/selection.json"),
         "expanded_rules_sha256": sha(Path(__file__).with_name("expanded_reference.py")),
         "supplemental_sha256": sha(BASE / "reference/supplemental.json"),
         "branch_predicate": "None-check outcomes use operand is None; ordinary tests use operand truth",
         "policy": "insensitive", "timeout_seconds": 300, "memory_gib": 16,
         "path_nodes_bound": 8, "author_review": "pending", "analyzer_predictions_seen": True})
    print(json.dumps({"cases": len(cases), "functions": sum(r["functions"] for r in reports),
                     "excluded_functions": sum(r["excluded_functions"] for r in reports),
                     "queries": sum(len(d["queries"]) for c in cases for d in c["components"].values())}))


if __name__ == "__main__":
    main()
