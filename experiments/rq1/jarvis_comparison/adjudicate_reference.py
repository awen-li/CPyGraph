#!/usr/bin/env python3
"""Adjudicate JARVIS reference evidence without treating unknown labels as false.

Produces a separate correction ledger and a three-valued reference. Original
reference files, analyzer outputs, and manuscript results are never overwritten.
"""
import argparse
import ast
import builtins
from collections import Counter
import contextlib
import dis
import hashlib
import html
import io
import json
from pathlib import Path
import subprocess
import sys
import types
import typing

ROOT = Path(__file__).resolve().parents[3]
VALIDATION = ROOT / 'benchmarks/jarvis_comparison/reference_validation'
ARTIFACT = ROOT / 'benchmarks/jarvis_comparison/artifact'
OUTPUT = ROOT / 'benchmarks/jarvis_comparison/reference_adjudication'


def read(path):
    return json.loads(path.read_text())


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def save(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, indent=2, sort_keys=True) + '\n')


def rich_witness():
    """Run original RichCommand/main/run bodies with their original decorators.

Only --version is exercised, so Rich rendering and its dependencies are not
needed. The original callback body and actual Click 8.1.3 remain unchanged.
"""
    import click
    assert click.__version__ == '8.1.3'
    file = ARTIFACT / 'inputs/rich-cli/rich_cli/__main__.py'
    tree = ast.parse(file.read_text())
    selected = [n for n in tree.body if isinstance(n, (ast.ClassDef, ast.FunctionDef))
                and n.name in {'RichCommand', 'main', 'run'}]
    assert len(selected) == 3
    whole = compile(file.read_bytes(), str(file), 'exec')
    originals = {c.co_name: c for c in whole.co_consts if isinstance(c, types.CodeType)}
    executable = compile(ast.Module(body=selected, type_ignores=[]), str(file), 'exec')
    extracted = {c.co_name: c for c in executable.co_consts if isinstance(c, types.CodeType)}
    for name in ['RichCommand', 'main', 'run']:
        assert originals[name].co_code == extracted[name].co_code
    env = {'__name__': 'rich_cli.__main__', 'click': click, 'sys': sys,
           'Optional': typing.Optional, 'List': typing.List, 'VERSION': '1.8.0',
           'BOXES': ['none', 'ascii', 'ascii2', 'square', 'rounded', 'heavy', 'double']}
    env['BOX_TEXT'] = ', '.join(sorted(env['BOXES']))
    exec(executable, env)
    assert isinstance(env['main'], env['RichCommand'])
    assert env['main'].callback.__code__.co_code == originals['main'].co_code
    trace = []

    def profile(frame, event, arg):
        if event != 'call' or frame.f_back is None:
            return
        caller = frame.f_back
        if frame.f_code.co_filename == str(file) or caller.f_code.co_filename == str(file):
            trace.append({'caller_module': caller.f_globals.get('__name__'),
                          'caller': caller.f_code.co_name, 'caller_file': caller.f_code.co_filename,
                          'caller_line': caller.f_lineno, 'caller_offset': caller.f_lasti,
                          'target_module': frame.f_globals.get('__name__'), 'target': frame.f_code.co_name,
                          'target_file': frame.f_code.co_filename, 'target_line': frame.f_code.co_firstlineno})
    old_argv = sys.argv
    stdout = io.StringIO()
    try:
        sys.argv = ['rich', '--version']
        with contextlib.redirect_stdout(stdout):
            sys.setprofile(profile)
            try:
                env['run']()
            except SystemExit as error:
                assert error.code in (0, None)
            finally:
                sys.setprofile(None)
    finally:
        sys.argv = old_argv
    assert stdout.getvalue() == '1.8.0\n'
    assert any(e['caller'] == 'run' and e['target'] == '__call__' and e['target_module'] == 'click.core' for e in trace)
    assert any(e['target'] == 'main' and e['caller_module'] == 'click.core' for e in trace)
    assert not any(e['caller'] == 'run' and e['target'] == 'main' for e in trace)
    save(OUTPUT / 'evidence/rich-wrapper.json', {'source_sha256': sha(file), 'click_version': click.__version__,
        'click_source_sha256': {str(p.relative_to(dependencies)): sha(p) for p in sorted((dependencies / 'click').rglob('*.py'))},
        'setup': 'Original class and function bodies, annotations, and decorator expressions extracted without edits; '
                 'original --version path executed using Click 8.1.3. Other application paths not exercised.',
        'stdout': stdout.getvalue(), 'events': trace,
        'finding': 'run invokes an external Click Command.__call__; Click later invokes the original main callback. '
                   'The latter is not a direct run-to-main edge.'})


def color_witness():
    file = ARTIFACT / 'inputs/bpytop/bpytop.py'
    code = compile(file.read_bytes(), str(file), 'exec')
    classes = {c.co_name: c for c in code.co_consts if isinstance(c, types.CodeType)}
    ns = types.SimpleNamespace
    env = {'__name__': 'bpytop', 'Tuple': typing.Tuple, 'List': typing.List,
           'Dict': typing.Dict, 'Union': typing.Union, 'Iterable': typing.Iterable,
           'Term': ns(fg='', bg=''), 'Symbol': ns(title_left='[', title_right=']', meter='x',
               div_up='+', div_down='+', v_line='|'), 'Fx': ns(b='', ub=''),
           'Mv': ns(to=lambda *a: ''), 'Key': ns(mouse={}),
           'CONFIG': ns(custom_cpu_name='', show_disks=False), 'CPU_NAME': 'CPU',
           'create_box': lambda **kw: ''}
    env['Color'] = builtins.__build_class__(types.FunctionType(classes['Color'], env), 'Color')
    color = env['Color']('')
    env['THEME'] = ns(cpu_box=color, mem_box=color, hi_fg=color, title=color,
                      div_line=color, meter_bg=color, gradient={'cpu': [''] * 101})
    env['Meter'] = builtins.__build_class__(types.FunctionType(classes['Meter'], env), 'Meter')
    meter = env['Meter'](0, 2, 'cpu')
    identities = {}
    def walk(c, name):
        identities[c] = name
        for child in c.co_consts:
            if isinstance(child, types.CodeType): walk(child, name + '.' + child.co_name)
    for name in ['Color', 'Meter', 'CpuBox', 'MemBox']:
        walk(classes[name], 'bpytop.' + name)
    events = []
    def profile(frame, event, arg):
        if event == 'call' and frame.f_back and frame.f_code in identities and frame.f_back.f_code in identities:
            events.append({'caller': identities[frame.f_back.f_code], 'target': identities[frame.f_code],
                           'line': frame.f_back.f_lineno, 'offset': frame.f_back.f_lasti})
    def method(owner, name):
        c = next(c for c in classes[owner].co_consts if isinstance(c, types.CodeType) and c.co_name == name)
        return types.FunctionType(c, env)
    cpu = ns(boxes=['cpu'], x=1, y=1, box_x=1, box_y=1, box_width=30, box_height=8)
    mem = ns(boxes=['mem'], x=1, y=1, width=40, height=8, divider=20)
    sys.setprofile(profile)
    try:
        method('CpuBox', '_draw_bg')(cpu)
        method('MemBox', '_draw_bg')(mem)
        env['CONFIG'].show_disks = True
        method('MemBox', '_draw_bg')(mem)
        meter._create(0)
    finally:
        sys.setprofile(None)
    pairs = {(e['caller'], e['target']) for e in events}
    for caller in ['bpytop.CpuBox._draw_bg', 'bpytop.MemBox._draw_bg', 'bpytop.Meter._create']:
        assert (caller, 'bpytop.Color.__call__') in pairs
        assert (caller, 'bpytop.Color.__init__') not in pairs
    save(OUTPUT / 'evidence/bpytop-color-dispatch.json', {
        'source_sha256': sha(file), 'events': events,
        'scope': 'Original native Color and Meter class bodies and box drawing function bodies. '
                 'Color instances are constructed with the original constructor before tracing. '
                 'Theme fields contain those instances, matching Theme._load_theme assignments. '
                 'Terminal output and create_box are stubbed; box geometry is supplied as receiver fields.',
        'static_reasoning': 'Theme._load_theme lines 1320-1322 stores Color instances in theme fields. '
                            'Meter.__init__ line 1616 retains THEME.meter_bg. The three callers invoke these '
                            'objects and contain no Color class construction.'})


FIXTURE_RULES = {
    'sshtunnel.SSHTunnelForwarder._check_tunnel': 'TCP and Unix server receivers are both produced by _make_ssh_forward_server. '
        'The body reads the recorded properties; _StreamForwardServer.local_host returns None. '
        'Socket stubs affect connection outcome, not these property dispatches.',
    'sshtunnel.SSHTunnelForwarder._make_ssh_forward_server': 'A string local_bind_address selects the stream factory. '
        'With _threaded=False it returns _StreamForwardServer, whose constructor is then invoked. '
        'Entry to the package constructor precedes its external superclass initialization.',
    'sshtunnel.SSHTunnelForwarder._stop_transport': 'The package appends constructed Unix servers to _server_list. '
        'The loop reads local_address and remote_address before shutting each server down. '
        'Stubbing shutdown and transport operations does not create these attribute accesses.',
    'sshtunnel.SSHTunnelForwarder.local_bind_address': 'With one started tunnel, the original property directly reads '
        'self.local_bind_addresses. The receiver class defines that property.',
    'sshtunnel.SSHTunnelForwarder.local_bind_host': 'With one started tunnel, the original property directly reads '
        'self.local_bind_hosts. The receiver class defines that property.',
    'sshtunnel.SSHTunnelForwarder.local_bind_port': 'With one started tunnel, the original property directly reads '
        'self.local_bind_ports. The receiver class defines that property.',
    'sshtunnel.SSHTunnelForwarder.start': 'After successful _create_tunnels, _server_list can contain a Unix server. '
        'The thread-name expression reads its local_port property. The fixture replaces tunnel creation and '
        'thread startup, but the string-address branch of _make_ssh_forward_server supplies this receiver state.',
    'sshtunnel._ForwardServer.handle_error': 'A constructed TCP server retains RequestHandlerClass with remote_address. '
        'The original error handler reads self.remote_address, invoking the package property before logging.',
    'bpytop.Init.draw_bg': 'Init.start stores Graph instances in initbg_up and initbg_down. draw_bg calls those '
        'instances at line 5092, which dispatches to Graph.__call__. Terminal stubs do not change these fields or methods.',
}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--rich-witness', action='store_true')
    parser.add_argument('--color-witness', action='store_true')
    args = parser.parse_args()
    assert sys.version_info[:2] == (3, 10)
    if args.rich_witness:
        rich_witness()
        return
    if args.color_witness:
        color_witness()
        return
    OUTPUT.mkdir(parents=True, exist_ok=True)
    manifest = read(VALIDATION / 'manifest.json')
    for file, expected in manifest['files'].items():
        assert sha(VALIDATION / file) == expected, file
    subprocess.run([sys.executable, str(Path(__file__).resolve()), '--rich-witness'], cwd=ROOT, check=True)
    subprocess.run([sys.executable, str(Path(__file__).resolve()), '--color-witness'], cwd=ROOT, check=True)
    raw = read(VALIDATION / 'candidates.json')
    inventory = {p.name[:-5]: read(p) for p in (VALIDATION / 'inventory').glob('*.json')}
    decisions = []
    for item in raw:
        project, caller, target = item['project'], item['caller'], item['target']
        events = item['runtime_sites']
        decision = {'project': project, 'caller': caller, 'target': target,
                    'upstream_present': item['upstream_present'], 'label': 'unresolved',
                    'reviewer': 'Codex technical adjudication', 'human_author_review': 'not claimed',
                    'rationale': 'No sufficient positive or negative evidence adjudicated for this edge.', 'evidence': []}
        if events:
            scope = item['independent_evidence']
            if scope == 'direct_entry_in_isolated_fixture':
                rationale = FIXTURE_RULES.get(caller)
                # Other reference edges seen inside a fixture remain unresolved
                # until their state/dispatch reasoning is inspected explicitly.
                if rationale is None:
                    decisions.append(decision)
                    continue
            else:
                assert scope == 'direct_entry_in_package_workload'
                rationale = ('Recorded entry into the target native code object from the caller in unchanged-package execution. '
                             'Caller offset and source statement agree. The edge is feasible regardless of whether '
                             'the call is explicit, a property access, or an implicit Python protocol operation.')
            for event in events:
                assert event['event_kind'] == 'function_entry'
                assert any(op['offset'] == event['caller_offset'] for op in event['bytecode_context'])
            decision.update(label='present', rationale=rationale, evidence=[{
                'file': '../reference_validation/evidence/' + project + '.json', 'scope': scope,
                'sites': [{'caller_file': e['caller_file'], 'caller_line': e['caller_line'], 'caller_offset': e['caller_offset'],
                           'target_file': e['target_file'], 'target_first_line': e['target_first_line']} for e in events]}])
        decisions.append(decision)
    indexed = {(d['project'], d['caller'], d['target']): d for d in decisions}
    # Review all original labels in the two smallest applications, including
    # constructor, receiver-field, nested-function and default-callback flows.
    for d in decisions:
        if d['upstream_present'] and d['project'] in {'TextRank4ZH', 'rich-cli'}:
            d.update(label='present', rationale=(
                'Source inspection: the caller contains the call or constructor invocation. '
                'TextRank receiver fields seg, ws and ss are initialized to the corresponding package classes; '
                'sort_sentences defaults sim_func to get_similarity. Rich CLI calls occur in its original callback '
                'body; nested print_usage belongs to main, and CodeBlock.create constructs cls. '
                'These are may-call edges for the named-function-root comparison.'),
                evidence=[{'file': '../reference_validation/inventory/' + d['project'] + '.json',
                           'caller_definitions': inventory[d['project']]['declarations'].get(d['caller'], []),
                           'target_definitions': inventory[d['project']]['declarations'].get(d['target'], [])}])
    removals = {
        ('bpytop', 'bpytop.Init.draw_bg', 'bpytop.Graph.__init__'): (
            'The only package assignments to initbg_up/down construct Graph instances in Init.start; '
            'draw_bg invokes those instances, not the Graph class. The corresponding target is Graph.__call__. '
            'Reject the constructor edge under package-defined state transitions, excluding arbitrary external monkey-patching.',
            '../reference_validation/evidence/bpytop.json'),
        ('rich-cli', 'rich_cli.__main__', 'rich_cli.__main__.ForceWidth.__init__'): (
            'The module defines and stores the ForceWidth class but does not instantiate it. '
            'The constructor invocation is inside main at line 688. Class-body execution is not instance initialization, '
            'and a module-to-run-to-callback path is not a direct module-to-constructor edge.',
            'evidence/static-negative-checks.json'),
        ('rich-cli', 'rich_cli.__main__.run', 'rich_cli.__main__.main'): (
            'The original click.command decorator binds main to a RichCommand instance. run invokes external '
            'Click Command.__call__; Click later calls the original callback. No direct run-to-original-main edge '
            'exists under the direct-call contract. This rejects the direct edge, not callback reachability.',
            'evidence/rich-wrapper.json'),
    }
    for key, (reason, evidence) in removals.items():
        assert indexed[key]['upstream_present']
        indexed[key].update(label='absent', rationale=reason, evidence=[{'file': evidence}])
    for caller in ['bpytop.CpuBox._draw_bg', 'bpytop.MemBox._draw_bg', 'bpytop.Meter._create']:
        bad = indexed[('bpytop', caller, 'bpytop.Color.__init__')]
        good = indexed[('bpytop', caller, 'bpytop.Color.__call__')]
        assert bad['upstream_present']
        bad.update(label='absent', rationale='Theme fields hold Color instances; this call invokes the instance, '
                   'not its class constructor. Source inspection and execution of the original bodies agree.',
                   evidence=[{'file': 'evidence/bpytop-color-dispatch.json'}])
        good.update(label='present', rationale='The original body invokes a theme Color instance. '
                    'The native Color.__call__ body is entered at the recorded call site.',
                    evidence=[{'file': 'evidence/bpytop-color-dispatch.json'}])
    rich = ARTIFACT / 'inputs/rich-cli/rich_cli/__main__.py'
    code = compile(rich.read_bytes(), str(rich), 'exec')
    force_ops = [op for op in dis.get_instructions(code) if op.argval == 'ForceWidth']
    assert {op.opname for op in force_ops} == {'LOAD_CONST', 'STORE_NAME'}
    bp = ARTIFACT / 'inputs/bpytop/bpytop.py'
    writes = []
    for n in ast.walk(ast.parse(bp.read_text())):
        if isinstance(n, ast.Assign):
            for target in n.targets:
                if isinstance(target, ast.Attribute) and target.attr in {'initbg_up', 'initbg_down'}:
                    writes.append({'line': n.lineno, 'target': ast.unparse(target), 'value': ast.unparse(n.value)})
    assert len(writes) == 2 and all(w['value'].startswith('Graph(') for w in writes)
    save(OUTPUT / 'evidence/static-negative-checks.json', {
        'source_sha256': {str(p.relative_to(ROOT)): sha(p) for p in [rich, bp]}, 'graph_instance_assignments': writes,
        'module_ForceWidth_name_operations': [{'offset': op.offset, 'opcode': op.opname, 'operand': op.argrepr} for op in force_ops]})
    corrections = [d for d in decisions if (d['label'] == 'present' and not d['upstream_present'])
                   or (d['label'] == 'absent' and d['upstream_present'])]
    assert sum(d['label'] == 'present' for d in corrections) == 103
    assert sum(d['label'] == 'absent' for d in corrections) == 6
    counts = {}
    for project in inventory:
        selected = [d for d in decisions if d['project'] == project]
        counts[project] = {'all_candidates': dict(Counter(d['label'] for d in selected)),
            'upstream_positives': dict(Counter(d['label'] for d in selected if d['upstream_present'])),
            'additions': sum(d['label'] == 'present' and not d['upstream_present'] for d in selected),
            'removals': sum(d['label'] == 'absent' and d['upstream_present'] for d in selected)}
        save(OUTPUT / 'labels' / (project + '.json'), selected)
    report = {'status': 'Adjudicated corrections; complete reference certification not achieved',
        'contract': 'Direct named application call relation, including package-defined implicit Python operations. '
                    'Do not collapse paths through external Python wrappers. Preserve the current qualified-name projection. '
                    'Comprehension and generator observations remain separate in this evidence subset.',
        'reviewer': 'Codex technical adjudication; no claim of human author agreement',
        'projects': counts, 'confirmed_additions': 103, 'confirmed_removals': 6,
        'unresolved_upstream_positives': sum(d['upstream_present'] and d['label'] == 'unresolved' for d in decisions),
        'unresolved_policy': 'Unresolved is neither a positive nor a negative label. No closed-world accuracy scores '
                             'or purported fully corrected ground truth are generated from this partial review.',
        'remaining': 'Unconfirmed original positive labels still need semantic validation. Windows-only helper calls '
                     'need an explicit platform/root scope. Unobserved candidates require source-based reasoning; '
                     'trace absence is not proof of impossibility.',
        'original_reference_and_results_unchanged': True}
    save(OUTPUT / 'corrections.json', corrections)
    save(OUTPUT / 'report.json', report)
    panels = []
    for d in corrections:
        panels.append('<details><summary>' + html.escape(d['label'] + ': ' + d['caller'] + ' → ' + d['target'])
                      + '</summary><pre>' + html.escape(json.dumps(d, indent=2)) + '</pre></details>')
    (OUTPUT / 'review.html').write_text('<!doctype html><meta charset="utf-8"><title>Reference adjudication</title>'
        '<style>body{font:16px/1.5 system-ui;max-width:1100px;margin:32px auto}pre{white-space:pre-wrap;font:13px monospace}'
        'details{padding:10px;border-bottom:1px solid #ddd}</style><h1>Reference adjudication</h1><pre>'
        + html.escape(json.dumps(report, indent=2)) + '</pre>' + ''.join(panels))
    save(OUTPUT / 'manifest.json', {'script_sha256': sha(Path(__file__)), 'validation_manifest_sha256': sha(VALIDATION / 'manifest.json'),
         'files': {str(p.relative_to(OUTPUT)): sha(p) for p in sorted(OUTPUT.rglob('*')) if p.is_file() and p.name != 'manifest.json'}})
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
