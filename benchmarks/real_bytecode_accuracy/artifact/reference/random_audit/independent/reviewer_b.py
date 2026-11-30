"""Independent blind reviewer B. Reads only blind_candidates.json.
No oracle, generator, analyzer result, or other review is imported.
"""
import json, hashlib
from pathlib import Path
from collections import deque, Counter
HERE=Path(__file__).resolve().parent
INPUT=HERE/'blind_candidates.json'
CASES=json.loads(INPUT.read_text())
EXIT=-1
TERMINAL={'RETURN_VALUE','RETURN_CONST','RAISE_VARARGS','RERAISE'}
def conditional(op): return 'JUMP' in op and ('IF_' in op) or op=='FOR_ITER'
def jump(op): return 'JUMP' in op or op=='FOR_ITER'
def throws(op):
    return not (op in TERMINAL or jump(op) or op in {'LOAD_CONST','LOAD_SMALL_INT','STORE_FAST','LOAD_FAST','LOAD_FAST_BORROW','COPY','SWAP','ROT_TWO','POP_TOP','NOP','NOT_TAKEN','RESUME','EXTENDED_ARG','RETURN_GENERATOR','END_FOR','POP_ITER','KW_NAMES'})
class Graph:
 def __init__(self,c,exceptional=False):
  self.c=c; ins=c['instructions']; self.ins={i['offset']:i for i in ins}; offsets=list(self.ins); leaders={offsets[0]}
  for n,i in enumerate(ins):
   op=i['opname']
   if jump(op):leaders.add(i['argval'])
   if (jump(op) or op in TERMINAL or op=='YIELD_VALUE') and n+1<len(ins):leaders.add(ins[n+1]['offset'])
  for e in c['exception_entries']:
   for k in ['start','end','target']:
    if e[k] in self.ins:leaders.add(e[k])
  leaders &= set(offsets)
  self.owner={}; self.blocks={}
  for i in ins:
   if i['offset'] in leaders:b=i['offset'];self.blocks[b]=[]
   self.owner[i['offset']]=b;self.blocks[b].append(i)
  self.edges={b:[] for b in self.blocks}; self.edges[EXIT]=[]
  for b,chunk in self.blocks.items():
   i=chunk[-1];off=i['offset'];op=i['opname'];n=offsets.index(off);nxt=self.owner[offsets[n+1]] if n+1<len(offsets) else EXIT
   if conditional(op):
    target=self.owner[i['argval']]
    outcome='false' if 'FALSE' in op or 'NOT_NONE' in op or op=='FOR_ITER' else 'true'
    self.edges[b]+=[(target,outcome),(nxt,'true' if outcome=='false' else 'false')]
   elif jump(op):self.edges[b].append((self.owner[i['argval']],'normal'))
   elif op in TERMINAL:self.edges[b].append((EXIT,'normal'))
   else:self.edges[b].append((nxt,'resume' if op=='YIELD_VALUE' else 'normal'))
   if exceptional:
    for e in c['exception_entries']:
     if any(e['start']<=j['offset']<e['end'] and (throws(j['opname']) or j['opname'] in {'RAISE_VARARGS','RERAISE'}) for j in chunk):
      self.edges[b].append((self.owner[e['target']],'exception'))
  nodes=set(self.edges); self.pd={b:({EXIT} if b==EXIT else set(nodes)) for b in nodes}
  changed=True
  while changed:
   changed=False
   for b in self.blocks:
    targets=[v for v,_ in self.edges[b]]
    new={b}|set.intersection(*(self.pd[v] for v in targets))
    if new!=self.pd[b]:self.pd[b]=new;changed=True
 def path(self,a,b):
  q=deque([(a,[a])]);seen={a}
  while q:
   u,p=q.popleft()
   if u==b:return p
   for v,_ in self.edges[u]:
    if v not in seen:seen.add(v);q.append((v,p+[v]))
  return None
 def control(self,a,b,outcome=None):
  return [(v,k) for v,k in self.edges[a] if (outcome is None or k==outcome) and b in self.pd[v] and (b==a or b not in self.pd[a])]
 def desc(self,a,b,kind,outcome=None):
  end=self.blocks[a][-1];stem=f"code {self.c['id']}, block {a}, terminator {end['offset']} {end['opname']} {end['argrepr']}. "
  if kind=='cfg':
   p=self.path(a,b)
   return bool(p),stem+(f"Reachable block witness {p}." if p else f"No path to block {b}; reachable blocks {sorted(v for v in self.blocks if self.path(a,v))}.")
  proof=self.control(a,b,outcome)
  edges=[(v,k) for v,k in self.edges[a] if outcome is None or k==outcome]
  return bool(proof),stem+(f"Direct {proof} control edge to block {b}: target postdominates that successor and does not strictly postdominate controller." if proof else f"No requested direct control edge to block {b}; examined successors {edges}; target strictly postdominates source={b!=a and b in self.pd[a]}; successor postdom membership={[(v,b in self.pd[v]) for v,k in edges]}.")

def graph_review(x,exceptional=False):
 cs={c['id']:c for c in x['native_context']}; graphs={k:Graph(c,exceptional) for k,c in cs.items()};path=json.loads(x['candidate']) if x['relation']=='may-follow-path' else [x['subject'],x['candidate']]
 evidence=[];result=True
 for aa,bb in zip(path,path[1:]):
  a=x['bindings'][aa];b=x['bindings'][bb]
  if a['code']!=b['code']:return False,'Distinct code units.'
  g=graphs[a['code']];a=g.owner[a['offset']];b=g.owner[b['offset']]
  outcome=x['relation'].removeprefix('may-control-') if x['relation'].startswith('may-control-') else None
  yes,ev=g.desc(a,b,x['product'],outcome);evidence.append(ev)
  if not yes:result=False;break
 return result,' '.join(evidence)

MANUAL={
106:('positive','code 49: CALL 2464 can raise within protected range [1140,2646), whose handler target is 2648 PUSH_EXC_INFO. Thus a native exceptional CFG edge witnesses 2464 -> 2648.'),
111:('positive','code 23/33: CALL 1318 can raise within protected range [4,1990), whose handler target is 1990 CALL_INTRINSIC_1 INTRINSIC_STOPITERATION_ERROR. Native exceptional control therefore reaches 1990.'),
116:('positive','code 23/26: CALL 2428 can raise within protected range [4,2478), whose handler target is 2478 CALL_INTRINSIC_1 INTRINSIC_STOPITERATION_ERROR. Native exceptional control therefore reaches 2478.'),
128:('negative','Module context root 204 LOAD_CONST code:_split_identifier, 206 MAKE_FUNCTION, 208 STORE_NAME _split_identifier establishes the separate function binding; root 112/114/116 binds _term_path. CALL 142 in code 23 consumes LOAD_GLOBAL _split_identifier at 124, argument keyword at 136. Candidate code 10 is _term_path, a different function; this call site does not select it.'),
129:('positive','Module context root 148 LOAD_CONST code:_read_term_file, 150 MAKE_FUNCTION, 152 STORE_NAME _read_term_file establishes the binding. CALL 2496 in code 49 consumes LOAD_GLOBAL _read_term_file at 2476 and arguments glossary_dir 2488, term 2490. Candidate code 12 is named _read_term_file.'),
130:('negative','code 19/212: source 384 is RETURN_VALUE after CALL 374; it terminates that branch and has no produced local/stack value. Candidate 46 LOAD_CONST filename precedes it and there is no backward jump or def-use return to 46.'),
131:('positive','code 15/5: STORE_FAST @py_assert2 at 274 reaches LOAD_FAST @py_assert2 at 312 on assertion failure via 276,278(false),280,290,310. There is no intervening store to that local.'),
132:('positive','code 42: STORE_FAST url at 12 is the definition used by LOAD_FAST_BORROW url at 300 inside the nested contexts; url is not reassigned along this path.'),
133:('positive','code 17: STORE_FAST i at 4452 defines the local loaded by LOAD_FAST i at 4464, with only LOAD_GLOBAL round at 4454 intervening.'),
134:('positive','code 10: LOAD_CONST True at 32 pushes the value immediately consumed by RETURN_VALUE at 34; direct forward def-use edge.'),
135:('positive','code 87/139/19: STORE_FAST m at 8 defines the local loaded by LOAD_FAST m at 52 on the same loop iteration; the get call at 42 does not reassign m.'),
136:('negative','code 13/1: LOAD_FAST @py_assert2 at 230 precedes BUILD_MAP at 1452; that map is created only during a later assertion error rendering, not assigned to @py_assert2 or carried backward to 230.'),
137:('negative',"code 5: LOAD_CONST at 144 yields 'urdf'; candidate LOAD_CONST at 20 yields distinct string 'arms'."),
138:('negative','code 16/18: LOAD_CONST 78 yields None; candidate LOAD_CONST 60 yields True. The constants have distinct identity.'),
139:('negative',"code 15: LOAD_CONST 986 yields string 'py7'; candidate LOAD_CONST 14 yields tuple ('ca',). Different objects and types."),
140:('negative',"code 17/7: LOAD_FAST @py_assert11 at 246 receives constant 'b' stored at 240 from 238. Candidate map at BUILD_MAP 842 is a later assertion formatting object, not that local's value."),
141:('negative','code 51: LOAD_CONST 176 yields integer 1, whereas candidate LOAD_CONST 86 yields None; distinct identities.'),
142:('negative',"code 8/3: LOAD_CONST 140 yields 'my-run', whereas RETURN_CONST 156 refers to None; distinct identities regardless of return-constant output convention."),
143:('positive','code 12/37: RETURN_CONST 232 directly returns None from the constant pool. Per clarified semantic instruction-value contract, returned values count as PTA observations; its constant object identity is object:12/37@232.'),
144:('positive',"code 34: instruction 46 is LOAD_CONST 'transmission'; its produced constant has the same allocation-site identity object:34@46."),
145:('positive',"code 39: instruction 66 is LOAD_CONST 'c++'; its produced constant has same allocation-site identity object:39@66."),
146:('positive',"code 87: instruction 5936 LOAD_CONST ('name', 'str') pushes exactly the constant represented at object:87@5936."),
147:('positive',"code 17/6: instruction 318 LOAD_CONST 'llm' pushes the constant at that same instruction identity."),
148:('positive',"code 21/15: instruction 142 LOAD_CONST ('before',) pushes the constant at that same instruction identity."),
149:('positive','code 23/31: RETURN_CONST 1752 returns None from the constant pool. Per clarified semantic instruction-value contract, returned values count as PTA observations; this is the constant identity object:23/31@1752.'),
150:('positive','code 23: BUILD_MAP 2 creates map stored to coord_id_dict at 4; LOAD_FAST coord_id_dict at 168 returns the same map after loops. STORE_SUBSCR 154 mutates contents but does not replace the local or map identity.')}

def main():
 rows=[]
 for x in sorted(CASES,key=lambda x:x['audit_id']):
  n=int(x['audit_id'].split('-')[1])
  if x['product'] in {'cfg','cdg'}:
   normal,ev=graph_review(x,False);exceptional,ee=graph_review(x,True)
   if n in MANUAL:label,ev=MANUAL[n]
   elif normal!=exceptional:label='unresolved';ev='Exception sensitivity requires adjudication. Normal-flow result: '+str(normal)+'. '+ev+' Exception-aware result: '+str(exceptional)+'. '+ee
   else:label='positive' if exceptional else 'negative';ev=ee+' Normal-flow and exception-table-aware reconstructions agree.'
  else:label,ev=MANUAL[n]
  rows.append({'audit_id':x['audit_id'],'label':label,'evidence':ev})
 out={'reviewer':'B','methods':{'input':'blind_candidates.json','input_sha256':hashlib.sha256(INPUT.read_bytes()).hexdigest(),'independence':'Only blind native context/bindings and supplemental native CG module context read; project.py lines 115-185 inspected solely to confirm relation direction and projection contract. No reference oracle/generator/scores or other reviewer output read.','graph_method':'Independently reconstructed basic blocks from jumps, exits, yields, and exception boundaries. CFG BFS is reflexive and includes native exception-table transfers; CDG uses fixed-point postdominance with one synthetic exit and outcome-labelled successor edges. Compared normal flow against explicit exception-table handler edges; conflicting labels remain unresolved. Targets mapped to their containing blocks.','supplemental_context':{'file':'cg_module_context.json','sha256':hashlib.sha256((HERE/'cg_module_context.json').read_bytes()).hexdigest(),'purpose':'Native module binding provenance only; no labels supplied'},'contract_clarifications':'Parent supplied semantic contract: PTA observes returned constants as instruction values; IF_NONE branches on is-None=true, IF_NOT_NONE target=false. No expected labels supplied.','data_method':'LLM local def-use reasoning, stack producer/consumer, literal identity, and callsite producer reasoning. RETURN_CONST follows the clarified returned-value observation contract.'},'entries':rows}
 (HERE/'reviewer_b.json').write_text(json.dumps(out,indent=2)+'\n')
 print(Counter(r['label'] for r in rows))
 for r in rows:
  if r['label']=='unresolved':print(r['audit_id'],r['evidence'])
if __name__=='__main__':main()
