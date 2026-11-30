#!/usr/bin/env python3
"""Build, run, and audit the fixed-structure exception-flow control."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[3]


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def execute(command, log):
    with log.open('w') as stream:
        subprocess.run(command, cwd=ROOT, stdout=stream,
                       stderr=subprocess.STDOUT, check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--python-root', type=Path,
                        default=ROOT/'builds/cpython-venvs/cpython-3.10')
    parser.add_argument('--build-root', type=Path,
                        default=ROOT/'builds/exception-flow-control')
    parser.add_argument('--output', type=Path,
                        default=ROOT/'experiments/results/exception-flow-control')
    parser.add_argument('--jobs', type=int, default=4)
    args = parser.parse_args()
    out = args.output.resolve()
    if out.exists() and any(out.iterdir()):
        parser.error('output must be empty; use a new directory to preserve archived results')
    if args.jobs < 1:
        parser.error('jobs must be positive')
    out.mkdir(parents=True, exist_ok=True)
    python_root = args.python_root.resolve()
    paths = [ROOT/p for p in ('CMakeLists.txt', 'PYGBench/run.py',
                             'experiments/resource_monitor.py', 'experiments/rq3/run_ablations.py')]
    for directory in ('cpygraph', 'tests/pygbench', 'PYGBench/benchmarks',
                      'PYGBench/groundtruths', 'PYGBench/adapters',
                      'experiments/rq3/exception_flow_ablation'):
        paths.extend(p for p in (ROOT/directory).rglob('*')
                     if p.is_file() and p.suffix in ('.cpp', '.h', '.py', '.json'))
    manifest = {'git_head': subprocess.check_output(['git','rev-parse','HEAD'],cwd=ROOT,text=True).strip(),
                'sha256': {str(p.relative_to(ROOT)): sha(p) for p in sorted(set(paths))},
                'python': str(python_root/'bin/python'), 'python_sha256': sha(python_root/'bin/python'),
                'policy': 'insensitive', 'timeout_seconds': 1800, 'memory_gib': 32,
                'candidate_scope': '195 synchronous PYGBench cases; frozen labels',
                'control': 'same blocks and normal edges; exceptional successors removed',
                'projection': 'CFG endpoint selectors from the full run reused for both configurations',
                'commands': []}
    (out/'source.patch').write_bytes(subprocess.check_output(['git','diff','--','cpygraph','tests/pygbench','PYGBench/adapters/cpygraph.py','CMakeLists.txt'],cwd=ROOT))
    for mode in ('none', 'exception-flow'):
        build = args.build_root.resolve()/mode
        commands = [
            ['cmake','-S',str(ROOT),'-B',str(build),
             '-DPython3_EXECUTABLE='+str(python_root/'bin/python'),
             '-DPython3_ROOT_DIR='+str(python_root),'-DPython3_FIND_VIRTUALENV=ONLY',
             '-DBUILD_TESTING=ON','-DCPYGRAPH_BUILD_TOOLS=ON',
             '-DCPYGRAPH_BUILD_BENCHMARKS=ON','-DCPYGRAPH_ABLATION='+mode],
            ['cmake','--build',str(build),'--target','pygbench_case_analysis','--parallel',str(args.jobs)],
            [sys.executable,'PYGBench/run.py','evaluate','--executable',str(build/'pygbench_case_analysis'),
             '--output-dir',str(out/mode),'--policy','insensitive','--allow-unsound',
             '--retain-artifacts','--timeout-seconds','1800','--memory-gib','32']]
        for index, command in enumerate(commands):
            manifest['commands'].append(command)
            execute(command, out/(mode+'-'+str(index)+'.log'))
        manifest.setdefault('binaries',{})[mode] = sha(build/'pygbench_case_analysis')
    (out/'source-manifest.json').write_text(json.dumps(manifest,indent=2,sort_keys=True)+'\n')
    for script in ('project.py','analyze.py'):
        subprocess.run([sys.executable,str(Path(__file__).with_name(script)),
                        '--results',str(out)],cwd=ROOT,check=True)


if __name__ == '__main__':
    main()
