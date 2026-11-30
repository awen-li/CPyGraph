#!/usr/bin/env python3
"""Decode native bytecode with its matching CPython interpreter; execute no package code."""
import hashlib
import json
from pathlib import Path
import sys
ROOT = Path(__file__).resolve().parents[3]

def decode_worker():
    import dis
    import importlib.util
    import marshal
    import types

    def stable_repr(value):
        if isinstance(value, types.CodeType):
            return "code:" + value.co_name
        if isinstance(value, frozenset):
            return "frozenset({" + ", ".join(sorted(stable_repr(x) for x in value)) + "})"
        if isinstance(value, tuple):
            return "(" + ", ".join(stable_repr(x) for x in value) + ("," if len(value) == 1 else "") + ")"
        return repr(value)

    results = []
    for record in json.load(sys.stdin):
        path = ROOT / record["path"]
        data = path.read_bytes()
        if hashlib.sha256(data).hexdigest() != record["sha256"]:
            raise ValueError(f"frozen input hash mismatch: {path}")
        if data[:4] != importlib.util.MAGIC_NUMBER:
            raise ValueError(f"runtime magic mismatch: {path}")
        root = marshal.loads(data[16:])
        codes = []

        def visit(code, indices, parents):
            instructions = list(dis.get_instructions(code))
            identity = "/".join(map(str, indices)) or "root"
            names = parents + [code.co_name]
            codes.append({
                "id": identity, "name": code.co_name,
                "qualified_name": ".".join(names),
                "first_line": code.co_firstlineno, "filename": code.co_filename,
                "flags": code.co_flags, "argcount": code.co_argcount,
                "posonlyargcount": code.co_posonlyargcount,
                "kwonlyargcount": code.co_kwonlyargcount,
                "varnames": list(code.co_varnames), "freevars": list(code.co_freevars),
                "cellvars": list(code.co_cellvars), "names": list(code.co_names),
                "instructions": [{
                    "offset": i.offset, "opname": i.opname, "arg": i.arg,
                    "argrepr": (stable_repr(i.argval) if i.opname in {"LOAD_CONST", "RETURN_CONST"}
                                else i.argrepr),
                    "argval": (i.argval if isinstance(i.argval, (str, int, float, bool, type(None)))
                               else None),
                    "starts_line": i.starts_line, "is_jump_target": i.is_jump_target,
                } for i in instructions],
                "exception_entries": [dict(zip(("start", "end", "target", "depth", "lasti"), e))
                                      for e in getattr(dis.Bytecode(code), "exception_entries", [])],
                "instruction_count": len(instructions),
            })
            for index, item in enumerate(code.co_consts):
                if isinstance(item, types.CodeType):
                    visit(item, indices + [index], names)
        visit(root, [], [])
        results.append({"input": record, "codes": codes})
    json.dump(results, sys.stdout)


if __name__ == "__main__":
    decode_worker()
