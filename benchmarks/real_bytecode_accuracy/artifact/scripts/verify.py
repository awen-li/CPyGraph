#!/usr/bin/env python3
"""Verify the packaged inputs, reference provenance, candidate scores and statistics."""
import collections
import csv
import gzip
import hashlib
import json
import math
from pathlib import Path
import statistics

BASE = Path(__file__).resolve().parents[1]
PRODUCTS = ('pta','cg','cfg','cdg','ddg')

def read(path):
    path = Path(path)
    return json.loads(gzip.decompress(path.read_bytes()) if path.suffix == '.gz' else path.read_text())

def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()

def recompute(base):
    counts = collections.defaultdict(collections.Counter)
    oracle = read(BASE/'reference/oracle.json.gz')
    for case in oracle['cases']:
        observations = {q['id']:q for q in read(base/'cases'/case['id']/'observations.json.gz')['queries']}
        for component, data in case['components'].items():
            for query in data['queries']:
                observed = observations[query['id']]
                assert observed['status'] == 'measured'
                positive, negative = set(query['expected_objects']), set(query['forbidden_objects'])
                concrete, unknown = set(observed['actual_objects']), set(observed['abstract_objects'])
                assert not positive & negative and not concrete & unknown
                predicted = concrete | unknown
                assert predicted <= positive | negative
                row = dict(tp=len(positive & predicted), fp=len(negative & predicted), fn=len(positive-predicted), tn=len(negative-predicted),
                           concrete_tp=len(positive & concrete), concrete_fp=len(negative & concrete),
                           unresolved_tp=len(positive & unknown), unresolved_fp=len(negative & unknown), queries=1, candidates=len(positive|negative))
                for sample in (case['sample'],'all'):counts[sample+'/'+component].update(row)
    return dict(counts)

def main():
    for name, expected in read(BASE/'checksums.json').items():
        assert digest(BASE/name)==expected,name
    cases=read(BASE/'samples/manifest.json')['cases']
    assert len(cases)==30 and len({c['sha256'] for c in cases})==30
    assert sum(len(c['entry_points']) for c in cases)==594
    for c in cases:
        assert digest(BASE/c['input'])==c['sha256'],c['id']
    for sample in ('sample-01','sample-02','sample-03'):
        selected=[c for c in cases if c['sample']==sample]
        assert len(selected)==10 and len({c['package'] for c in selected})==5
    review=read(BASE/'reference/review.json')
    assert review['status']=='complete' and review['authors']==2 and review['agreement']=='reached'
    methods=collections.Counter(); facts=collections.Counter()
    for p in (BASE/'reference/annotations').glob('*.json.gz'):
        for f in read(p)['facts']:
            assert f['review_status']=='two_author_agreement'
            methods[f['provenance']['generation']]+=1
            facts['positive' if f['expected'] else 'negative']+=1
    assert facts=={'positive':25472,'negative':69324}
    assert methods['llm_assisted']==31
    counts=recompute(BASE/'results')
    for row in csv.DictReader((BASE/'results/per-sample.csv').open()):
        got=counts[row['sample']+'/'+row['product']]
        for name in ('tp','fp','fn','tn','queries','candidates'):assert got[name]==int(row[name]),(row,name)
    statistics_rows=read(BASE/'results/statistics.json')
    for product in PRODUCTS:
        for metric in ('precision','recall'):
            values=[]
            for i in (1,2,3):
                c=counts[f'sample-{i:02}/{product}'];den=c['tp']+c['fp' if metric=='precision' else 'fn']
                values.append(100*c['tp']/den)
            assert abs(statistics.mean(values)-statistics_rows[product][metric]['mean_percent'])<1e-10
            assert abs(statistics.stdev(values)-statistics_rows[product][metric]['sample_sd_percentage_points'])<1e-10
    assert sum(c['queries'] for k,c in counts.items() if k.startswith('all/'))==21682
    assert sum(c['tp']+c['fn'] for k,c in counts.items() if k.startswith('all/'))==27824
    assert sum(c['candidates'] for k,c in counts.items() if k.startswith('all/'))==99747
    audit = BASE/'reference/random_audit'
    plan = read(audit/'plan.json')
    approval = read(audit/'author_review.json')
    assert approval['status']=='complete' and approval['authors']==2 and approval['agreement']=='reached'
    assert approval['random_candidates']==150 and approval['total_review_items']==181
    assert approval['corrections_reported']==0
    assert len(read(audit/'targeted.json'))==31
    n=plan['population_size'];z=plan['z'];p=plan['planning_proportion'];e=plan['nominal_margin']
    assert n==99747 and math.ceil(n*z*z*p*(1-p)/(e*e*(n-1)+z*z*p*(1-p)))==150
    strata=collections.defaultdict(list)
    for case in read(BASE/'reference/oracle.json.gz')['cases']:
        for product,component in case['components'].items():
            for query in component['queries']:
                for field,label in [('expected_objects','positive'),('forbidden_objects','negative')]:
                    for candidate in query[field]:
                        key=json.dumps([case['id'],product,query['id'],candidate],separators=(',',':'))
                        identity=hashlib.sha256(key.encode()).hexdigest()[:24]
                        strata[product,label].append(identity)
    selected=read(audit/'candidates.json')
    assert len(selected)==len({r['id'] for r in selected})==150
    assert len(strata)==len(plan['allocation'])==10
    for group in plan['allocation']:
        population=strata[group['product'],group['label']]
        assert len(population)==group['population'] and group['sample']>=1
        ranked=sorted(population,key=lambda x:hashlib.sha256((plan['seed']+':'+x).encode()).hexdigest())
        observed={r['id'] for r in selected if (r['product'],r['reference_label'])==(group['product'],group['label'])}
        assert observed==set(ranked[:group['sample']])
    for r in selected:
        assert r['review']['status']=='two_author_agreement'
        assert all(r['review'][k]==r['reference_label'] for k in ('author_1_label','author_2_label','agreed_label'))
    adjudication=read(audit/'independent/adjudication.json')
    assert adjudication['agreed']==150 and adjudication['unresolved']==0 and not adjudication['reference_discrepancies']
    for name,h in adjudication['inputs_sha256'].items():assert digest(audit/name)==h,name
    print('PASS: 30 native inputs; two-author review provenance; 94,796 reference facts; 21,682 queries; all per-sample counts and mean/SD.')
    print('PASS: 150 stratified random candidates reproduced; two-author agreement; 31 separate targeted facts; 181 reviewed items.')

if __name__=='__main__':main()
