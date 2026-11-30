#!/usr/bin/env python3
"""Verify the paper's running example using matching interpreters and CPyGraph."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
HARNESS = '''
def left_callback(value):
    return value

def right_callback(value):
    return value

def entry(flag):
    return run(flag, left_callback, right_callback)
'''
WORKER = r'''
import dis,json,types,sys
source=json.load(sys.stdin)
def codes(text):
    result={}
    def visit(code,path):
        for child in code.co_consts:
            if isinstance(child,types.CodeType):
                key=path+child.co_name
                result[key]=child
                visit(child,key+'.')
    visit(compile(text,'figure.py','exec'),'')
    return result
original=codes(source['figure']);traced=codes(source['figure']+source['harness'])
for name,code in original.items():
    other=traced[name]
    for attr in ('co_code','co_names','co_varnames','co_cellvars','co_freevars'):
        assert getattr(code,attr)==getattr(other,attr),(name,attr)
print(json.dumps({name:{'instructions':[{'offset':i.offset,'opname':i.opname,'arg':i.arg,'argrepr':i.argrepr} for i in dis.get_instructions(code)],'exceptions':[list(e) for e in getattr(dis.Bytecode(code),'exception_entries',[])]} for name,code in original.items()}))
'''

def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cpython-root',required=True,type=Path)
    parser.add_argument('--output',type=Path,default=ROOT/'experiments/audits/r2-running-example-audit.json')
    args=parser.parse_args()
    paper=ROOT/'CPyGraph-paper/sections/2-motivation/motivation.tex'
    source=re.search(r'\\begin\{lstlisting\}\[language=Python.*?\]\n(.*?)\\end\{lstlisting\}',paper.read_text(),re.S).group(1)
    evidence={'figure_source':source,'figure_sha256':hashlib.sha256(source.encode()).hexdigest(),
        'harness':HARNESS,'entry':'entry','entry_arguments':'unknown flag; known package-defined left_callback and right_callback passed to run',
        'scope':'Verification of the running example; no benchmark result or analyzer implementation change.',
        'native':{},'analysis':{}}
    for version in ('3.10','3.11','3.12','3.13','3.14'):
        interpreter=args.cpython_root/f'cpython-{version}/bin/python'
        run=subprocess.run([str(interpreter),'-c',WORKER],input=json.dumps({'figure':source,'harness':HARNESS}),text=True,capture_output=True,check=True,timeout=30)
        evidence['native'][version]={'interpreter_sha256':sha(interpreter),'code':json.loads(run.stdout),'harness_preserves_existing_instructions':True}
    native=evidence['native']
    assert any(i['opname']=='SETUP_WITH' for i in native['3.10']['code']['run']['instructions'])
    assert any(i['offset']==64 and i['opname']=='BEFORE_WITH' for i in native['3.12']['code']['run']['instructions'])
    assert [66,86,140,1,True] in native['3.12']['code']['run']['exceptions']
    assert {i['argrepr'] for i in native['3.14']['code']['run']['instructions'] if i['opname']=='LOAD_SPECIAL'}=={'__enter__','__exit__'}
    for version in ('3.10','3.11','3.12'):
        assert any(i['opname']=='MAKE_FUNCTION' and i['arg']==8 for i in native[version]['code']['bind']['instructions'])
    for version in ('3.13','3.14'):
        assert any(i['opname']=='SET_FUNCTION_ATTRIBUTE' and i['arg']==8 for i in native[version]['code']['bind']['instructions'])
    with tempfile.TemporaryDirectory(prefix='cpygraph-running-example-') as temporary:
        path=Path(temporary)/'trace.py';path.write_text(source+HARNESS)
        binary=ROOT/'builds/cpython-3.12/pygbench_case_analysis'
        command=[str(binary),'--dump-observations','--sensitivity','selective-context',str(path),'entry']
        run=subprocess.run(command,text=True,capture_output=True,check=True,timeout=60)
        data=json.loads(run.stdout)
        codes={c['id']:c for c in data['code_objects']};sites={s['site']:s for s in data['cg']['sites']}
        invoke=next(c['id'] for c in codes.values() if c['name']=='invoke')
        calls=[]
        for edge in data['cg']['edges']:
            if edge['caller']!=invoke:continue
            site=sites[edge['site']]
            assert edge['target'] is not None
            calls.append({'offset':codes[invoke]['instructions'][site['instruction']]['offset'],'context':site['context'],'target':codes[edge['target']]['name']})
        assert len(calls)==2 and len({c['context'] for c in calls})==2
        assert {c['target'] for c in calls}=={'left_callback','right_callback'}
        assert all(c['offset']==10 for c in calls)
        values=[v for v in data['pta']['values'] if v['code']==invoke and codes[invoke]['instructions'][v['instruction']]['offset']==6]
        assert len(values)==2 and all(len(v['objects'])==1 for v in values)
        assert len({v['objects'][0] for v in values})==2
        contents_field=next(f['field'] for f in data['pta']['field_names'] if f['name']=='$cpygraph.cell.contents')
        cells=[f for f in data['pta']['fields'] if f['field']==contents_field]
        assert len(cells)==2 and len({f['base'] for f in cells})==2
        assert {f['object'] for f in cells}=={v['objects'][0] for v in values}
        concrete={(codes[e['caller']]['qualname'],codes[e['target']]['qualname']) for e in data['cg']['edges'] if e['target']}
        for pair in [('run','Guard.__enter__'),('run','Guard.__exit__'),('Guard.__enter__','source'),('Guard.__exit__','audit')]:assert pair in concrete,pair
        evidence['analysis']={'python_version':'3.12','policy':'selective-context (Context enabled for all functions)',
            'binary_sha256':sha(binary),'raw_output_sha256':hashlib.sha256(run.stdout.encode()).hexdigest(),
            'command':['builds/cpython-3.12/pygbench_case_analysis','--dump-observations','--sensitivity','selective-context','<figure-plus-harness.py>','entry'],
            'callback_calls':calls,'callback_load_points_to':values,'callback_cells':cells,
            'concrete_edges':sorted(concrete),'unresolved_edges':sum(e['target'] is None for e in data['cg']['edges']),
            'note':'Assertions cover concrete callbacks and normal context calls; unresolved alternatives are retained.'}
    evidence['sources']={p:sha(ROOT/p) for p in ('cpygraph/bytecode/semantic_ir.h','cpygraph/bytecode/adapters/python310/adapter.cpp','cpygraph/bytecode/adapters/python312/adapter.cpp','cpygraph/bytecode/adapters/python314/adapter.cpp','cpygraph/package/call_graph.cpp','tests/pygbench/case_analysis.cpp')}
    args.output.write_text(json.dumps(evidence,indent=2,sort_keys=True)+'\n')
    print('PASS: native lowering on five versions; unchanged figure instructions; separate 3.12 callback targets and points-to objects.')

if __name__=='__main__':main()
