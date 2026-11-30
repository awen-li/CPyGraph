#!/usr/bin/env python3
"""Fixture checks for native export, semantic reference rules, and projection."""
import argparse
import sys
import json
import hashlib
from pathlib import Path
import subprocess
import tempfile
import unittest

from build_reference import Reference, dependencies, native_cfg
from project import Projection
from expanded_reference import local_states

ROOT = Path(__file__).resolve().parents[3]
CPYTHON_ROOT = ROOT / "cpython-venvs"


class ReferenceRules(unittest.TestCase):
    def test_local_flow_merges_branches_and_preserves_aliases(self):
        def ins(offset, op, value=None):
            return {"offset":offset, "opname":op, "argval":value}
        instructions = [ins(0,"BUILD_LIST"),ins(2,"STORE_FAST","x"),
            ins(4,"LOAD_FAST","flag"),ins(6,"POP_JUMP_IF_FALSE",16),
            ins(8,"BUILD_MAP"),ins(10,"STORE_FAST","x"),ins(12,"JUMP_FORWARD",16),
            ins(16,"LOAD_FAST","x"),ins(18,"STORE_FAST","alias"),
            ins(20,"BUILD_SET"),ins(22,"STORE_FAST","x"),
            ins(24,"LOAD_FAST","alias"),ins(26,"LOAD_FAST","x"),ins(28,"RETURN_VALUE")]
        code = {"instructions":instructions,"varnames":["flag","x","alias"]}
        blocks,_,edges = native_cfg(code)
        states = local_states(code,blocks,edges)
        self.assertEqual(states[16], ({0,8},{2,10}))
        self.assertEqual(states[24], ({0,8},{18}))
        self.assertEqual(states[26], ({20},{22}))

    def test_function_argument_is_not_direct_callee(self):
        def ins(offset, op, arg=None, value=None, text=""):
            return {"offset":offset,"opname":op,"arg":arg,"argval":value,"argrepr":text}
        ref = Reference.__new__(Reference)
        ref.codes = {
            "root":{"instructions":[ins(0,"LOAD_CONST",1,None,"code:target"),ins(2,"MAKE_FUNCTION",0),ins(4,"STORE_NAME",0,"target")]},
            "1":{"instructions":[ins(0,"LOAD_CONST",0,None,"None"),ins(2,"RETURN_VALUE")]},
            "2":{"instructions":[ins(0,"LOAD_GLOBAL",0,"reduce"),ins(2,"LOAD_GLOBAL",1,"target"),ins(4,"LOAD_FAST",0,"values"),ins(6,"CALL_FUNCTION",2),ins(8,"RETURN_VALUE")]},
            "3":{"instructions":[ins(0,"LOAD_GLOBAL",0,"target"),ins(2,"LOAD_FAST",0,"value"),ins(4,"CALL_FUNCTION",1),ins(6,"RETURN_VALUE")]}}
        ref.entries=["code:2","code:3"]
        ref.facts,ref.bindings,ref.seen=[],{},set()
        ref.calls()
        self.assertFalse(any(f["subject"].startswith(("call:2@","function:2")) and f["expected"] for f in ref.facts))
        self.assertTrue(any(f["subject"]=="call:3@4" and f["object"]=="function:1" and f["expected"] for f in ref.facts))

    def test_diamond_controls_arms_but_not_join(self):
        def instruction(offset, op, value=None):
            return {"offset": offset, "opname": op, "argval": value}
        code = {"instructions": [instruction(0,"LOAD_FAST","x"), instruction(2,"POP_JUMP_IF_FALSE",10),
                  instruction(4,"LOAD_CONST",1), instruction(6,"STORE_FAST","y"), instruction(8,"JUMP_FORWARD",14),
                  instruction(10,"LOAD_CONST",2), instruction(12,"STORE_FAST","y"),
                  instruction(14,"LOAD_FAST","y"), instruction(16,"RETURN_VALUE")]}
        blocks, _, edges = native_cfg(code)
        self.assertEqual(dependencies(blocks, edges), {(0,4,"true"),(0,10,"false")})

    def test_closed_loop_has_no_assumed_exit(self):
        self.assertIsNone(dependencies({0:[]}, [(0,0,"normal")]))

    def test_loop_control_dependence_includes_the_controller(self):
        # The next visit to the loop test depends on taking its continuation arm.
        self.assertEqual(dependencies({0:[], 2:[], 4:[]},
            [(0,2,"true"),(0,4,"false"),(2,0,"normal")]),
            {(0,0,"true"),(0,2,"true")})
        self.assertEqual(dependencies({0:[],4:[]},
            [(0,0,"true"),(0,4,"false")]), {(0,0,"true")})


class NativeExport(unittest.TestCase):
    def test_path_policy_distinguishes_none_from_truth(self):
        with tempfile.TemporaryDirectory(prefix="cpygraph-mixed-predicates-") as directory:
            source = Path(directory)/"mixed.py"
            source.write_text("def a():\n    return []\ndef b():\n    return {}\n"
                "def choose(value):\n    target = a\n    if value is None:\n        target = b\n"
                "    if value:\n        return a()\n    return target()\n")
            for version in ("3.10", "3.11", "3.12", "3.13", "3.14"):
                with self.subTest(version=version):
                    raw = json.loads(subprocess.check_output([str(ROOT/f"builds/cpython-{version}/pygbench_case_analysis"),
                        "--dump-observations","--sensitivity","complete",str(source),"choose"],text=True))
                    functions = {c['name']:c['id'] for c in raw['code_objects']}
                    self.assertTrue(any(e['caller']==functions['choose'] and e['target']==functions['b'] for e in raw['cg']['edges']),
                        'value=None is a feasible path to b even though bool(value) is false')

    def test_none_predicate_outcomes_across_versions(self):
        # Canonical predicate: operand is None, independently of source spelling.
        # Both forms must retain opposite successors and the same CFG/CDG labels.
        source_text = ("def is_none(value):\n    if value is None:\n        return 11\n    return 22\n"
                       "def is_not_none(value):\n    if value is not None:\n        return 22\n    return 11\n")
        with tempfile.TemporaryDirectory(prefix="cpygraph-none-outcomes-") as directory:
            source, native = Path(directory)/"none_checks.py", Path(directory)/"none_checks.pyc"
            source.write_text(source_text)
            for version in ("3.11", "3.12", "3.13", "3.14"):
                with self.subTest(version=version):
                    python = str(CPYTHON_ROOT / f"cpython-{version}/bin/python")
                    subprocess.run([python,"-c","import py_compile,sys;py_compile.compile(sys.argv[1],cfile=sys.argv[2],doraise=True)",str(source),str(native)],check=True)
                    decoded = json.loads(subprocess.check_output([python,str(Path(__file__).with_name("decode.py")),"--decode-worker"],
                        input=json.dumps([{"path":str(native),"sha256":hashlib.sha256(native.read_bytes()).hexdigest()}]),text=True))[0]
                    raw = json.loads(subprocess.check_output([str(ROOT/f"builds/cpython-{version}/pygbench_case_analysis"),"--dump-observations",str(native),"code:0","code:1"],text=True))
                    for code in decoded["codes"]:
                        if code["id"] == "root": continue
                        branch = next(i for i in code["instructions"] if "JUMP" in i["opname"] and "NONE" in i["opname"])
                        values = {i["argval"]: i for i in code["instructions"] if i["opname"] in {"LOAD_CONST", "RETURN_CONST", "LOAD_SMALL_INT"} and i["argval"] in {11,22}}
                        bindings = {"branch":{"code":code["id"],"offset":branch["offset"]},
                                    **{str(v):{"code":code["id"],"offset":i["offset"]} for v,i in values.items()}}
                        projection = Projection(raw, bindings, decoded)
                        self.assertTrue(projection.relation("cdg","branch","11","may-control-true")[0])
                        self.assertTrue(projection.relation("cdg","branch","22","may-control-false")[0])
                        self.assertFalse(projection.relation("cdg","branch","11","may-control-false")[0])
                        self.assertFalse(projection.relation("cdg","branch","22","may-control-true")[0])

    def test_extended_arguments_preserve_native_identity(self):
        with tempfile.TemporaryDirectory(prefix="cpygraph-native-prefix-") as directory:
            source, native = Path(directory)/"prefix.py", Path(directory)/"prefix.pyc"
            source.write_text("def f():\n" + "".join(f"    value = 'literal_{i}'\n" for i in range(300)) + "    return value\n")
            for version in ("3.10", "3.14"):
                with self.subTest(version=version):
                    python = str(CPYTHON_ROOT / f"cpython-{version}/bin/python")
                    subprocess.run([python,"-c","import py_compile,sys;py_compile.compile(sys.argv[1],cfile=sys.argv[2],doraise=True)",str(source),str(native)],check=True)
                    decoded = json.loads(subprocess.check_output([python,str(Path(__file__).with_name("decode.py")),"--decode-worker"],
                        input=json.dumps([{"path":str(native),"sha256":hashlib.sha256(native.read_bytes()).hexdigest()}]),text=True))[0]
                    code = next(c for c in decoded["codes"] if c["id"] == "0")
                    loads = [i for k,i in enumerate(code["instructions"]) if k and i["opname"] == "LOAD_CONST" and code["instructions"][k-1]["opname"] == "EXTENDED_ARG"]
                    self.assertTrue(loads)
                    binary = str(ROOT/f"builds/cpython-{version}/pygbench_case_analysis")
                    raw = json.loads(subprocess.check_output([binary,"--dump-observations",str(native),"code:0"],text=True))
                    bindings = {str(i["offset"]):{"code":"0","offset":i["offset"],"role":"instruction"} for i in loads}
                    projection = Projection(raw, bindings, decoded)
                    for name in bindings:
                        self.assertEqual(projection.relation("pta",name,name,"may-point-to"),(True,False,False))

    def test_source_and_native_match_across_versions(self):
        with tempfile.TemporaryDirectory(prefix="cpygraph-native-export-") as directory:
            source = Path(directory) / "fixture.py"
            source.write_text("def f(flag):\n    value = []\n    alias = value\n    if flag:\n        return alias\n    return []\n")
            for version in ("3.10","3.11","3.12","3.13","3.14"):
                with self.subTest(version=version):
                    native = Path(directory) / "fixture.pyc"
                    python = str(CPYTHON_ROOT / f"cpython-{version}/bin/python")
                    subprocess.run([python,"-c","import py_compile,sys;py_compile.compile(sys.argv[1],cfile=sys.argv[2],doraise=True)",str(source),str(native)],check=True)
                    binary = str(ROOT / f"builds/cpython-{version}/pygbench_case_analysis")
                    def run(path, entry):
                        return json.loads(subprocess.check_output([binary,"--dump-observations",str(path),entry],text=True))
                    from_source = run(source, "f")
                    from_native = run(native, "code:0")
                    self.assertEqual(from_source, from_native)
                    function = next(c for c in from_native["code_objects"] if c["name"] == "f")
                    # Both input modes must expose the same code-constant identity.
                    root = next(c for c in from_native["code_objects"] if c["parent"] == 0)
                    self.assertEqual(root["constant_code_objects"][0], function["id"])
                    allocation_offset = int(subprocess.check_output([
                        python,"-c","import dis,marshal,sys; c=marshal.loads(open(sys.argv[1],'rb').read()[16:]).co_consts[0]; print(next(i.offset for i in dis.get_instructions(c) if i.opname=='BUILD_LIST'))",str(native)],text=True))
                    allocation = next(i for i in function["instructions"] if i["offset"] == allocation_offset)
                    # Inspect a genuine observation: the allocation output must
                    # include the object originating at that same instruction.
                    bindings = {"output":{"code":"0","offset":allocation["offset"],"role":"instruction"},
                                "object":{"code":"0","offset":allocation["offset"],"role":"object"}}
                    projector = Projection(from_native, bindings)
                    self.assertEqual(projector.relation("pta","output","object","may-point-to"), (True,False,False))
                    invalid = subprocess.run([binary,str(native),"code:999999"],capture_output=True,text=True)
                    self.assertNotEqual(invalid.returncode,0)
                    self.assertIn("invalid native code constant path", invalid.stderr)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument("--cpython-root", type=Path, default=CPYTHON_ROOT)
    args, unittest_args = parser.parse_known_args()
    CPYTHON_ROOT = args.cpython_root
    unittest.main(argv=[sys.argv[0], *unittest_args])
