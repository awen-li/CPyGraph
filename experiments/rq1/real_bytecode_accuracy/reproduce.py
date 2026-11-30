#!/usr/bin/env python3
"""Evaluate the 30 frozen native inputs with the current checkout and compare scores.

The archived artifact and reference labels remain unchanged. Source and binary
hashes describe this new run, which may differ from the historical study.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import gzip
import importlib.util
import json
from pathlib import Path
import sys
import subprocess
import statistics

ROOT = Path(__file__).resolve().parents[3]
ARTIFACT = ROOT / 'benchmarks/real_bytecode_accuracy/artifact'
sys.path.insert(0, str(ARTIFACT / 'scripts'))
from verify import BASE, PRODUCTS, read, digest, recompute

def save(path,data):
    path.parent.mkdir(parents=True,exist_ok=True)
    encoded=(json.dumps(data,indent=2,sort_keys=True)+'\n').encode()
    path.write_bytes(gzip.compress(encoded,mtime=0) if path.suffix=='.gz' else encoded)

def load_module(name,path):
    spec=importlib.util.spec_from_file_location(name,path)
    module=importlib.util.module_from_spec(spec);spec.loader.exec_module(module);return module

def summarize(counts):
    per_sample = {}
    mean_sd = {}
    for product in PRODUCTS:
        rows = []
        for sample in ('sample-01', 'sample-02', 'sample-03'):
            row = dict(counts[sample+'/'+product])
            for metric, error in (('precision', 'fp'), ('recall', 'fn')):
                denominator = row['tp'] + row[error]
                row[metric+'_percent'] = 100 * row['tp'] / denominator if denominator else None
            per_sample[sample+'/'+product] = row
            rows.append(row)
        mean_sd[product] = {}
        for metric in ('precision', 'recall'):
            values = [row[metric+'_percent'] for row in rows]
            mean_sd[product][metric] = {
                'mean_percent': statistics.mean(values) if None not in values else None,
                'sample_sd_percentage_points': statistics.stdev(values) if None not in values else None,
            }
    return {'per_sample': per_sample, 'mean_sd': mean_sd,
            'aggregation': 'Equal weight per sample; sample standard deviation.'}

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build-root',type=Path,default=ROOT/'builds')
    parser.add_argument('--output',type=Path,required=True)
    parser.add_argument('--workers',type=int,default=2)
    args=parser.parse_args();repo=ROOT;output=args.output.resolve()
    if args.workers < 1:parser.error('--workers must be positive')
    if output.exists():raise SystemExit('Use a fresh output directory.')
    # Verify the packaged reference and inputs before evaluating a new revision.
    for name,value in read(BASE/'checksums.json').items():
        if digest(BASE/name)!=value:raise SystemExit('Artifact checksum mismatch: '+name)
    sys.path.insert(0,str(repo));sys.path.insert(0,str(repo/'PYGBench/groundtruths'))
    from experiments.resource_monitor import run_monitored
    import score
    project=load_module('real_bytecode_project',Path(__file__).with_name('project.py'))
    oracle=read(BASE/'reference/oracle.json.gz')
    inputs={c['id']:c for c in read(BASE/'samples/manifest.json')['cases']}
    output.mkdir(parents=True)
    sources = [p for folder in ('cpygraph', 'experiments/rq1/real_bytecode_accuracy',
                                'PYGBench/adapters', 'PYGBench/groundtruths')
               for p in (repo/folder).rglob('*') if p.suffix in ('.py', '.cpp', '.h')]
    sources += [repo/'experiments/resource_monitor.py', repo/'tests/pygbench/case_analysis.cpp',
                repo/'CMakeLists.txt']
    save(output/'manifest.json', {
        'source_revision': subprocess.check_output(['git','rev-parse','HEAD'],cwd=repo,text=True).strip(),
        'sources': {str(p.relative_to(repo)):digest(p) for p in sources},
        'artifact_checksums_sha256': digest(BASE/'checksums.json'),
        'build_root': str(args.build_root.resolve()), 'workers':args.workers,
        'policy':'insensitive', 'timeout_seconds':300, 'memory_limit_bytes':16*2**30,
    })
    def run(case):
        input_record=inputs[case['id']];path=BASE/input_record['input']
        assert digest(path)==case['source_sha256']
        binary=args.build_root.resolve()/f"cpython-{case['python_version']}/pygbench_case_analysis"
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
    save(output/'summary.json', summarize(counts))
    expected=recompute(BASE/'results')
    save(output/'comparison.json', {'matches_recorded_counts':counts==expected,
         'differences':{key:{'recorded':expected[key],'current':counts.get(key)}
                        for key in expected if counts.get(key)!=expected[key]}})
    print('Recorded counts match.' if counts==expected else
          'Counts differ from the recorded study; see comparison.json.')

if __name__=='__main__':main()
