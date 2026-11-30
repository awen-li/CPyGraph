#!/usr/bin/env python3
"""Run the frozen six-application comparison; preserve every timed execution."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

ROOT=Path(__file__).resolve().parents[3]
sys.path.insert(0,str(ROOT))
from experiments.resource_monitor import run_monitored
from experiments.rq1.jarvis_comparison.feasibility import PROJECTS


def sha(path):return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--output',type=Path,default=ROOT/'experiments/results/jarvis-comparison')
    p.add_argument('--protocol',type=Path,default=Path(__file__).with_name('protocol.json'))
    p.add_argument('--driver',type=Path,default=ROOT/'builds/jarvis-feasibility/matched_cg')
    args=p.parse_args()
    out=args.output.resolve()
    if out.exists() and any(out.iterdir()):p.error('use a new output directory; preserve prior runs')
    out.mkdir(parents=True,exist_ok=True)
    upstream=ROOT/'builds/baselines/jarvis-upstream'
    artifact=upstream/'Jarvis'
    python=ROOT/'builds/baselines/jarvis-python310/bin/python'
    driver=args.driver.resolve()
    library=ROOT/'builds/jarvis-feasibility/libcpygraph.so.0.1.0'
    pilot=ROOT/'experiments/results/jarvis-feasibility/runtime-check/matched-roots'
    protocol=json.loads(args.protocol.read_text())
    commit=subprocess.check_output(['git','rev-parse','HEAD'],cwd=upstream,text=True).strip()
    assert commit==protocol['upstream_commit']
    assert not subprocess.check_output(['git','status','--porcelain'],cwd=upstream,text=True).strip()
    assert subprocess.check_output([str(python),'--version'],text=True).strip()=='Python '+protocol['python']
    manifest={'protocol':protocol,'protocol_sha256':sha(args.protocol),
              'cpygraph_head':subprocess.check_output(['git','rev-parse','HEAD'],cwd=ROOT,text=True).strip(),
              'interpreter':str(python),'interpreter_sha256':sha(python),
              'driver_sha256':sha(driver),'library_sha256':sha(library),
              'projects':{},'runs':[]}
    paths=[ROOT/'CMakeLists.txt',ROOT/'tools/common/package_cli.h',ROOT/'experiments/resource_monitor.py']
    for folder in ['cpygraph','experiments/rq1/jarvis_comparison','builds/baselines/jarvis-upstream/Jarvis/tool/Jarvis']:
        paths.extend(x for x in (ROOT/folder).rglob('*') if x.is_file() and x.suffix in ['.h','.cpp','.py','.json'])
    manifest['source_sha256']={str(x.relative_to(ROOT)):sha(x) for x in sorted(set(paths))}
    (out/'source.patch').write_bytes(subprocess.check_output(['git','diff','--','CMakeLists.txt','cpygraph','tools'],cwd=ROOT))
    shutil.copyfile(args.protocol,out/'protocol.json')
    for project in PROJECTS:
        staged=out/'inputs'/project
        shutil.copytree(pilot/'inputs'/project,staged,ignore=shutil.ignore_patterns('__pycache__','*.pyc'))
        reference=artifact/'ground_truth/macro_benchmark'/project/'EA.json'
        (out/'references').mkdir(exist_ok=True)
        shutil.copyfile(reference,out/'references'/(project+'.json'))
        roots=(staged/'analysis-roots.txt').read_text().splitlines()
        files=sorted(staged.rglob('*.py'))
        manifest['projects'][project]={'source_sha256':{str(x.relative_to(staged)):sha(x) for x in files},
            'root_sha256':sha(staged/'analysis-roots.txt'),'roots':roots,'reference_sha256':sha(reference),
            'python_files':len(files),'physical_source_lines':sum(len(x.read_text().splitlines()) for x in files)}
    (out/'manifest.json').write_text(json.dumps(manifest,indent=2,sort_keys=True)+'\n')
    for repetition in range(1,protocol['repetitions']+1):
        order=['jarvis','cpygraph'] if repetition%2 else ['cpygraph','jarvis']
        for project in PROJECTS:
            staged=out/'inputs'/project
            files=sorted(staged.rglob('*.py'))
            roots=manifest['projects'][project]['roots']
            for tool in order:
                assert sha(driver)==manifest['driver_sha256']
                assert sha(library)==manifest['library_sha256']
                run=out/'runs'/project/tool/str(repetition)
                run.mkdir(parents=True)
                if tool=='jarvis':
                    command=[str(python),str(artifact/'tool/Jarvis/jarvis_cli.py'),*[str(f) for f in files],
                             '--package',str(staged),'--precision','--entry_point',*roots,'-o',str(run/'graph.json')]
                else:command=[str(driver),str(staged),str(staged/'analysis-roots.txt')]
                print(repetition,project,tool,flush=True)
                with (run/('graph.json' if tool=='cpygraph' else 'stdout.log')).open('wb') as stdout,(run/'stderr.log').open('wb') as stderr:
                    measured=run_monitored(command,cwd=ROOT,stdout=stdout,stderr=stderr,
                        environment={**os.environ,'PYTHONHASHSEED':'0','PYTHONDONTWRITEBYTECODE':'1'},
                        timeout_seconds=protocol['limits']['timeout_seconds'],
                        memory_limit_bytes=protocol['limits']['memory_gib']*1024**3)
                result={'project':project,'tool':tool,'repetition':repetition,'command':command,
                        'exit_code':measured.exit_code,'resources':measured.resources.to_json()}
                assert sha(driver)==manifest['driver_sha256']
                assert sha(library)==manifest['library_sha256']
                try:
                    raw=json.loads((run/'graph.json').read_text())
                    result['valid_json']=True
                    if tool=='cpygraph':assert raw['root_count']==len(roots)
                except (ValueError,OSError):result['valid_json']=False
                (run/'run.json').write_text(json.dumps(result,indent=2,sort_keys=True)+'\n')
                manifest['runs'].append(result)
                (out/'manifest.json').write_text(json.dumps(manifest,indent=2,sort_keys=True)+'\n')
                print('  exit',result['exit_code'],'JSON',result['valid_json'],flush=True)
    print('Finished',len(manifest['runs']),'runs',flush=True)

if __name__=='__main__':main()
