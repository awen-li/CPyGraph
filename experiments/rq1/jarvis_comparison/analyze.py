#!/usr/bin/env python3
"""Audit, normalize, score, and generate tables for the matched JARVIS study."""
import argparse
from collections import Counter
import hashlib
import json
from pathlib import Path
import statistics
import sys
from identities import SourceDomain

ROOT=Path(__file__).resolve().parents[3]
HERE=Path(__file__).resolve().parent

def read(p):return json.loads(p.read_text())
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
def save(p,d):p.parent.mkdir(parents=True,exist_ok=True);p.write_text(json.dumps(d,indent=2,sort_keys=True)+'\n')
def raw_edges(raw,tool):return {tuple(e) for e in raw['edges']} if tool=='cpygraph' else {(a,b) for a,bs in raw.items() for b in bs}

def projection_counts(audit,unique):
    reasons=Counter()
    included=sum(e['canonical'] is not None for e in audit)
    for e in audit:
        if e['canonical'] is None:
            why=e['caller_reason'] if e['caller_reason']!='included' else e['callee_reason']
            reasons[why]+=1
    return {'raw_edges':len(audit),'included_before_deduplication':included,'included_edges':len(unique),
            'merged_duplicates':included-len(unique),'excluded_edges':len(audit)-included,'excluded_by_reason':dict(reasons)}

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--results',type=Path,default=ROOT/'experiments/results/jarvis-comparison')
    args=p.parse_args();out=args.results.resolve()
    manifest=read(out/'manifest.json');protocol=manifest['protocol']
    frozen_protocol=out/'protocol.json'
    assert sha(frozen_protocol if frozen_protocol.exists() else HERE/'protocol.json')==manifest['protocol_sha256']
    for path,digest in manifest['source_sha256'].items():assert sha(ROOT/path)==digest,path
    assert len(manifest['runs'])==len(protocol['projects'])*2*protocol['repetitions']
    corrections=read(HERE/'identity_corrections.json')
    summary={'protocol':protocol,'projects':{},'all_runs_successful':True}
    for project in protocol['projects']:
        source=out/'inputs'/project;info=manifest['projects'][project]
        for file,digest in info['source_sha256'].items():assert sha(source/file)==digest
        assert sha(source/'analysis-roots.txt')==info['root_sha256']
        assert sha(out/'references'/(project+'.json'))==info['reference_sha256']
        domain=SourceDomain(source,corrections.get(project,{}))
        reference=raw_edges(read(out/'references'/(project+'.json')),'jarvis')
        truth,truth_audit=domain.project(reference)
        save(out/'normalized'/project/'reference.json',{'edges':sorted(truth),'audit':truth_audit,'symbols':domain.symbols})
        record={'python_files':info['python_files'],'physical_source_lines':info['physical_source_lines'],
                'roots':len(info['roots']),'reference':projection_counts(truth_audit,truth),'tools':{}}
        for tool in ['jarvis','cpygraph']:
            times=[];rss=[];first=None
            for rep in range(1,protocol['repetitions']+1):
                run=out/'runs'/project/tool/str(rep)
                status=read(run/'run.json')
                assert status['exit_code']==0 and status['valid_json'],(project,tool,rep,status)
                assert not status['resources']['timed_out'] and not status['resources']['memory_limit_exceeded']
                raw=read(run/'graph.json')
                if tool=='cpygraph':assert raw['root_count']==len(info['roots'])
                generated,audit=domain.project(raw_edges(raw,tool))
                if first is None:first=generated;first_audit=audit
                else:assert first==generated,(project,tool,'nondeterministic prediction',rep)
                times.append(status['resources']['wall_seconds']);rss.append(status['resources']['peak_rss_bytes'])
            tp,fp,fn=first&truth,first-truth,truth-first
            assert len(tp)+len(fn)==len(truth)
            assert len(tp)+len(fp)==len(first)
            save(out/'normalized'/project/(tool+'.json'),{'predictions':sorted(first),'tp':sorted(tp),'fp':sorted(fp),'fn':sorted(fn),'audit':first_audit})
            record['tools'][tool]={'tp':len(tp),'fp':len(fp),'fn':len(fn),
                'precision':len(tp)/len(first) if first else None,'recall':len(tp)/len(truth) if truth else None,
                'wall_seconds':times,'median_seconds':statistics.median(times),'sample_std_seconds':statistics.stdev(times),
                'median_peak_rss_mib':statistics.median(rss)/1024**2,'projection':projection_counts(first_audit,first),
                'normalized_predictions_identical_across_repetitions':True}
        summary['projects'][project]=record
    summary['totals']={}
    for tool in ['jarvis','cpygraph']:
        records=[r['tools'][tool] for r in summary['projects'].values()]
        counts={k:sum(r[k] for r in records) for k in ['tp','fp','fn']}
        counts['precision']=counts['tp']/(counts['tp']+counts['fp'])
        counts['recall']=counts['tp']/(counts['tp']+counts['fn'])
        summary['totals'][tool]=counts
    save(out/'summary.json',summary)
    rows=[]
    for name,r in summary['projects'].items():
        for tool in ['jarvis','cpygraph']:
            x=r['tools'][tool]
            rows.append(' & '.join([name,'JARVIS' if tool=='jarvis' else r'\tech',str(x['tp']),str(x['fp']),str(x['fn']),
                f"{x['precision']*100:.2f}",f"{x['recall']*100:.2f}",f"{x['median_seconds']:.3f}",f"{x['sample_std_seconds']:.3f}"])+r' \\')
    table=r'\begin{tabular}{llrrrrrrr}'+'\n'+r'\toprule'+'\n'+r'Project & Tool & TP & FP & FN & Prec. (\%) & Recall (\%) & Median (s) & SD (s) \\'+'\n'+r'\midrule'+'\n'+'\n'.join(rows)+'\n'+r'\bottomrule'+'\n'+r'\end{tabular}'+'\n'
    (out/'table.tex').write_text(table)
    # Supplemental projection audit shows the scope reduction for each source.
    rows=[]
    for name,r in summary['projects'].items():
        for label,stats in [('Reference',r['reference'])]+[(t.upper() if t=='jarvis' else r'\tech',r['tools'][t]['projection']) for t in ['jarvis','cpygraph']]:
            rows.append(' & '.join([name,label,str(stats['raw_edges']),str(stats['included_edges']),str(stats['excluded_edges']),str(stats['merged_duplicates'])])+r' \\')
    (out/'projection-table.tex').write_text(r'\begin{tabular}{llrrrr}'+'\n'+r'\toprule'+'\n'+r'Project & Source & Raw & Retained & Excluded & Merged \\'+'\n'+r'\midrule'+'\n'+'\n'.join(rows)+'\n'+r'\bottomrule'+'\n'+r'\end{tabular}'+'\n')
    inputs=[out/'manifest.json',HERE/'analyze.py',HERE/'identities.py',HERE/'identity_corrections.json']+sorted((out/'runs').glob('*/*/*/graph.json'))
    save(out/'aggregation-manifest.json',{'sha256':{str(f.relative_to(ROOT)):sha(f) for f in inputs}})
    print(json.dumps(summary,indent=2,sort_keys=True))

if __name__=='__main__':main()
