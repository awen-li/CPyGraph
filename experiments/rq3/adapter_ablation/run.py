#!/usr/bin/env python3
"""Run paired adapter-record ablations on the frozen synchronous PYGBench suite."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[3]

def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--version', choices=['3.11','3.12','3.13','3.14'], required=True)
    p.add_argument('--python-root', type=Path, required=True)
    p.add_argument('--output', type=Path, required=True)
    p.add_argument('--jobs', type=int, default=4)
    args = p.parse_args()
    out = args.output.resolve()
    if out.exists() and any(out.iterdir()):
        p.error('output must be empty; preserve previous runs')
    out.mkdir(parents=True, exist_ok=True)
    paths = [ROOT/'CMakeLists.txt']
    for directory in ['cpygraph','tests/pygbench','PYGBench','experiments/rq3/adapter_ablation']:
        paths += [f for f in (ROOT/directory).rglob('*') if f.is_file() and f.suffix in ('.cpp','.h','.py','.json') and '__pycache__' not in f.parts and 'results' not in f.parts]
    manifest = {'git_head':subprocess.check_output(['git','rev-parse','HEAD'],cwd=ROOT,text=True).strip(),
                'sha256':{str(f.relative_to(ROOT)):sha(f) for f in sorted(set(paths))},
                'python_version':args.version,'python':str(args.python_root/'bin/python'),
                'python_sha256':sha(args.python_root/'bin/python'), 'policy':'insensitive',
                'commands':[], 'binaries':{}}
    (out/'source.patch').write_bytes(subprocess.check_output(['git','diff','--','CMakeLists.txt','cpygraph','tests/pygbench','PYGBench/adapters/cpygraph.py'],cwd=ROOT))
    modes = ['none','call-layout']
    if args.version in ('3.13','3.14'): modes.append('closure-attachment')
    for mode in modes:
        build = ROOT/'builds/adapter-ablation'/args.version/mode
        commands = [
            ['cmake','-S',str(ROOT),'-B',str(build),'-DPython3_EXECUTABLE='+str(args.python_root/'bin/python'),
             '-DPython3_ROOT_DIR='+str(args.python_root),'-DPython3_FIND_VIRTUALENV=ONLY','-DBUILD_TESTING=ON',
             '-DCPYGRAPH_BUILD_TOOLS=ON','-DCPYGRAPH_BUILD_BENCHMARKS=ON','-DCPYGRAPH_ABLATION='+mode],
            ['cmake','--build',str(build),'--target','pygbench_case_analysis','--parallel',str(args.jobs)],
            [sys.executable,'PYGBench/run.py','evaluate','--executable',str(build/'pygbench_case_analysis'),
             '--output-dir',str(out/mode),'--policy','insensitive','--allow-unsound','--retain-artifacts',
             '--timeout-seconds','1800','--memory-gib','32']]
        for index, command in enumerate(commands):
            manifest['commands'].append(command)
            (out/'source-manifest.json').write_text(json.dumps(manifest,indent=2,sort_keys=True)+'\n')
            print(args.version, mode, index, flush=True)
            with (out/f'{mode}-{index}.log').open('w') as log:
                subprocess.run(command,cwd=ROOT,stdout=log,stderr=subprocess.STDOUT,check=True)
        manifest['binaries'][mode] = sha(build/'pygbench_case_analysis')
    (out/'source-manifest.json').write_text(json.dumps(manifest,indent=2,sort_keys=True)+'\n')

if __name__ == '__main__': main()
