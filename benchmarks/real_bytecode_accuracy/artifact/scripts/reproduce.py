#!/usr/bin/env python3
"""Rerun the packaged native inputs using a matching CPyGraph checkout/build."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import gzip
import importlib.util
import json
from pathlib import Path
import sys
from verify import BASE, read, digest, recompute

def save(path,data):
    path.parent.mkdir(parents=True,exist_ok=True)
    encoded=(json.dumps(data,indent=2,sort_keys=True)+'\n').encode()
    path.write_bytes(gzip.compress(encoded,mtime=0) if path.suffix=='.gz' else encoded)

def load_module(name,path):
    spec=importlib.util.spec_from_file_location(name,path)
    module=importlib.util.module_from_spec(spec);spec.loader.exec_module(module);return module

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--repo',type=Path,required=True)
    parser.add_argument('--output',type=Path,required=True)
    parser.add_argument('--workers',type=int,default=2)
    args=parser.parse_args();repo=args.repo.resolve();output=args.output.resolve()
    if output.exists():raise SystemExit('Use a fresh output directory.')
    source_hashes=read(BASE/'provenance/run-sources.json')
    for name,value in source_hashes.items():
        if name.endswith('/run.py'):continue # orchestration is supplied here
        if digest(repo/name)!=value:raise SystemExit('Source differs from recorded study: '+name)
    sys.path.insert(0,str(repo));sys.path.insert(0,str(repo/'PYGBench/groundtruths'))
    from experiments.resource_monitor import run_monitored
    import score
    project=load_module('real_bytecode_project',repo/'experiments/real_bytecode_accuracy/project.py')
    oracle=read(BASE/'reference/oracle.json.gz')
    inputs={c['id']:c for c in read(BASE/'samples/manifest.json')['cases']}
    output.mkdir(parents=True)
    def run(case):
        input_record=inputs[case['id']];path=BASE/input_record['input']
        assert digest(path)==case['source_sha256']
        binary=repo/f"builds/cpython-{case['python_version']}/pygbench_case_analysis"
        command=[str(binary),'--dump-observations','--sensitivity','insensitive',str(path),*case['entry_points']]
        directory=output/'cases'/case['id'];directory.mkdir(parents=True)
        with (directory/'analysis.json').open('wb') as stdout,(directory/'stderr.txt').open('wb') as stderr:
            completed=run_monitored(command,cwd=repo,stdout=stdout,stderr=stderr,timeout_seconds=300,memory_limit_bytes=16*2**30)
        save(directory/'run.json',{'command':command,'binary_sha256':digest(binary),'input_sha256':digest(path),
              'returncode':completed.exit_code,'resources':completed.resources.to_json()})
        if completed.exit_code:raise RuntimeError('Analyzer did not complete: '+case['id'])
        raw=read(directory/'analysis.json');native=read(BASE/input_record['disassembly'])
        projection=project.Projection(raw,case['bindings'],native)
        observations=list(projection.observations(case))
        swapped=json.loads(json.dumps(case))
        for component in swapped['components'].values():
            for q in component['queries']:q['expected_objects'],q['forbidden_objects']=q['forbidden_objects'],q['expected_objects']
        assert observations==list(projection.observations(swapped))
        save(directory/'observations.json.gz',{'queries':observations})
        result=score.score({'cases':[case]},{o['id']:o for o in observations},
                           {'analyzer':'CPyGraph','python_version':case['python_version'],'analysis_policy':'insensitive'})
        save(directory/'scores.json.gz',result)
        return case['id']
    with ThreadPoolExecutor(max_workers=args.workers) as pool:
        for i,case_id in enumerate(pool.map(run,oracle['cases']),1):print(f'{i}/30 {case_id}',flush=True)
    counts=recompute(output);save(output/'counts.json',counts)
    assert counts==recompute(BASE/'results'),'Candidate counts differ; retained new outputs for inspection.'
    print('PASS: reproduced all per-sample TP/FP/FN/TN and concrete/unresolved contributions.')

if __name__=='__main__':main()
