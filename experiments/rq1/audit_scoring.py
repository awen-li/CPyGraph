#!/usr/bin/env python3
"""Recompute R1.C1 evidence from archived observations, without running CPyGraph.

Run from the project root: python3 experiments/rq1/audit_scoring.py
The implementation repository must contain the archived RQ3 artifacts
and Git revision cc8e9c0. Original artifacts are never modified.
"""
from __future__ import annotations
import copy
import hashlib
import importlib.util
import json
from pathlib import Path
import subprocess
import types

REPO = Path(__file__).resolve().parents[2]
PAPER = REPO / "CPyGraph-paper"
AUDIT = REPO / "experiments/audits"
ARCHIVE_REVISION = 'cc8e9c074892324db4e65a6a54217dfc88045dc8'
ARCHIVE = REPO / 'experiments/results/rq3-cc8e9c0/none'
CATALOG = REPO / 'PYGBench/groundtruths/oracle.json'
SCORER = REPO / 'PYGBench/groundtruths/score.py'
COMPONENTS = ('pta', 'cg', 'cfg', 'cdg', 'ddg')
COUNTS = ('true_positives', 'true_negatives', 'false_positives', 'false_negatives',
          'concrete_true_positives', 'concrete_false_positives',
          'abstract_true_positives', 'abstract_false_positives')
EXAMPLE_CASES = ('negative.unused_protocol', 'pta.class_instance_fields',
                 'pta.context_receiver_value')


def digest(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main() -> None:
    catalog = json.loads(CATALOG.read_text())
    spec = importlib.util.spec_from_file_location('pygbench_score', SCORER)
    scorer = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(scorer)
    adapter_source = subprocess.check_output(
        ['git', 'show', f'{ARCHIVE_REVISION}:PYGBench/adapters/cpygraph.py'], cwd=REPO)
    adapter = types.ModuleType('archived_cpygraph_adapter')
    adapter.__file__ = str(REPO / 'PYGBench/adapters/cpygraph.py')
    exec(compile(adapter_source, adapter.__file__, 'exec'), adapter.__dict__)
    cases = [case for case in catalog['cases'] if scorer.supported_case(case)]
    output = {
        'review_comment': 'R1.C1',
        'checklist_items': [f'R1-{i:02d}' for i in range(1, 7)],
        'method': 'Archived-observation rescoring and archived-adapter replay; no analyzer rerun.',
        'analyzer_revision_recorded_by_archive': ARCHIVE_REVISION,
        'adapter_revision_used_for_replay': ARCHIVE_REVISION,
        'adapter_sha256': hashlib.sha256(adapter_source).hexdigest(),
        'catalog': {'path': str(CATALOG.relative_to(REPO)), 'sha256': digest(CATALOG)},
        'scorer': {'path': str(SCORER.relative_to(REPO)), 'sha256': digest(SCORER)},
        'scoring_revision': subprocess.check_output(
            ['git', 'rev-parse', 'HEAD'], cwd=REPO, text=True).strip(),
        'policies': {},
    }
    for policy in ('insensitive', 'complete'):
        observation_path = ARCHIVE / f'{policy}-observations.json'
        observations, metadata = scorer.load_observations(observation_path)
        report = scorer.score(catalog, observations, metadata)
        replay_count = swap_count = 0
        raw_digest = hashlib.sha256()
        examples = {}
        for case in cases:
            raw_path = ARCHIVE / 'artifacts' / policy / case['id'] / 'analysis.json'
            raw_digest.update((str(raw_path.relative_to(REPO)) + '\0' + digest(raw_path) + '\n').encode())
            raw = json.loads(raw_path.read_text())
            replay = list(adapter.query_observations(case, raw))
            for query in replay:
                assert query == observations[query['id']], query['id']
                replay_count += 1
            # Labels may be swapped without changing the candidate domain.
            # This tests label-partition independence, not oracle independence.
            swapped = copy.deepcopy(case)
            for component in swapped['components'].values():
                for query in component['queries']:
                    domains = [query, *query.get('objects_by_python_version', {}).values()]
                    for domain in domains:
                        domain['expected_objects'], domain['forbidden_objects'] = (
                            domain['forbidden_objects'], domain['expected_objects'])
            swapped_replay = list(adapter.query_observations(swapped, raw))
            assert replay == swapped_replay, case['id']
            swap_count += len(replay)
            if case['id'] in EXAMPLE_CASES:
                examples[case['id']] = {
                    'source': case['source'], 'product_coverage': raw['soundness'],
                    'queries': [q for q in report['queries'] if q['case'] == case['id']
                                and q['component'] in ('pta', 'cg')],
                }
        by_component = {}
        for component in (*COMPONENTS, 'all'):
            group = report['groups']['overall' if component == 'all' else 'component/' + component]
            assert group['true_positives'] == group['concrete_true_positives'] + group['abstract_true_positives']
            assert group['false_positives'] == group['concrete_false_positives'] + group['abstract_false_positives']
            by_component[component] = {key: group[key] for key in COUNTS}
        if policy == 'complete':
            assert [(by_component[c]['true_positives'], by_component[c]['false_positives'])
                    for c in COMPONENTS] == [(131,29),(177,2),(277,16),(153,0),(260,6)]
        output['policies'][policy] = {
            'observations': str(observation_path.relative_to(REPO)),
            'observations_sha256': digest(observation_path),
            'scope': report['scope'], 'python_version': metadata['python_version'],
            'candidate_universe': report['evaluation_universe'],
            'replayed_queries': replay_count, 'label_swap_checks': swap_count,
            'raw_artifact_manifest_sha256': raw_digest.hexdigest(),
            'counts': by_component, 'examples': examples,
        }
    (AUDIT / 'r1-scoring-audit.json').write_text(json.dumps(output, indent=2, sort_keys=True) + '\n')
    rows = []
    for component, counts in output['policies']['complete']['counts'].items():
        if component == 'all': rows.append(r'\midrule')
        values = [counts[k] for k in ('concrete_true_positives','concrete_false_positives',
                                     'abstract_true_positives','abstract_false_positives',
                                     'true_positives','false_positives')]
        rows.append(('All' if component == 'all' else component.upper()) + ' & ' + ' & '.join(map(str, values)) + r' \\')
    table = r'''% Generated by experiments/rq1/audit_scoring.py from archived observations.
\begin{table}[H]
\color{blue}
\centering
\caption{Concrete and summary-admitted contributions to the complete-sensitivity
scores in \cref{tab:correctness}. The two contributions are disjoint.}
\label{tab:scoring-contributions}
\small
\begin{tabular}{lrrrrrr}
\toprule
& \multicolumn{2}{c}{Concrete} & \multicolumn{2}{c}{Summary} & \multicolumn{2}{c}{Combined} \\
Component & TP & FP & TP & FP & TP & FP \\
\midrule
''' + '\n'.join(rows) + r'''
\bottomrule
\end{tabular}
\end{table}
'''
    (PAPER / 'sections/5-evaluation/rq1_scoring_breakdown.tex').write_text(table)
    print('Replayed and label-swapped', sum(p['replayed_queries'] for p in output['policies'].values()), 'queries.')
    print('Complete counts:', output['policies']['complete']['counts']['all'])


if __name__ == '__main__':
    main()
