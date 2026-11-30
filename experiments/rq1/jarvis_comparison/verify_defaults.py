#!/usr/bin/env python3
"""Reproduce the matched comparison with both tools' default sensitivity.

Uses preserved inputs and evidence-adjusted references, without diagnostic
build directories. Existing runs are never overwritten.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import statistics
import sys

from identities import SourceDomain

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / 'experiments'))
from resource_monitor import run_monitored

BENCH = ROOT / 'benchmarks/jarvis_comparison'
PROJECTS = ['bpytop', 'sshtunnel', 'sqlparse', 'furl', 'rich-cli', 'TextRank4ZH']


def read(path):
    return json.loads(path.read_text())


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def save(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, indent=2, sort_keys=True) + '\n')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--driver', type=Path, required=True)
    parser.add_argument('--python', type=Path, required=True)
    parser.add_argument('--jarvis', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--repetitions', type=int, default=5)
    args = parser.parse_args()
    if args.repetitions < 2:
        parser.error('at least two repetitions are required for timing variation')
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=False)
    corrections = read(Path(__file__).with_name('identity_corrections.json'))
    report = {'configuration': {'cpygraph': 'default insensitive, bound 32; external summaries disabled',
                               'jarvis': 'default sensitivity: no --precision; no --decy',
                               'timeout_seconds': 1800, 'memory_limit_bytes': 32 * 1024**3,
                               'repetitions': args.repetitions},
              'reference': 'Published EA relation with recorded evidence-backed adjustments',
              'inherited_positive_labels_not_independently_revalidated': 566,
              'projects': {}}
    inputs = {}
    totals = {tool: dict(tp=0, fp=0, fn=0) for tool in ['cpygraph', 'jarvis']}
    for project in PROJECTS:
        source = (BENCH / 'artifact/inputs' / project).resolve()
        roots = source / 'analysis-roots.txt'
        files = sorted(source.rglob('*.py'))
        for path in [*files, roots]:
            inputs[str(path.relative_to(ROOT))] = sha(path)
        reference_path = BENCH / 'corrected_reference/references' / (project + '.json')
        inputs[str(reference_path.relative_to(ROOT))] = sha(reference_path)
        reference = set(map(tuple, read(reference_path)['edges']))
        domain = SourceDomain(source, corrections.get(project, {}))
        observed = {}
        times = {tool: [] for tool in totals}
        for repeat in range(1, args.repetitions + 1):
            for tool in (['cpygraph', 'jarvis'] if repeat % 2 else ['jarvis', 'cpygraph']):
                folder = output / 'runs' / project / tool / str(repeat)
                folder.mkdir(parents=True)
                graph = folder / 'graph.json'
                if tool == 'cpygraph':
                    command = [str(args.driver.resolve()), str(source), str(roots)]
                else:
                    command = [str(args.python.absolute()), str(args.jarvis.resolve()),
                               *map(str, files), '--package', str(source),
                               '--entry_point', *roots.read_text().splitlines(), '-o', str(graph)]
                with (graph if tool == 'cpygraph' else folder / 'stdout.log').open('wb') as out, (folder / 'stderr.log').open('wb') as err:
                    result = run_monitored(command, cwd=ROOT, stdout=out, stderr=err,
                        environment={**os.environ, 'PYTHONHASHSEED': '0', 'PYTHONDONTWRITEBYTECODE': '1'},
                        timeout_seconds=1800, memory_limit_bytes=32 * 1024**3)
                resources = result.resources.to_json()
                save(folder / 'run.json', {'command': command, 'exit_code': result.exit_code,
                                          'resources': resources})
                if result.exit_code or resources['timed_out'] or resources['memory_limit_exceeded']:
                    raise RuntimeError(f'{project}/{tool}/{repeat} failed; inspect {folder}')
                raw = read(graph)
                edges = set(map(tuple, raw['edges'])) if tool == 'cpygraph' else {
                    (caller, target) for caller, targets in raw.items() for target in targets}
                predicted, excluded = domain.project(edges)
                if tool in observed and observed[tool] != predicted:
                    raise RuntimeError(f'non-reproducible predictions: {project}/{tool}')
                observed[tool] = predicted
                times[tool].append(resources['wall_seconds'])
                if repeat == 1:
                    save(output / 'scores' / project / (tool + '.json'), {
                        'predictions': sorted(predicted), 'reference': sorted(reference),
                        'tp': sorted(predicted & reference), 'fp': sorted(predicted - reference),
                        'fn': sorted(reference - predicted), 'projection': excluded})
        row = {}
        for tool, predicted in observed.items():
            tp, fp, fn = len(predicted & reference), len(predicted - reference), len(reference - predicted)
            row[tool] = dict(tp=tp, fp=fp, fn=fn, precision=tp/(tp+fp) if tp+fp else None,
                             recall=tp/(tp+fn) if tp+fn else None,
                             seconds=times[tool], median_seconds=statistics.median(times[tool]),
                             sample_std_seconds=statistics.stdev(times[tool]))
            for key in totals[tool]:
                totals[tool][key] += row[tool][key]
        report['projects'][project] = row
        save(output / 'summary.json', report)
        print(project, {tool: {k: row[tool][k] for k in ['tp', 'fp', 'fn']} for tool in row}, flush=True)
    for values in totals.values():
        values['precision'] = values['tp'] / (values['tp'] + values['fp'])
        values['recall'] = values['tp'] / (values['tp'] + values['fn'])
    report['totals'] = totals
    save(output / 'summary.json', report)
    sources = [p for parent in ['cpygraph', 'experiments/rq1/jarvis_comparison']
               for p in (ROOT / parent).rglob('*') if p.suffix in ['.cpp', '.h', '.py']]
    save(output / 'manifest.json', {'inputs': inputs,
        'sources': {str(p.relative_to(ROOT)): sha(p) for p in sources},
        'executables': {str(p.resolve()): sha(p.resolve()) for p in [args.driver, args.python, args.jarvis]},
        'outputs': {str(p.relative_to(output)): sha(p) for p in output.rglob('*') if p.is_file()}})
    print(json.dumps(totals, indent=2))


if __name__ == '__main__':
    main()
