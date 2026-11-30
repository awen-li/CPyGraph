"""Positive runtime witnesses only; absence is never used to label an edge false."""
import sys,types,json,hashlib
from pathlib import Path
ROOT=Path.cwd();source=ROOT/'benchmarks/jarvis_comparison/artifact/inputs/sqlparse';out=ROOT/'builds/jarvis-diagnosis/fp-audit'
identities={};implicit={'<listcomp>','<genexpr>','<setcomp>','<dictcomp>'}
for file in source.rglob('*.py'):
 module='.'.join(file.relative_to(source).with_suffix('').parts)
 if module.endswith('.__init__'):module=module[:-9]
 def walk(code,scope,parent):
  name=scope if code.co_name=='<module>' else scope+'.'+code.co_name
  projected=parent if code.co_name in implicit else name
  identities[(str(file),code.co_firstlineno,code.co_name)]=(name,projected)
  for c in code.co_consts:
   if isinstance(c,types.CodeType):walk(c,name,projected)
 walk(compile(file.read_text(),str(file),'exec'),module,module)
def identity(frame):
 if frame is None:return None
 return identities.get((frame.f_code.co_filename,frame.f_code.co_firstlineno,frame.f_code.co_name))
edges=set();sites=[]
def trace(frame,event,arg):
 if event!='call':return
 caller=identity(frame.f_back);target=identity(frame)
 if caller and target and frame.f_code.co_name not in implicit and frame.f_code.co_name!='<module>':
  edge=(caller[1],target[0]);edges.add(edge)
  sites.append({'caller':edge[0],'target':edge[1],'caller_file':frame.f_back.f_code.co_filename,'caller_line':frame.f_back.f_lineno})
sys.path.insert(0,str(source));sys.setprofile(trace)
import sqlparse
workloads=['SELECT 1','SELECT a, b FROM t WHERE a = 1','-- note\nSELECT (a + 2) FROM t ORDER BY a','SELECT CASE WHEN a > 1 THEN b ELSE c END FROM t','SELECT * FROM (SELECT a FROM t WHERE a=1) q','SELECT a[1], f(a,b), CAST(a AS text) FROM t WHERE b IN (1,2)']
for sql in workloads:
 sqlparse.parse(sql)
 sqlparse.format(sql,reindent=True,keyword_case='upper')
 sqlparse.format(sql,reindent_aligned=True,strip_comments=True,strip_whitespace=True)
sys.setprofile(None)
