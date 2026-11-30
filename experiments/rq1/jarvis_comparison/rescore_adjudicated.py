#!/usr/bin/env python3
"""Apply evidence-backed reference corrections equally to archived tool outputs.

This is a corrected-upstream-reference comparison, not a claim that every
inherited upstream label has been independently validated. No analyzer rerun is
needed for a reference-only change; graph and input hashes are checked instead.
"""
import argparse
from collections import Counter
import hashlib
import json
import os
from pathlib import Path
import sys

from identities import SourceDomain

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / 'experiments'))
from resource_monitor import run_monitored
ARTIFACT = ROOT / 'benchmarks/jarvis_comparison/artifact'
ADJUDICATION = ROOT / 'benchmarks/jarvis_comparison/reference_adjudication'
OUTPUT = ROOT / 'benchmarks/jarvis_comparison/corrected_reference'
CP = ROOT / 'builds/jarvis-diagnosis/local-field-overwrite/integrated'
JARVIS = ROOT / 'experiments/results/jarvis-runtime-model-32'


def read(path):
    return json.loads(path.read_text())


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def save(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, indent=2, sort_keys=True) + '\n')


def adjacency(raw):
    return {(caller, target) for caller, targets in raw.items() for target in targets}


def score(predictions, reference):
    tp, fp, fn = predictions & reference, predictions - reference, reference - predictions
    return {'tp': sorted(tp), 'fp': sorted(fp), 'fn': sorted(fn)}


def counts(edges):
    result = {k: len(v) for k, v in edges.items()}
    tp, fp, fn = (result[k] for k in ['tp', 'fp', 'fn'])
    result['precision'] = tp / (tp + fp) if tp + fp else None
    result['recall'] = tp / (tp + fn) if tp + fn else None
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--rerun', action='store_true', help='Also confirm all twelve raw analyzer runs.')
    args = parser.parse_args()
    for file, expected in read(ADJUDICATION / 'manifest.json')['files'].items():
        assert sha(ADJUDICATION / file) == expected
    changes = read(ADJUDICATION / 'corrections.json')
    identity_corrections = read(Path(__file__).with_name('identity_corrections.json'))
    report = {'reference': 'Upstream JARVIS EA with adjudicated additions and removals',
              'status': 'Supplemental rescore; inherited labels not all independently certified',
              'remaining_unverified_upstream_positive_labels': read(ADJUDICATION / 'report.json')['unresolved_upstream_positives'],
              'configuration': 'Both tools Flow enabled; CPython 3.10; CPyGraph Context/Path off, bound 32, '
                               'dependency loading disabled; existing common named roots and identity projection.',
              'execution': 'Reference-only change: reproject and rescore archived raw graphs; no fresh analyzer '
                           'execution or runtime measurement. Apply exactly the same corrected relation to both tools.',
              'projects': {}}
    hashes = {}
    fresh_runs = []
    totals = {mode: {tool: Counter() for tool in ['cpygraph', 'jarvis']} for mode in ['original', 'corrected']}
    for project in ['sqlparse', 'bpytop', 'sshtunnel', 'furl', 'rich-cli', 'TextRank4ZH']:
        source = ARTIFACT / 'inputs' / project
        for file in sorted(source.rglob('*.py')):
            rel = file.relative_to(source)
            for other in [ROOT / 'experiments/results/jarvis-attribute-receiver-isolation/inputs' / project / rel,
                          JARVIS / 'inputs' / project / rel]:
                assert sha(file) == sha(other), other
            hashes[str(file.relative_to(ROOT))] = sha(file)
        root_file = source / 'analysis-roots.txt'
        for other in [ROOT / 'experiments/results/jarvis-attribute-receiver-isolation/inputs' / project / 'analysis-roots.txt',
                      JARVIS / 'inputs' / project / 'analysis-roots.txt']:
            assert root_file.read_bytes() == other.read_bytes()
        hashes[str(root_file.relative_to(ROOT))] = sha(root_file)
        domain = SourceDomain(source, identity_corrections.get(project, {}))
        raw_reference = ARTIFACT / 'references' / (project + '.json')
        original, _ = domain.project(adjacency(read(raw_reference)))
        hashes[str(raw_reference.relative_to(ROOT))] = sha(raw_reference)
        corrected = set(original)
        selected = [c for c in changes if c['project'] == project]
        for change in selected:
            edge = (change['caller'], change['target'])
            canonical, _ = domain.project([edge])
            assert canonical == {edge}
            if change['label'] == 'present':
                assert edge not in corrected
                corrected.add(edge)
            else:
                assert change['label'] == 'absent' and edge in corrected
                corrected.remove(edge)
        save(OUTPUT / 'references' / (project + '.json'), {
            'edges': sorted(corrected), 'base_reference_sha256': sha(raw_reference),
            'added': sorted(corrected - original), 'removed': sorted(original - corrected),
            'inherited_labels_are_not_independent_revalidation': True})
        cp_graph = CP / (project + '.json')
        j_graph = JARVIS / 'runs' / project / 'jarvis/1/graph.json'
        assert read(CP / (project + '-run.json'))['exit_code'] == 0
        j_run = read(j_graph.with_name('run.json'))
        assert j_run['exit_code'] == 0 and '--precision' in j_run['command']
        hashes[str(cp_graph.relative_to(ROOT))] = sha(cp_graph)
        hashes[str(j_graph.relative_to(ROOT))] = sha(j_graph)
        pred_c, _ = domain.project(set(map(tuple, read(cp_graph)['edges'])))
        pred_j, _ = domain.project(adjacency(read(j_graph)))
        if args.rerun:
            for tool, expected in [('cpygraph', pred_c), ('jarvis', pred_j)]:
                folder = OUTPUT / 'runs' / project / tool
                folder.mkdir(parents=True, exist_ok=True)
                graph = folder / 'graph.json'
                if tool == 'cpygraph':
                    command = [str(CP / 'all_named_roots'), str(ROOT / 'experiments/results/jarvis-attribute-receiver-isolation/inputs' / project),
                               str(ROOT / 'experiments/results/jarvis-attribute-receiver-isolation/inputs' / project / 'analysis-roots.txt'), '--flow']
                else:
                    command = list(j_run['command'])
                    command[command.index('-o') + 1] = str(graph)
                hashes[command[0]] = sha(Path(command[0]))
                with (graph if tool == 'cpygraph' else folder / 'stdout.log').open('wb') as out, (folder / 'stderr.log').open('wb') as err:
                    result = run_monitored(command, cwd=ROOT, stdout=out, stderr=err,
                        environment={**os.environ, 'PYTHONHASHSEED': '0', 'PYTHONDONTWRITEBYTECODE': '1'},
                        timeout_seconds=1800, memory_limit_bytes=32 * 1024**3)
                status = {'command': command, 'exit_code': result.exit_code, 'resources': result.resources.to_json()}
                save(folder / 'run.json', status)
                assert result.exit_code == 0 and not status['resources']['timed_out'], (project, tool, status)
                generated = set(map(tuple, read(graph)['edges'])) if tool == 'cpygraph' else adjacency(read(graph))
                observed, _ = domain.project(generated)
                assert observed == expected, (project, tool, 'fresh predictions changed')
                status['project'] = project
                status['tool'] = tool
                status['normalized_predictions_match_archived_run'] = True
                status['graph_sha256'] = sha(graph)
                save(folder / 'run.json', status)
                fresh_runs.append(status)
        row = {'original_expected': len(original), 'corrected_expected': len(corrected),
               'additions': len(corrected - original), 'removals': len(original - corrected), 'tools': {}}
        for tool, prediction in [('cpygraph', pred_c), ('jarvis', pred_j)]:
            before, after = score(prediction, original), score(prediction, corrected)
            old = read(CP / (project + '-score.json')) if tool == 'cpygraph' else read(JARVIS / 'normalized' / project / 'jarvis.json')
            assert all(set(before[k]) == set(map(tuple, old[k])) for k in ['tp', 'fp', 'fn']), (project, tool)
            row['tools'][tool] = {'original': counts(before), 'corrected': counts(after)}
            for mode, values in [('original', before), ('corrected', after)]:
                totals[mode][tool].update({k: len(v) for k, v in values.items()})
            save(OUTPUT / 'scores' / project / (tool + '.json'), {
                'predictions': sorted(prediction), 'original': before, 'corrected': after,
                'prediction_changed': False})
        report['projects'][project] = row
    report['totals'] = {}
    if args.rerun:
        report['execution'] = ('Twelve fresh confirmation runs, one per tool/project, followed by scoring against '
                              'the same corrected reference. Every normalized graph matches its archived prediction. '
                              'Confirmation timings are not a replacement for repeated performance measurements.')
        report['fresh_runs'] = fresh_runs
    for mode, tools in totals.items():
        report['totals'][mode] = {}
        for tool, values in tools.items():
            tp, fp, fn = (values[k] for k in ['tp', 'fp', 'fn'])
            report['totals'][mode][tool] = dict(values, precision=tp/(tp+fp), recall=tp/(tp+fn))
    save(OUTPUT / 'summary.json', report)
    save(OUTPUT / 'manifest.json', {'script_sha256': sha(Path(__file__)), 'adjudication_manifest_sha256': sha(ADJUDICATION / 'manifest.json'),
         'inputs_sha256': hashes, 'outputs_sha256': {str(p.relative_to(OUTPUT)): sha(p) for p in OUTPUT.rglob('*.json') if p.name != 'manifest.json'}})
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
