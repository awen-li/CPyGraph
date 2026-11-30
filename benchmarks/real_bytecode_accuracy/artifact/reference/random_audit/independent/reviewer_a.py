#!/usr/bin/env python3
"""Independent reviewer A. Reads only blind native evidence; no reference/analyzer imports."""
import json, collections, hashlib
from pathlib import Path
BASE=Path(__file__).resolve().parent
INPUT=BASE/'blind_candidates.json'
D=json.loads(INPUT.read_text())
EXIT='EXIT'

def conditional(op):return ('JUMP' in op and ('IF_' in op)) or op in ('FOR_ITER','SEND')
def jump(op):return 'JUMP' in op or op in ('FOR_ITER','SEND')
def terminal(op):return op in ('RETURN_VALUE','RETURN_CONST','RAISE_VARARGS','RERAISE')
def graph(c):
 ins=c['instructions']; idx={i['offset']:k for k,i in enumerate(ins)}
 leaders={ins[0]['offset']}
 for k,i in enumerate(ins):
  if jump(i['opname']):leaders.add(i['argval'])
  if jump(i['opname']) or terminal(i['opname']) or i['opname']=='YIELD_VALUE':
   if k+1<len(ins):leaders.add(ins[k+1]['offset'])
 for e in c['exception_entries']:
  leaders.update(v for v in (e['start'],e['end'],e['target']) if v in idx)
 blocks={}; owner={}; current=None
 for i in ins:
  if i['offset'] in leaders:current=i['offset'];blocks[current]=[]
  blocks[current].append(i);owner[i['offset']]=current
 adj={b:[] for b in blocks}; outcomes={}
 for b,seq in blocks.items():
  i=seq[-1]; op=i['opname']; k=idx[i['offset']]; nxt=owner[ins[k+1]['offset']] if k+1<len(ins) else EXIT
  if terminal(op):adj[b]=[EXIT]
  elif jump(op):
   dest=owner[i['argval']]
   if conditional(op):
    adj[b]=list(dict.fromkeys([dest,nxt]))
    if op=='FOR_ITER':outcomes[b]={'true':nxt,'false':dest}
    elif op=='SEND':outcomes[b]={'true':dest,'false':nxt}
    elif 'IF_FALSE' in op:outcomes[b]={'false':dest,'true':nxt}
    elif 'IF_TRUE' in op:outcomes[b]={'true':dest,'false':nxt}
    elif 'IF_NOT_NONE' in op:outcomes[b]={'false':dest,'true':nxt}
    elif 'IF_NONE' in op:outcomes[b]={'true':dest,'false':nxt}
    else:raise ValueError(op)
   else:adj[b]=[dest]
  else:adj[b]=[nxt]
 adj[EXIT]=[]
 return blocks,owner,adj,outcomes

def path(adj,s,t):
 q=collections.deque([s]); prev={s:None}
 while q:
  n=q.popleft()
  if n==t:
   a=[]
   while n is not None:a.append(n);n=prev[n]
   return a[::-1]
  for m in adj[n]:
   if m not in prev:prev[m]=n;q.append(m)
 return None

def pdsets(adj):
 universe=set(adj); pd={b:({EXIT} if b==EXIT else set(universe)) for b in adj}
 changed=True
 while changed:
  changed=False
  for b in adj:
   if b==EXIT:continue
   s={b}|set.intersection(*(pd[t] for t in adj[b]))
   if s!=pd[b]:pd[b]=s;changed=True
 return pd

def desc(blocks,b):
 if b==EXIT:return EXIT
 seq=blocks[b];i=seq[-1]
 return f"block {b}..{i['offset']} ({i['opname']} {i['argrepr']})"

def evaluate_graph(x):
 c=x['native_context'][0];blocks,owner,adj,outcomes=graph(c);pd=pdsets(adj)
 normal_adj={b:list(ds) for b,ds in adj.items()}
 exceptional={}
 if x['product']=='cfg':
  for e in c['exception_entries']:
   for b,seq in blocks.items():
    protected=[i['offset'] for i in seq if e['start']<=i['offset']<e['end']]
    if protected:
     t=owner[e['target']]
     if t not in adj[b]:adj[b].append(t)
     exceptional[b,t]={'range':[e['start'],e['end']],'handler':e['target'],'protected_offsets':protected}
 names=json.loads(x['candidate']) if x['relation']=='may-follow-path' else [x['subject'],x['candidate']]
 labels=[]; reasons=[]
 for a,b in zip(names,names[1:]):
  sa=x['bindings'][a]['offset'];tb=x['bindings'][b]['offset'];s=owner[sa];t=owner[tb]
  prefix=f"Native offsets {sa}->{tb}, {desc(blocks,s)} -> {desc(blocks,t)}. "
  if x['product']=='cfg':
   p=path(adj,s,t)
   if p is not None:
    labels.append('positive')
    ep=[{'from_block':a,'to_block':b,**exceptional[a,b]} for a,b in zip(p,p[1:]) if b not in normal_adj[a]]
    reasons.append(prefix+f"Full CFG witness block-start path {p}; equality is reflexive reachability. Exceptional steps {ep}. Normal-only reachable: {path(normal_adj,s,t) is not None}.")
   else:
    reach=[v for v in blocks if path(adj,s,v) is not None]
    labels.append('negative');reasons.append(prefix+f"Exhaustive full-CFG traversal (including protected-region handler transfers) reaches block starts {reach}, excluding {t}; successors of source are {adj[s]}.")
  else:
   requested=x['relation'].replace('may-control-','')
   edges=outcomes.get(s,{})
   if not edges:
    labels.append('negative');reasons.append(prefix+f"Source block has no conditional true/false successor (normal successors {adj[s]}), hence no immediate outcome-labelled CD edge.")
    continue
   controlled={out:(t in pd[dest] and (t not in pd[s] or t==s)) for out,dest in edges.items()}
   if x['relation']=='may-follow-path':yes=any(controlled.values());label='positive' if yes else 'negative'
   elif requested in controlled:yes=controlled[requested];label='positive' if yes else 'negative'
   else:
    vals=set(controlled.values()); label=('positive' if True in vals else 'negative') if len(vals)==1 else 'unresolved'
   labels.append(label)
   reasons.append(prefix+f"Successor outcomes {edges}; target postdominates each successor: { {o:t in pd[d] for o,d in edges.items()} }; target strictly postdominates source: {t in pd[s] and t!=s}; direct CD tests {controlled}. Requested {requested}."+(' IF_NONE/NOT_NONE true/false naming is not established by native evidence.' if label=='unresolved' else ''))
 return ('negative' if 'negative' in labels else 'unresolved' if 'unresolved' in labels else 'positive'),reasons

# Hand-derived native instruction def/use and allocation/call checks, independent of any analyzed/reference graphs.
MANUAL={
128:('negative','Call142 consumes callable LOAD_GLOBAL _split_identifier124 and keyword136 (PRECALL138). Supplementary native module root binds code:_split_identifier at204 -> MAKE_FUNCTION206 -> STORE_NAME _split_identifier208, distinct from code:_term_path112 -> MAKE_FUNCTION114 -> STORE_NAME _term_path116. The selected site calls function18 _split_identifier, not candidate function10 _term_path.'),
129:('positive','Call2496 consumes LOAD_GLOBAL _read_term_file2476 with arguments glossary_dir2488 and term2490, PRECALL2492. Supplementary native module root binds code:_read_term_file148 -> MAKE_FUNCTION150 -> STORE_NAME _read_term_file152, identifying candidate function12. Thus this exact selected site directly calls that function.'),
130:('negative','Subject384 is RETURN_VALUE terminating the error-return branch, consuming CALL374. Candidate46 is an earlier LOAD_CONST filename. Return384 defines no later in-function value, and no normal successor reaches46; def-to-use relation cannot run backward from this terminal return to46.'),
131:('positive','STORE_FAST @py_assert2 at274 defines the local loaded at276 and then312 along false branch278->280. No intervening store to @py_assert2 occurs. Direct definition274->use312 establishes DDG reachability.'),
132:('positive','STORE_FAST url12 defines the value loaded by LOAD_FAST_BORROW url300; normal path through with setup132/206/276 reaches300 and contains no intervening assignment to url. Thus direct local definition12->use300.'),
133:('positive','FOR_ITER4448 yields element stored by STORE_FAST i4452. LOAD_FAST i4464 immediately reads that binding (intervening4454 only loads global round). Def-to-use edge4452->4464.'),
134:('positive','LOAD_CONST True32 pushes the value consumed by RETURN_VALUE34. Direct operand def32->use34.'),
135:('positive','STORE_FAST m8 binds each iteration element; LOAD_FAST m52 reads it after the first m.get call42. No intervening STORE_FAST m exists between8 and52. Direct definition8->use52.'),
136:('negative','LOAD_FAST @py_assert2 at230 reads None established by LOAD_CONST None2 -> STORE_FAST @py_assert2 4. Candidate BUILD_MAP1452 executes later on a different assertion-failure path; it cannot supply this already-read constant binding.'),
137:('negative',"Subject LOAD_CONST144 produces 'urdf'; candidate LOAD_CONST20 denotes 'arms'. Distinct unequal string constants cannot denote the same concrete object."),
138:('negative','Subject LOAD_CONST78 produces None, while candidate LOAD_CONST60 produces True. None and True are distinct objects; the branch34->78 bypasses60.'),
139:('negative',"Subject LOAD_CONST986 produces string 'py7'; candidate LOAD_CONST14 is keyword-name tuple ('ca',). Their distinct types/values exclude identity."),
140:('negative',"LOAD_FAST @py_assert11 at246 reads LOAD_CONST 'b'238 -> STORE_FAST @py_assert11 240; candidate BUILD_MAP842 is a later formatting dictionary. A string binding cannot alias that map."),
141:('negative','Subject LOAD_CONST176 produces integer1; candidate LOAD_CONST86 produces None. These objects differ, and86 lies on the early-return path ending88.'),
142:('negative',"Subject LOAD_CONST140 produces 'my-run'; candidate RETURN_CONST None156 returns None. Even if returned constants count as allocation origins, this string cannot point to None."),
143:('positive','Offset232 is RETURN_CONST None. Under clarified semantic instruction-observation contract (returned values included), the observed value is its co_consts None constant at origin232. Thus its returned constant denotes the same candidate constant object.'),
144:('positive',"LOAD_CONST46 produces constant string 'transmission' at candidate origin46; the instruction result is exactly its own constant object."),
145:('positive',"LOAD_CONST66 produces constant string 'c++' at candidate origin66 on true branch64->66; its result denotes that constant object."),
146:('positive',"LOAD_CONST5936 (prefixed by EXTENDED_ARG5934) produces tuple ('name', 'str') at the same candidate offset5936. The prefix changes operand encoding, not the loaded constant identity."),
147:('positive',"LOAD_CONST318 produces string 'llm'; its instruction result is the candidate constant object originating at318."),
148:('positive',"LOAD_CONST142 produces keyword tuple ('before',), consumed by CALL_FUNCTION_KW144. Subject and candidate origin142 denote this same loaded tuple."),
149:('positive','Offset1752 is RETURN_CONST None. Under clarified semantic instruction-observation contract (returned values included), the observed value is its co_consts None constant at origin1752. Subject and candidate denote that same returned constant.'),
150:('positive','BUILD_MAP2 creates dictionary, STORE_FAST coord_id_dict4 binds it. Loop STORE_SUBSCR154 mutates contents, with no rebinding of coord_id_dict. LOAD_FAST coord_id_dict168 therefore returns the object allocated at2, via2->4->168.')
}

def main():
 out=[]
 for x in sorted(D,key=lambda x:x['audit_id']):
  number=int(x['audit_id'].split('-')[1])
  if x['product'] in ('cfg','cdg'):label,evidence=evaluate_graph(x)
  else:label,ev=MANUAL[number];evidence=[ev]
  out.append({'audit_id':x['audit_id'],'label':label,'evidence':evidence})
 assert len(out)==150 and len({x['audit_id'] for x in out})==150
 report={'reviewer':'A','method':'Independent reconstruction of maximal native basic blocks, normal-flow edges plus native exception-table transfers for CFG queries, iterative postdominator sets with a common synthetic exit, and direct outcome-labelled control dependence; LLM native operand/local reasoning for DDG/PTA and package CG calls with supplied native module bindings. All adjacent path relations checked. No original generator, reference labels, analyzer graph, scores, or other reviewer outputs consulted.', 'provenance':{'input':'blind_candidates.json','input_sha256':hashlib.sha256(INPUT.read_bytes()).hexdigest(),'supplement':'cg_module_context.json','supplement_sha256':hashlib.sha256((BASE/'cg_module_context.json').read_bytes()).hexdigest(),'contract_only_read':'experiments/real_bytecode_accuracy/project.py lines75-185','contract_clarifications_from_coordinator':['PTA semantic instruction observations include returned values, including RETURN_CONST co_consts value.','None-branch predicate is is None: IF_NONE jump=true, IF_NOT_NONE jump=false.','CFG reachability includes exception edges; initial normal-only pass preserved in reviewer_a_initial.json.'],'implementation':'reviewer_a.py'},'limitations':['Native exception table provides protected-region to handler transfers. CFG positive exception-only witnesses occur at actual CALL instructions (106,111,116). All CDG contexts lack exception metadata.','CG uses supplied static package module bindings, without unconstrained external monkeypatching.'], 'entries':out}
 (BASE/'reviewer_a.json').write_text(json.dumps(report,indent=2)+'\n')
 print(collections.Counter((next(x['product'] for x in D if x['audit_id']==e['audit_id']),e['label']) for e in out))
 for e in out:
  if e['label']=='unresolved':print(e)
if __name__=='__main__':main()
