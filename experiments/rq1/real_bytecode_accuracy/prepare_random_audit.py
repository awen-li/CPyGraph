#!/usr/bin/env python3
"""Prepare a label-stratified reference audit without reading analyzer predictions."""
from __future__ import annotations

import argparse
import collections
import csv
import gzip
import hashlib
import html
import json
import math
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
ARTIFACT = ROOT / 'benchmarks/real_bytecode_accuracy/artifact'
DEFAULT_OUTPUT = ROOT / 'benchmarks/real_bytecode_accuracy/random_audit'


def read(path):
    return json.loads(gzip.decompress(path.read_bytes()) if path.suffix == '.gz' else path.read_text())


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def write_json(path, value):
    path.write_text(json.dumps(value, indent=2, sort_keys=True) + '\n')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, default=DEFAULT_OUTPUT)
    parser.add_argument('--seed', default='cpygraph-reference-audit-20261129')
    args = parser.parse_args()
    if args.output.exists():
        raise SystemExit('Output already exists; choose a fresh directory to preserve review entries.')
    oracle_path = ARTIFACT / 'reference/oracle.json.gz'
    cases = {c['id']: c for c in read(oracle_path)['cases']}
    groups = collections.defaultdict(list)
    for case in cases.values():
        for product, component in sorted(case['components'].items()):
            for query in component['queries']:
                for field, label in [('expected_objects', 'positive'), ('forbidden_objects', 'negative')]:
                    assert len(query[field]) == len(set(query[field]))
                    for candidate in query[field]:
                        identity = [case['id'], product, query['id'], candidate]
                        key = json.dumps(identity, separators=(',', ':'))
                        groups[product, label].append({
                            'id': hashlib.sha256(key.encode()).hexdigest()[:24],
                            'case': case['id'], 'sample': case['sample'],
                            'product': product, 'reference_label': label,
                            'query_id': query['id'], 'relation': query['relation'],
                            'domain': query['domain'], 'subject': query['subject'],
                            'candidate': candidate,
                        })
    population = sum(map(len, groups.values()))
    assert population == 99747
    assert sum(len(v) for k, v in groups.items() if k[1] == 'positive') == 27824
    z, proportion, margin = 1.96, 0.5, 0.08
    raw_n = population * z*z * proportion*(1-proportion) / (
        margin*margin*(population-1) + z*z*proportion*(1-proportion))
    size = math.ceil(raw_n)
    assert size == 150
    quotas = {k: size*len(v)/population for k, v in groups.items()}
    allocation = {k: max(1, math.floor(q)) for k, q in quotas.items()}
    while sum(allocation.values()) < size:
        k = max(sorted(groups), key=lambda k: quotas[k]-allocation[k])
        allocation[k] += 1
    assert sum(allocation.values()) == size
    selected = []
    for key in sorted(groups):
        ranked = sorted(groups[key], key=lambda r: hashlib.sha256(
            (args.seed + ':' + r['id']).encode()).hexdigest())
        selected.extend(ranked[:allocation[key]])
    assert len({r['id'] for r in selected}) == size
    supplemental = read(ARTIFACT / 'reference/supplemental.json')['facts']
    assert len(supplemental) == 31
    native = {}
    sources = {'reference/oracle.json.gz': digest(oracle_path),
               'reference/supplemental.json': digest(ARTIFACT / 'reference/supplemental.json')}
    for index, item in enumerate(selected, 1):
        item['audit_id'] = f'random-{index:03d}'
        case = cases[item['case']]
        path = ARTIFACT / 'samples/disassembly' / (item['case'] + '.json.gz')
        if item['case'] not in native:
            native[item['case']] = {c['id']: c for c in read(path)['codes']}
            sources[str(path.relative_to(ARTIFACT))] = digest(path)
        names = ([item['subject'], item['candidate']] if item['domain'] != 'declared-candidate-paths'
                 else json.loads(item['candidate']))
        item['bindings'] = {name: case['bindings'][name] for name in names}
        item['bytecode_sha256'] = case['source_sha256']
        item['python_version'] = case['python_version']
        item['native_context'] = [native[item['case']][code] for code in
                                  sorted({b['code'] for b in item['bindings'].values()})]
        item['review'] = {'status': 'pending', 'author_1_label': None,
                          'author_2_label': None, 'agreed_label': None, 'evidence': None}
        # Record overlap; do not exclude targeted facts from the stated population.
        item['targeted_overlaps'] = [f['id'] for f in supplemental
            if f['case'] == item['case'] and f['component'] == item['product']
            and item['domain'] != 'declared-candidate-paths'
            and f['source'] == item['bindings'][item['subject']]
            and f['target'] == item['bindings'][item['candidate']]]
    variance = sum((len(v)/population)**2 * (1-allocation[k]/len(v)) *
                   (len(v)/(len(v)-1)) * .25 / allocation[k] for k, v in groups.items())
    plan = {
        'status': 'awaiting_author_review', 'population_unit': 'candidate occurrence within a query',
        'population_size': population, 'confidence': .95, 'z': z,
        'planning_proportion': proportion, 'nominal_margin': margin,
        'sample_size_formula': 'N*z^2*p*(1-p)/(e^2*(N-1)+z^2*p*(1-p))',
        'unrounded_sample_size': raw_n, 'random_candidates': size,
        'existing_targeted_facts': len(supplemental), 'seed': args.seed,
        'allocation': [{'product': k[0], 'label': k[1], 'population': len(groups[k]),
                        'sample': allocation[k], 'population_weight': len(groups[k])/population,
                        'inclusion_probability': allocation[k]/len(groups[k])} for k in sorted(groups)],
        'selection': 'Seeded SHA-256 ranking without replacement within product-label strata.',
        'allocation_rule': 'Floor proportional quotas with minimum one, then largest deficits to total 150.',
        'stratified_worst_case_normal_margin': z*math.sqrt(variance),
        'interpretation': 'The 8-point margin is a nominal sample-size planning target for overall label agreement, '
            'not tool precision/recall, a per-product bound, or a completed validation result. '
            'Minimum-stratum allocation and integer rounding give an approximately 8.04-point worst-case '
            'normal planning margin. Aggregate audit agreement must use population weights. '
            'Targeted facts are not included in the random-audit estimate.',
        'targeted_overlap_occurrences': sum(bool(r['targeted_overlaps']) for r in selected),
        'inputs_sha256': sources,
        'methods_sources': ['https://online.stat.psu.edu/stat506/Lesson02',
            'https://www150.statcan.gc.ca/n1/en/pub/12-587-x/12-587-x2003001-eng.pdf'],
    }
    args.output.mkdir(parents=True)
    write_json(args.output / 'plan.json', plan)
    write_json(args.output / 'candidates.json', selected)
    write_json(args.output / 'targeted.json', supplemental)
    with (args.output / 'review.csv').open('w', newline='') as handle:
        writer = csv.writer(handle)
        writer.writerow(['audit_id', 'case', 'product', 'reference_label', 'query_id',
                         'candidate', 'author_1_label', 'author_2_label', 'agreed_label', 'evidence'])
        for r in selected:
            writer.writerow([r[k] for k in ['audit_id','case','product','reference_label','query_id','candidate']]
                            + ['', '', '', ''])
    esc = html.escape
    parts = ['<!doctype html><meta charset="utf-8"><title>CPyGraph reference audit</title>',
             '<style>body{font:16px system-ui;max-width:1100px;margin:32px auto;padding:0 16px}'
             'pre{white-space:pre-wrap;background:#f5f5f5;padding:12px}section{border-top:1px solid #aaa;'
             'padding:18px 0}summary{cursor:pointer}code{overflow-wrap:anywhere}</style>',
             '<h1>Reference audit: 150 candidate occurrences</h1>',
             '<p>Status: pending author review. Check each relation against native bytecode; record both '
             'authors’ labels and agreed evidence in <a href="review.csv">review.csv</a>. '
             'No analyzer predictions were used to select or display candidates. The reference label is '
             'a proposal to check, not a completed audit decision. A negative label needs semantic evidence; '
             'lack of an observed execution is insufficient.</p>',
             '<p><a href="plan.json">Sampling plan and allocation</a> · '
             '<a href="targeted.json">31 previously reviewed targeted facts</a></p>']
    for r in selected:
        parts += ['<section><h2>'+r['audit_id']+' · '+r['product'].upper()+' · '+r['reference_label']+'</h2>',
                  '<p>'+esc(r['case'])+' · CPython '+esc(r['python_version'])+'</p>',
                  '<pre>'+esc(json.dumps({k:r[k] for k in ['query_id','relation','subject','candidate','bindings']},indent=2))+'</pre>']
        for code in r['native_context']:
            meta = {k:v for k,v in code.items() if k != 'instructions'}
            lines = [f"{i['offset']:>6} {i['opname']:<30} {i.get('argrepr','')}" for i in code['instructions']]
            parts += ['<details><summary>Native code '+esc(code['id']+' '+code.get('qualified_name',code['name']))+'</summary>',
                      '<pre>'+esc(json.dumps(meta,indent=2)+'\n\n'+'\n'.join(lines))+'</pre></details>']
        parts.append('</section>')
    (args.output/'review.html').write_text('\n'.join(parts)+'\n')
    print(json.dumps({k:plan[k] for k in ['population_size','unrounded_sample_size','random_candidates',
        'existing_targeted_facts','targeted_overlap_occurrences','stratified_worst_case_normal_margin']},indent=2))


if __name__ == '__main__':
    main()
