"""Label-independent native-offset projection into the existing PYGBench scorer.

CFG/DDG use the microbenchmark's reachability relation; CDG uses outcome-labelled
edges. Finite paths check their adjacent relations. Unmapped graph endpoints are
reported separately and admitted as unresolved, as in the microbenchmark.
"""
from __future__ import annotations
import collections
import importlib.util
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("micro_adapter", ROOT / "PYGBench/adapters/cpygraph.py")
micro = importlib.util.module_from_spec(spec)
spec.loader.exec_module(micro)


class Projection:
    def __init__(self, raw, bindings, native=None):
        self.raw, self.bindings = raw, bindings
        self.codes = {c["id"]: c for c in raw["code_objects"]}
        self.paths = {}
        def visit(code, path):
            self.paths[path] = code["id"]
            for index, child in enumerate(code["constant_code_objects"]):
                if child:
                    visit(self.codes[child], str(index) if path == "root" else path + "/" + str(index))
        roots = [c for c in self.codes.values() if not c["parent"]]
        if len(roots) != 1:
            raise ValueError("native evaluation requires exactly one module root")
        visit(roots[0], "root")
        # CPython dis reports the operand-bearing opcode after EXTENDED_ARG;
        # CPyGraph retains the first prefix as the semantic instruction origin.
        # Compute that translation from the native stream, without labels.
        self.native_offsets = {}
        if native is not None:
            for code in native["codes"]:
                prefix = None
                for instruction in code["instructions"]:
                    offset = instruction["offset"]
                    if instruction["opname"] == "EXTENDED_ARG":
                        if prefix is None: prefix = offset
                    else:
                        self.native_offsets[code["id"], offset] = offset if prefix is None else prefix
                        prefix = None
        self.indices = {(c["id"], i["offset"]): i["index"] for c in self.codes.values() for i in c["instructions"]}
        self.objects = collections.defaultdict(set)
        self.allocations = collections.defaultdict(set)
        for v in raw["pta"]["values"]:
            if v.get("output_index", 0) == 0:
                self.objects[v["code"], v["instruction"]].update(v["objects"])
        for v in raw["pta"]["origins"]:
            if v["kind"] == 0:
                self.allocations[v["code"], v["index"]].add(v["object"])
        self.blocks, self.cfg = {}, collections.defaultdict(set)
        for g in raw["cfg"]:
            for b in g["blocks"]:
                for i in b["instructions"]:
                    self.blocks[g["code"], i] = (g["code"], b["id"])
            for e in g["edges"]:
                self.cfg[g["code"], e["source"]].add((g["code"], e["target"]))
        self.cdg = collections.defaultdict(set)
        for g in raw["cdg"]:
            for e in g["edges"]:
                self.cdg[(g["code"], e["controller"]), (g["code"], e["dependent"])].add(e["outcome"])
        self.ddg_nodes, self.ddg = collections.defaultdict(set), collections.defaultdict(set)
        for n in raw["ddg"]["nodes"]:
            self.ddg_nodes[n["code"], n["offset"]].add(n["id"])
        for e in raw["ddg"]["edges"]:
            if e["kind"] not in {4, 5}:  # Same Address/Callee exclusion as PYGBench.
                self.ddg[e["source"]].add(e["target"])
        self.cg_edges = collections.defaultdict(list)
        for edge in raw["cg"]["edges"]:
            self.cg_edges[edge["caller"]].append(edge)
        self.sites = {s["site"]: s for s in raw["cg"]["sites"]}
        self.reach_cache = {}

    def location(self, name):
        b = self.bindings.get(name)
        if b is None or b["code"] not in self.paths:
            return None
        return self.paths[b["code"]], self.native_offsets.get((b["code"], b["offset"]), b["offset"])

    def instruction(self, name):
        loc = self.location(name)
        if loc is None or loc not in self.indices:
            return None
        return loc[0], self.indices[loc]

    def reaches(self, graph_name, starts, targets):
        if starts & targets:
            return True
        adjacency = self.cfg if graph_name == "cfg" else self.ddg
        key = graph_name, tuple(sorted(starts))
        if key not in self.reach_cache:
            visited, pending = set(starts), list(starts)
            while pending:
                for successor in adjacency.get(pending.pop(), ()):
                    if successor not in visited:
                        visited.add(successor)
                        pending.append(successor)
            self.reach_cache[key] = visited
        return bool(self.reach_cache[key] & targets)

    def relation(self, component, source, target, relation):
        """Return (concrete, unresolved, mapping_missing), without seeing labels."""
        if component == "pta":
            loc, origin = self.instruction(source), self.instruction(target)
            if loc is None or origin is None:
                return False, True, True
            objects = self.objects.get(loc, set())
            concrete = bool(objects & self.allocations.get(origin, set()))
            return concrete, not concrete and micro.PTA_UNKNOWN_OBJECT in objects, False
        if component == "cg":
            caller, callee = self.location(source), self.location(target)
            if caller is None or callee is None:
                return False, True, True
            at = self.instruction(source) if caller[1] is not None else None
            if caller[1] is not None and at is None:
                return False, True, True
            edges = self.cg_edges[caller[0]]
            if at is not None:
                edges = [e for e in edges if e["site"] in self.sites and
                         (self.sites[e["site"]]["code"], self.sites[e["site"]]["instruction"]) == at]
            if any(e["target"] == callee[0] for e in edges):
                return True, False, False
            method = self.codes[callee[0]]["name"]
            if method in micro.PYTHON_SPECIAL_METHODS:
                method_id = micro.PYTHON_SPECIAL_METHODS.index(method)
                for e in edges:
                    g = e["unresolved"]
                    if not g or g["kind"] != micro.UNRESOLVED_PYTHON_PROTOCOL:
                        continue
                    encoded = g["methods"]
                    while encoded:
                        current = encoded & 255
                        if current == method_id + 1:
                            return False, True, False
                        encoded >>= 8
            return False, False, False
        if component in {"cfg", "cdg"}:
            a, b = self.blocks.get(self.instruction(source)), self.blocks.get(self.instruction(target))
            if a is None or b is None:
                return False, True, True
            if component == "cfg":
                return self.reaches("cfg", {a}, {b}), False, False
            outcomes = self.cdg.get((a,b), set())
            suffix = relation.removeprefix("may-control-")
            requested = {"normal":0,"true":1,"false":2,"exception":3,"resume":4}.get(suffix)
            return bool(outcomes) if requested is None else requested in outcomes, False, False
        if component == "ddg":
            a, b = self.ddg_nodes.get(self.location(source), set()), self.ddg_nodes.get(self.location(target), set())
            if not a or not b:
                return False, True, True
            return self.reaches("ddg", a, b), False, False
        raise ValueError(component)

    def observations(self, case):
        for component, data in case["components"].items():
            for query in data["queries"]:
                domain = sorted(set(query["expected_objects"]) | set(query["forbidden_objects"]))
                actual, abstract, missing = [], [], []
                for candidate in domain:
                    if query["relation"] == "may-follow-path":
                        path = json.loads(candidate)
                        edges = [self.relation(component, a, b, "") for a,b in zip(path,path[1:])]
                        absent = any(not concrete and not unresolved for concrete,unresolved,_ in edges)
                        unresolved = not absent and any(u for _,u,_ in edges)
                        concrete = not absent and not unresolved
                        unmapped = any(m for _,_,m in edges)
                    else:
                        concrete, unresolved, unmapped = self.relation(component, query["subject"], candidate, query["relation"])
                    if concrete: actual.append(candidate)
                    elif unresolved: abstract.append(candidate)
                    if unmapped: missing.append(candidate)
                unsupported = component in {"pta", "cg"} and bool(missing)
                if unsupported:
                    actual, abstract = [], []
                yield {"id": query["id"], "status": "unsupported" if unsupported else "measured", "actual_objects": actual,
                       "abstract_objects": abstract, "coverage": ("conservative-top" if component == "pta" else "typed-unresolved") if abstract else "concrete-only",
                       "unmapped_candidates": missing}
