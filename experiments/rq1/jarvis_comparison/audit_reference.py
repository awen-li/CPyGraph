#!/usr/bin/env python3
"""Validate JARVIS reference provenance and collect independent positive evidence.

Does not change reference labels, analyzer results, or the manuscript. Runtime
absence is never a negative label. Run with the CPython 3.10 comparison interpreter.
"""
import argparse
import ast
from collections import Counter
import dis
import hashlib
import html
import inspect
import json
import os
from pathlib import Path
import subprocess
import sys
import types

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / 'experiments/rq1/jarvis_comparison'))
from identities import SourceDomain

PROJECTS = ['bpytop', 'sshtunnel', 'sqlparse', 'furl', 'rich-cli', 'TextRank4ZH']
ARTIFACT = ROOT / 'benchmarks/jarvis_comparison/artifact'
UPSTREAM = ROOT / 'builds/baselines/jarvis-upstream/Jarvis'
WITNESSES = {name: ('package_workload' if name in {'sqlparse', 'furl'} else 'isolated_fixture')
             for name in ['sqlparse', 'furl', 'sshtunnel', 'bpytop']}


def read(path):
    return json.loads(path.read_text())


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def save(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(data, indent=2, sort_keys=True) + '\n')


def edges(data):
    return {(a, b) for a, bs in data.items() for b in bs}


def collect(project, output):
    """Replay established workloads with exact frame identities and no score input."""
    assert sys.version_info[:2] == (3, 10), sys.version
    scope = WITNESSES[project]
    script = Path(__file__).with_name('witnesses') / (project + '.py')
    prefix = script.read_text()
    tree = ast.parse(prefix, filename=str(script))
    # Retain workload/setup statements; replace only the diagnostic profiler.
    replacements = 0
    for node in ast.walk(tree):
        if (isinstance(node, ast.Call) and isinstance(node.func, ast.Attribute)
                and isinstance(node.func.value, ast.Name) and node.func.value.id == 'sys'
                and node.func.attr == 'setprofile' and node.args
                and isinstance(node.args[0], ast.Name) and node.args[0].id == 'trace'):
            node.args[0] = ast.copy_location(ast.Name(id='_validation_trace', ctx=ast.Load()), node.args[0])
            replacements += 1
    assert replacements == 1
    source = ARTIFACT / 'inputs' / project
    code_index = {}
    hashes = {}
    source_lines = {}
    for file in sorted(source.rglob('*.py')):
        rel = file.relative_to(source)
        assert file.read_bytes() == (ARTIFACT / 'inputs' / project / rel).read_bytes()
        hashes[str(rel)] = digest(file)
        source_lines[str(rel)] = file.read_text().splitlines()
        parts = list(rel.with_suffix('').parts)
        if parts[-1] == '__init__':
            parts.pop()
        module = '.'.join(parts)

        def walk(code, name):
            code_index[(str(file), code.co_firstlineno, code.co_name)] = (name, code, str(rel))
            for child in code.co_consts:
                if isinstance(child, types.CodeType):
                    walk(child, name + '.' + child.co_name)

        walk(compile(file.read_bytes(), str(file), 'exec'), module)
    events = Counter()

    def trace(frame, event, arg):
        if event != 'call' or frame.f_back is None:
            return
        caller = frame.f_back
        a = code_index.get((caller.f_code.co_filename, caller.f_code.co_firstlineno, caller.f_code.co_name))
        b = code_index.get((frame.f_code.co_filename, frame.f_code.co_firstlineno, frame.f_code.co_name))
        if not a or not b:
            return
        generator = bool(frame.f_code.co_flags & (inspect.CO_GENERATOR | inspect.CO_COROUTINE | inspect.CO_ASYNC_GENERATOR))
        # In CPython 3.10 a profile 'call' for a generator means execution or
        # resumption, not its earlier construction at a potentially different site.
        kind = 'generator_execution' if generator else 'function_entry'
        events[(a[0], b[0], a[2], caller.f_lineno, caller.f_lasti,
                caller.f_code.co_firstlineno, b[2], frame.f_code.co_firstlineno,
                frame.f_lasti, kind)] += 1

    namespace = {'__name__': '__main__', '__file__': str(script), '_validation_trace': trace}
    try:
        exec(compile(ast.fix_missing_locations(tree), str(script), 'exec'), namespace)
    finally:
        sys.setprofile(None)
    records = []
    for key, count in sorted(events.items()):
        a, b, file, line, offset, first, target_file, target_line, target_offset, kind = key
        code = next(c for n, c, f in code_index.values() if n == a and f == file and c.co_firstlineno == first)
        instructions = list(dis.get_instructions(code))
        ix = max((i for i, op in enumerate(instructions) if op.offset <= offset), default=0)
        records.append({'caller': a, 'target': b, 'caller_file': file, 'caller_line': line,
                        'caller_offset': offset, 'caller_first_line': first,
                        'target_file': target_file, 'target_first_line': target_line,
                        'target_offset': target_offset, 'event_kind': kind, 'count': count,
                        'source_context': [{'line': i + 1, 'text': source_lines[file][i]}
                                           for i in range(max(0, line - 4), min(len(source_lines[file]), line + 3))],
                        'bytecode_context': [{'offset': op.offset, 'opcode': op.opname, 'operand': op.argrepr}
                                             for op in instructions[max(0, ix - 4):ix + 3]]})
    dependencies = {}
    for name, module in list(sys.modules.items()):
        file = getattr(module, '__file__', None)
        if file and name.split('.')[0] in {'six', 'orderedmultidict'} and Path(file).is_file():
            dependencies[name] = {'path': file, 'sha256': digest(Path(file))}
    save(output / 'evidence' / (project + '.json'), {
        'python': sys.version, 'scope': scope, 'workload_script': str(script.relative_to(ROOT)),
        'workload_script_sha256': digest(script), 'executed_prefix_sha256': hashlib.sha256(prefix.encode()).hexdigest(),
        'source_sha256': hashes, 'dependencies': dependencies, 'events': records,
        'workload_errors': namespace.get('errors', []),
        'limits': 'No negative labels from missing events. No folding of comprehension frames. '
                  'Generator execution is separate from direct function entry. '
                  'Isolated fixtures do not prove production-state reachability.'})


def render(output, findings, candidates):
    blocks = []
    for item in candidates:
        title = item['project'] + ': ' + item['caller'] + ' → ' + item['target']
        detail = dict(item)
        detail.pop('caller'); detail.pop('target'); detail.pop('project')
        blocks.append('<details><summary>' + html.escape(title) + '</summary><pre>'
                      + html.escape(json.dumps(detail, indent=2)) + '</pre></details>')
    document = '''<!doctype html><html lang="en"><meta charset="utf-8">
<title>JARVIS reference validation</title><style>
body{font:16px/1.5 system-ui;max-width:1100px;margin:32px auto;padding:0 24px}
pre{white-space:pre-wrap;font:13px/1.5 monospace;background:#f5f5f5;padding:16px}
details{border-bottom:1px solid #ddd;padding:8px}input{width:95%;padding:10px}
</style><h1>JARVIS reference validation</h1>
<p>Audit evidence only. The upstream reference and all reported scores are unchanged.
No candidate has been certified by authors in this audit. A missing trace is not a negative label.
Generator execution, anonymous frames, and isolated fixtures require separate interpretation.</p>
<h2>Audit summary</h2><pre>''' + html.escape(json.dumps(findings, indent=2)) + '''</pre>
<h2>Candidate evidence</h2><input aria-label="Filter" placeholder="Filter package or function" oninput="for(const d of document.querySelectorAll('details'))d.hidden=!d.textContent.toLowerCase().includes(this.value.toLowerCase())">
''' + '\n'.join(blocks) + '</html>'
    (output / 'review.html').write_text(document)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, default=ROOT / 'benchmarks/jarvis_comparison/reference_validation')
    parser.add_argument('--witness', choices=list(WITNESSES))
    args = parser.parse_args()
    output = args.output.resolve()
    if args.witness:
        collect(args.witness, output)
        return
    assert sys.version_info[:2] == (3, 10), 'Use the comparison CPython 3.10 interpreter.'
    output.mkdir(parents=True, exist_ok=True)
    (output / 'evidence').mkdir(exist_ok=True)
    corrections = read(ROOT / 'experiments/rq1/jarvis_comparison/identity_corrections.json')
    findings = {'status': 'reference validation; no labels changed; author review pending',
                'upstream_commit': subprocess.check_output(['git', 'rev-parse', 'HEAD'], cwd=UPSTREAM.parent, text=True).strip(),
                'reference_method_source': 'https://arxiv.org/html/2305.05949v5#S4.SS1',
                'reference_method': 'Authors describe execution traces followed by manual inspection; '
                                    'implicit interpreter calls are filtered. The text does not precisely enumerate '
                                    'which package-defined implicit calls are included.',
                'scope': 'Strict direct-frame evidence subset of the existing named synchronous '
                         'application comparison. No external-frame skipping; no constructor/__call__ substitution.',
                'comparison_projection_note': 'The current CPyGraph experiment driver folds comprehension '
                         'caller frames into their enclosing function. This audit retains those events separately '
                         'and does not use them in its direct-entry counts. Generator execution is also separate.',
                'projects': {}}
    candidates = []
    for project in PROJECTS:
        ref_path = ARTIFACT / 'references' / (project + '.json')
        origin = UPSTREAM / 'ground_truth/macro_benchmark' / project / 'EA.json'
        assert ref_path.read_bytes() == origin.read_bytes()
        source = ARTIFACT / 'inputs' / project
        hashes = {}
        for file in sorted(source.rglob('*.py')):
            rel = file.relative_to(source)
            original = UPSTREAM / 'dataset/macro_benchmark/pj' / project
            if project == 'rich-cli':
                original /= 'src'
            assert file.read_bytes() == (original / rel).read_bytes(), file
            hashes[str(rel)] = digest(file)
        domain = SourceDomain(source, corrections.get(project, {}))
        raw = edges(read(ref_path))
        reference, audit = domain.project(raw)
        canonical = set(map(tuple, read(ARTIFACT / 'normalized' / project / 'reference.json')['edges']))
        assert reference == canonical
        # Record duplicate source names (e.g., property accessors) instead of
        # claiming that a qualified name always identifies one code object.
        declarations = {}
        for file in sorted(source.rglob('*.py')):
            rel = file.relative_to(source)
            parts = list(rel.with_suffix('').parts)
            if parts[-1] == '__init__': parts.pop()
            def visit(node, name):
                if isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef, ast.ClassDef)):
                    name += '.' + node.name
                    declarations.setdefault(name, []).append({'file': str(rel), 'line': node.lineno, 'end_line': node.end_lineno,
                        'kind': type(node).__name__, 'decorators': [ast.unparse(x) for x in node.decorator_list]})
                for child in ast.iter_child_nodes(node):
                    visit(child, name)
            visit(ast.parse(file.read_text()), '.'.join(parts))
        save(output / 'inventory' / (project + '.json'), {
            'source_sha256': hashes, 'declarations': declarations, 'reference_projection': audit})
        scores = ROOT / 'benchmarks/jarvis_comparison/corrected_reference/scores' / project
        current = read(scores / 'cpygraph.json')
        baseline = read(scores / 'jarvis.json')
        pred = set(map(tuple, current['predictions']))
        jarvis = set(map(tuple, baseline['predictions']))
        assert set(map(tuple, current['original']['tp'] + current['original']['fn'])) == reference
        assert set(map(tuple, baseline['original']['tp'] + baseline['original']['fn'])) == reference
        witness_events = []
        scope = None
        if project in WITNESSES:
            command = [sys.executable, str(Path(__file__).resolve()), '--output', str(output), '--witness', project]
            result = subprocess.run(command, cwd=ROOT, env={**os.environ, 'PYTHONDONTWRITEBYTECODE': '1'},
                                    stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=60)
            (output / 'evidence' / (project + '.log')).write_text(result.stdout + result.stderr)
            assert result.returncode == 0, (project, result.stderr)
            witness = read(output / 'evidence' / (project + '.json'))
            witness_events = witness['events']; scope = witness['scope']
        direct = {}; other = []
        for event in witness_events:
            pair, _ = domain.project([(event['caller'], event['target'])])
            if pair and event['event_kind'] == 'function_entry':
                edge = next(iter(pair))
                direct.setdefault(edge, []).append(event)
            else:
                other.append(event)
        all_edges = reference | pred | jarvis | set(direct)
        for a, b in sorted(all_edges):
            edge = (a, b)
            events = direct.get(edge, [])
            candidates.append({'project': project, 'caller': a, 'target': b,
                'upstream_present': edge in reference,
                'independent_evidence': 'direct_entry_in_' + scope if events else 'not_established_by_this_audit',
                'author_review': 'pending', 'final_label': None,
                'caller_definitions': declarations.get(a, [domain.symbols.get(a)]),
                'target_definitions': declarations.get(b, [domain.symbols.get(b)]),
                'runtime_sites': events})
        witnessed_missing = set(direct) - reference
        record = {'reference_sha256': digest(ref_path), 'reference_matches_upstream': True,
            'source_files': len(hashes), 'sources_match_upstream': True,
            'raw_reference_edges': len(raw), 'projected_reference_edges': len(reference),
            'projection_matches_existing': True, 'duplicate_declaration_names': {n: ds for n, ds in declarations.items() if len(ds) > 1},
            'runtime_scope': scope, 'direct_entry_edges': len(direct),
            'direct_entries_missing_from_reference': [list(e) for e in sorted(witnessed_missing)],
            'current_cpygraph_fp_with_direct_entry_evidence': len(witnessed_missing & pred),
            'other_runtime_events': len(other), 'author_review_complete': False}
        shipped_path = UPSTREAM / 'reproducing_RQ2/macro_benchmark' / project / 'jarvis/jarvis_EA.json'
        if shipped_path.exists():
            shipped, _ = domain.project(edges(read(shipped_path)))
            record['shipped_jarvis_projected_counts'] = {'tp': len(shipped & reference), 'fp': len(shipped - reference), 'fn': len(reference - shipped)}
        findings['projects'][project] = record
        save(output / 'evidence' / (project + '-excluded-events.json'), other)
    findings['specific_findings'] = [
        {'project': 'sqlparse', 'status': 'confirmed ordinary-call omissions under the application edge relation',
         'caller': 'sqlparse.engine.grouping.group',
         'targets': ['sqlparse.engine.grouping.group_arrays', 'sqlparse.engine.grouping.group_as',
                     'sqlparse.engine.grouping.group_assignment'],
         'evidence': 'The function list at grouping.py:398-437 includes these functions and invokes func(stmt). '
                     'Unchanged-package execution enters their code objects from group. Native caller offsets '
                     'and source lines are recorded per event.',
         'action': 'Propose additions after author review; leave the upstream file unchanged.'},
        {'project': 'bpytop', 'status': 'constructor/callable-instance discrepancy supported by source and fixture',
         'caller': 'bpytop.Init.draw_bg', 'upstream_target': 'bpytop.Graph.__init__',
         'observed_target': 'bpytop.Graph.__call__',
         'evidence': 'Init.start creates Graph instances at bpytop.py:5070-5071. Init.draw_bg invokes those '
                     'instances at line 5092. The original native bodies enter Graph.__call__ in the fixture.',
         'qualification': 'The fixture uses initialized Graph instances and stubbed terminal operations. '
                          'This is not a proof of impossibility under arbitrary external reassignment.',
         'action': 'Review the constructor label separately from adding the observed callable-instance edge.'},
        {'project': 'rich-cli', 'status': 'platform and external-wrapper boundary require adjudication',
         'evidence': 'win_vt.py has different Windows and non-Windows definitions of the same function. '
                     'The Windows body calls two helpers absent from the reference. __main__.main is '
                     'decorated by Click, so run-to-main must distinguish a direct call from a callback '
                     'reached through external wrapper frames.',
         'action': 'Do not label platform-dependent helpers or collapse external callbacks without a scope decision.'},
        {'project': 'all', 'status': 'qualified-name ambiguity recorded',
         'evidence': 'Property getters/setters and platform/version alternatives can share a qualified name. '
                     'The inventory retains all declaration lines instead of selecting only the last declaration.',
         'action': 'Review at native code-object/line granularity before projecting to the shared qualified-name relation.'},
    ]
    save(output / 'candidates.json', candidates)
    findings['totals'] = {'projected_reference_edges': sum(x['projected_reference_edges'] for x in findings['projects'].values()),
                          'candidate_edges': len(candidates),
                          'author_reviewed_edges': 0}
    findings['limitations'] = [
        'This is not an exhaustive independent reconstruction of all six call graphs.',
        'Runtime evidence proves only observed behavior. Unobserved and unresolved candidates remain unlabeled.',
        'Fixture evidence requires manual validation of receiver states and external stubs.',
        'Anonymous and generator events are retained separately rather than silently projected.',
        'Existing scores are preserved; no adjusted accuracy claim is produced.']
    save(output / 'report.json', findings)
    render(output, findings, candidates)
    save(output / 'manifest.json', {'script_sha256': digest(Path(__file__)), 'python': sys.version,
         'command': ['builds/baselines/jarvis-python310/bin/python', 'experiments/rq1/jarvis_comparison/audit_reference.py'],
         'comparison_driver_sha256': digest(ROOT / 'experiments/rq1/jarvis_comparison/cg_driver.cpp'),
         'files': {str(p.relative_to(output)): digest(p) for p in sorted(output.rglob('*'))
                   if p.is_file() and p.name != 'manifest.json'}})
    print(json.dumps({'output': str(output), 'totals': findings['totals'], 'projects': {
        name: {k: value[k] for k in ['projected_reference_edges', 'direct_entry_edges', 'current_cpygraph_fp_with_direct_entry_evidence']}
        for name, value in findings['projects'].items()}}, indent=2))


if __name__ == '__main__':
    main()
