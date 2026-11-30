from pathlib import Path
import types, builtins, typing, math, sys, json, hashlib, dis
r=Path.cwd();o=r/'builds/jarvis-diagnosis/jarvis-tp-gap';p=r/'benchmarks/jarvis_comparison/artifact/inputs/bpytop/bpytop.py'
code=compile(p.read_bytes(),str(p),'exec');classes={c.co_name:c for c in code.co_consts if isinstance(c,types.CodeType)}
class Symbols(dict):
 def __missing__(self,key):return 'x'
symbols=Symbols();env={'__name__':'bpytop','__builtins__':builtins,'List':typing.List,'Dict':typing.Dict,'Union':typing.Union,'Color':type('Color',(),{}),'Symbol':types.SimpleNamespace(graph_down_small=symbols,graph_up_small=symbols,graph_down=symbols,graph_up=symbols),'ceil':math.ceil,'min_max':lambda v,lo,hi:max(lo,min(v,hi)),'sleep':lambda _:None,'randint':lambda lo,hi:50,'Term':types.SimpleNamespace(height=2),'Fx':types.SimpleNamespace(ub=''),'Mv':types.SimpleNamespace(to=lambda *a:'',d=lambda *a:'',l=lambda *a:''),'Draw':types.SimpleNamespace(buffer=lambda *a,**kw:None,out=lambda *a,**kw:None)}
for n in ['Graph','Init']:env[n]=builtins.__build_class__(types.FunctionType(classes[n],env),n)
Graph=env['Graph'];Init=env['Init'];Init.initbg_up=Graph(4,1,[],[25,50]);Init.initbg_down=Graph(4,1,[],[25,50]);names={}
def walk(c,prefix):
 names[c]=prefix
 for sub in c.co_consts:
  if isinstance(sub,types.CodeType):walk(sub,prefix+'.'+sub.co_name)
for n in ['Graph','Init']:walk(classes[n],'bpytop.'+n)
events=[]
def trace(frame,event,arg):
 if event=='call' and frame.f_back and frame.f_code in names and frame.f_back.f_code in names:events.append([names[frame.f_back.f_code],names[frame.f_code]])
sys.setprofile(trace)
try:Init.draw_bg(1)
finally:sys.setprofile(None)
