#!/usr/bin/env python3
"""Test runtime/input compatibility, without treating smoke runs as accuracy results."""
import argparse
import ast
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
PROJECTS={'bpytop':['bpytop.py'],'sshtunnel':['sshtunnel.py'],
          'sqlparse':['sqlparse'],'furl':['furl'],'rich-cli':['src/rich_cli'],
          'TextRank4ZH':['textrank4zh']}

def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--upstream',type=Path,default=ROOT/'builds/baselines/jarvis-upstream')
    p.add_argument('--python',type=Path,default=ROOT/'builds/baselines/jarvis-python310/bin/python')
    p.add_argument('--matched-roots',action='store_true')
    p.add_argument('--tool',choices=['jarvis','cpygraph'],required=True)
    p.add_argument('--cpygraph',type=Path,default=ROOT/'builds/jarvis-feasibility/tools/pygCG')
    p.add_argument('--output',type=Path,default=ROOT/'experiments/results/jarvis-feasibility/runtime-check')
    args=p.parse_args()
    out=args.output.resolve()
    if args.matched_roots: out=out/'matched-roots'
    out.mkdir(parents=True,exist_ok=True)
    upstream=args.upstream.resolve()
    artifact=upstream/'Jarvis'
    manifest={'purpose':('feasibility with explicit identical roots; no final accuracy claim' if args.matched_roots else 'feasibility only; root policies differ; no comparative timing or accuracy claim'),
              'upstream_commit':subprocess.check_output(['git','rev-parse','HEAD'],cwd=upstream,text=True).strip(),
              'python':subprocess.check_output([str(args.python),'--version'],text=True).strip(),
              'setuptools':'80.9.0','tool':args.tool,'projects':[]}
    for project, selections in PROJECTS.items():
        source=artifact/'dataset/macro_benchmark/pj'/project
        staged=out/'inputs'/project
        files=[]
        for entry in selections:
            path=source/entry
            files+=sorted(path.rglob('*.py')) if path.is_dir() else [path]
        # Keep application code only; identical bytes and module paths for both tools.
        for src in files:
            relative=src.relative_to(source)
            if project=='rich-cli': relative=relative.relative_to('src')
            dest=staged/relative
            dest.parent.mkdir(parents=True,exist_ok=True)
            if dest.exists(): assert dest.read_bytes()==src.read_bytes()
            else: shutil.copyfile(src,dest)
        files=sorted(staged.rglob('*.py'))
        roots=[]
        class Definitions(ast.NodeVisitor):
            def __init__(self,module): self.scope=[module]
            def visit_ClassDef(self,node):
                self.scope.append(node.name)
                for child in node.body: self.visit(child)
                self.scope.pop()
            def visit_FunctionDef(self,node):
                self.scope.append(node.name)
                roots.append('.'.join(self.scope))
                for child in node.body: self.visit(child)
                self.scope.pop()
            def visit_AsyncFunctionDef(self,node): pass
        for file in files:
            parts=list(file.relative_to(staged).with_suffix('').parts)
            if parts[-1]=='__init__':parts.pop()
            module='.'.join(parts)
            roots.append(module)
            Definitions(module).visit(ast.parse(file.read_text()))
        roots=sorted(set(roots))
        root_file=staged/'analysis-roots.txt'
        root_file.write_text('\n'.join(roots)+'\n')
        run=out/args.tool/project
        if run.exists(): raise ValueError('preserve previous run: '+str(run))
        run.mkdir(parents=True)
        if args.tool=='jarvis':
            cmd=[str(args.python.absolute()),str(artifact/'tool/Jarvis/jarvis_cli.py'),*[str(f) for f in files],
                 '--package',str(staged),'--precision','-o',str(run/'graph.json')]
        else:
            cmd=[str(args.cpygraph.resolve()),str(staged),'--no-profile']
        if args.matched_roots:
            if args.tool=='jarvis':cmd += ['--entry_point',*roots]
            else:cmd=[str(ROOT/'builds/jarvis-feasibility/matched_cg'),str(staged),str(root_file)]
        print(args.tool,project,flush=True)
        with (run/'stdout.log').open('wb') as stdout,(run/'stderr.log').open('wb') as stderr:
            m=run_monitored(cmd,cwd=ROOT,stdout=stdout,stderr=stderr,
                            environment={**os.environ,'PYTHONHASHSEED':'0'},timeout_seconds=120,
                            memory_limit_bytes=2*1024**3)
        graph_path=run/('graph.json' if args.tool=='jarvis' else 'stdout.log')
        result={'project':project,'command':cmd,'exit_code':m.exit_code,'resources':m.resources.to_json(),
                'python_files':len(files),'explicit_roots':roots if args.matched_roots else None,'source_lines':sum(len(f.read_text(errors='replace').splitlines()) for f in files),
                'source_sha256':{str(f.relative_to(staged)):sha(f) for f in files},
                'reference_sha256':sha(artifact/'ground_truth/macro_benchmark'/project/'EA.json')}
        try:
            graph=json.loads(graph_path.read_text())
            if args.tool=='jarvis':
                result['emitted_edges']=sum(len(v) for v in graph.values())
            else:
                result['emitted_edges']=len(graph['edges'])
                result['discovered_code_objects']=graph['discovered_code_objects']
                result['analyzed_code_objects']=graph['analyzed_code_objects']
            result['valid_json']=True
        except (ValueError,OSError,KeyError): result['valid_json']=False
        (run/'run.json').write_text(json.dumps(result,indent=2,sort_keys=True)+'\n')
        manifest['projects'].append(result)
        (out/(args.tool+'-manifest.json')).write_text(json.dumps(manifest,indent=2,sort_keys=True)+'\n')
        print(project,m.exit_code,result['valid_json'],result.get('emitted_edges'),flush=True)

if __name__=='__main__':main()
