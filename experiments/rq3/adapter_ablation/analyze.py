#!/usr/bin/env python3
"""Verify isolated record changes and aggregate paired adapter experiments."""
import argparse
import copy
import hashlib
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
PRODUCTS = ['pta','cg','cfg','cdg','ddg','all']
COUNTS = ['true_positives','false_positives','false_negatives','true_negatives']

def read(path): return json.loads(path.read_text())

def metrics(report, product):
    m = report['overall'] if product == 'all' else report['groups']['component/'+product]
    qs = [q for q in report['queries'] if product == 'all' or q['component'] == product]
    assert all(q['status'] == 'measured' for q in qs)
    tp = sum(len(set(q['expected_objects']) & set(q['predicted_objects'])) for q in qs)
    fp = sum(len(q['negative_hits']) for q in qs)
    fn = sum(len(q['missing_objects']) for q in qs)
    assert (tp,fp,fn) == tuple(m[k] for k in COUNTS[:3])
    assert m['complete']
    assert abs(m['precision']-tp/(tp+fp)) < 1e-12
    assert abs(m['recall']-tp/(tp+fn)) < 1e-12
    return {k:m[k] for k in COUNTS+['precision','recall']}

def audit(root, version, mode):
    directory = root/version
    full = read(directory/'none/insensitive-report.json')
    ablated = read(directory/mode/'insensitive-report.json')
    assert full['evaluation_universe'] == ablated['evaluation_universe']
    assert full['python_version'] == ablated['python_version'] == version
    assert full['complete'] and ablated['complete']
    assert full['overall']['false_negatives'] == 0, 'full analyzer recall regressed'
    paths = sorted((directory/'none/artifacts/insensitive').glob('*/analysis.json'))
    others = sorted((directory/mode/'artifacts/insensitive').glob('*/analysis.json'))
    assert [p.parent.name for p in paths] == [p.parent.name for p in others]
    changes = []
    code_count = 0
    for left, right in zip(paths,others):
        a,b = read(left),read(right)
        assert a['cfg'] == b['cfg'], (version, mode, left.parent.name, 'CFG differs')
        fa,ab = copy.deepcopy(a['code_objects']),copy.deepcopy(b['code_objects'])
        assert len(fa) == len(ab)
        code_count += len(fa)
        for fc,ac in zip(fa,ab):
            assert len(fc['instructions']) == len(ac['instructions'])
            for fi,ai in zip(fc['instructions'],ac['instructions']):
                differing = {k for k in fi if fi[k] != ai[k]}
                if not differing: continue
                if mode == 'call-layout':
                    assert differing == {'call_protocol_roles'}
                    assert fi['call_protocol_inputs'] == 2
                    assert fi['call_protocol_roles'] == 1 and ai['call_protocol_roles'] == 0
                else:
                    assert differing == {'operand','function_attribute_flags'}
                    assert fi['function_attribute_flags'] & 8
                    assert ai['function_attribute_flags'] == (fi['function_attribute_flags'] & ~8)
                    assert ai['operand'] == (fi['operand'] & ~8)
                changes.append({'case':left.parent.name,'code':fc.get('id'),
                                'offset':fi['offset'],'before':fi,'after':dict(ai)})
                for key in differing: ai[key] = fi[key]
        assert fa == ab, (version,mode,left.parent.name,'other semantic records differ')
    assert changes, 'control must alter records in the evaluated corpus'
    fq,aq = ({q['id']:q for q in r['queries']} for r in (full,ablated))
    assert fq.keys() == aq.keys()
    transitions = []
    for key,f in fq.items():
        a = aq[key]
        assert f['expected_objects'] == a['expected_objects']
        p0,p1 = set(f['predicted_objects']),set(a['predicted_objects'])
        if p0 != p1:
            transitions.append({'query':key,'case':f['case'],'component':f['component'],
                                'lost_predictions':sorted(p0-p1),'added_predictions':sorted(p1-p0),
                                'new_fp':sorted(set(a['negative_hits'])-set(f['negative_hits'])),
                                'removed_fp':sorted(set(f['negative_hits'])-set(a['negative_hits'])),
                                'new_fn':sorted(set(a['missing_objects'])-set(f['missing_objects']))})
    result = {'version':version,'control':mode,'cases':len(paths),'code_objects':code_count,
              'changed_records':len(changes),'identical_cfg':True,'identical_stack_effects':True,
              'evaluation_universe':full['evaluation_universe'],'metrics':{}}
    for product in PRODUCTS:
        f,a = metrics(full,product),metrics(ablated,product)
        result['metrics'][product] = {'full':f,'ablated':a,'delta':{k:a[k]-f[k] for k in COUNTS}}
    (directory/mode/'record-changes.json').write_text(json.dumps(changes,indent=2,sort_keys=True)+'\n')
    (directory/mode/'candidate-transitions.json').write_text(json.dumps(transitions,indent=2,sort_keys=True)+'\n')
    return result

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--results',type=Path,required=True)
    args = p.parse_args()
    root = args.results.resolve()
    results = []
    for version in ['3.11','3.12','3.13','3.14']:
        manifest = read(root/version/'source-manifest.json')
        for path,expected in manifest['sha256'].items():
            assert hashlib.sha256((ROOT/path).read_bytes()).hexdigest() == expected, path
        for mode in ['call-layout'] + (['closure-attachment'] if version in ['3.13','3.14'] else []):
            results.append(audit(root,version,mode))
    (root/'summary.json').write_text(json.dumps(results,indent=2,sort_keys=True)+'\n')
    rows=[]
    for r in results:
        for product in ['pta','cg']:
            for mode in ['full','ablated']:
                m = r['metrics'][product][mode]
                rows.append(' & '.join([r['version'], 'Call roles' if r['control']=='call-layout' else 'Closure attribute',product.upper(),mode.capitalize(),str(m['true_positives']),str(m['false_positives']),str(m['false_negatives']),f"{100*m['precision']:.2f}\\%",f"{100*m['recall']:.2f}\\%"])+r' \\')
    (root/'table-rows.tex').write_text('\n'.join(rows)+'\n')
    compact = []
    def row(control, versions, product, source):
        m = source['metrics'][product]
        f,a = m['full'],m['ablated']
        triple = lambda x: '/'.join(str(x[k]) for k in COUNTS[:3])
        compact.append(' & '.join([control,versions,product.upper(),triple(f),triple(a),
            f"{f['precision']*100:.2f} $\\to$ {a['precision']*100:.2f}",
            f"{f['recall']*100:.2f} $\\to$ {a['recall']*100:.2f}"])+r' \\')
    call = [r for r in results if r['control']=='call-layout']
    closure = [r for r in results if r['control']=='closure-attachment']
    assert all(r['metrics']['pta']==call[0]['metrics']['pta'] for r in call)
    assert all(r['metrics']['cg']==call[1]['metrics']['cg'] for r in call[1:])
    assert closure[0]['metrics'] == closure[1]['metrics']
    row('Call roles','3.11--3.14','pta',call[0])
    row('Call roles','3.11','cg',call[0])
    row('Call roles','3.12--3.14','cg',call[1])
    row('Call roles','3.11','ddg',call[0])
    row('Closure attribute','3.13--3.14','pta',closure[0])
    row('Closure attribute','3.13--3.14','cg',closure[0])
    table = (r"\begin{tabular}{lllrrrr}"+'\n'+r"\toprule"+'\n'+
        r"Removed information & CPython & Product & Full TP/FP/FN & Ablated TP/FP/FN & Prec. (\%) & Recall (\%) \\"+'\n'+r"\midrule"+'\n'+
        '\n'.join(compact)+'\n'+r"\bottomrule"+'\n'+r"\end{tabular}"+'\n')
    (root/'table.tex').write_text(table)
    provenance = {'aggregator_sha256':hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
                  'input_sha256':{}}
    for version in ['3.11','3.12','3.13','3.14']:
        paths = [root/version/'source-manifest.json']
        paths += sorted((root/version).glob('*/insensitive-report.json'))
        paths += sorted((root/version).glob('*/artifacts/insensitive/*/analysis.json'))
        for path in paths:
            provenance['input_sha256'][str(path.relative_to(root))] = hashlib.sha256(path.read_bytes()).hexdigest()
    (root/'aggregation-manifest.json').write_text(json.dumps(provenance,indent=2,sort_keys=True)+'\n')
    for r in results:
        print(r['version'], r['control'], r['changed_records'], {p:r['metrics'][p] for p in ['pta','cg','all']})

if __name__ == '__main__': main()
