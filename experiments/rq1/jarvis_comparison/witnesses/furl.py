"""Positive runtime witnesses only; absence is never used to label an edge false."""
import sys,types,json,hashlib
from pathlib import Path
ROOT=Path.cwd();source=ROOT/'benchmarks/jarvis_comparison/artifact/inputs/furl';out=ROOT/'builds/jarvis-diagnosis/precision-configuration-check'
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
import furl
workloads=['construct URL', 'string/repr/properties', 'set/remove components', 'query/path updates']
f=furl.furl('https://example.com/a/b?x=1#part')
str(f); repr(f); str(f.path); repr(f.path); str(f.query); repr(f.query); str(f.fragment); repr(f.fragment)
f.set(host='example.org', scheme='http', port=8080)
f.query.add({'y':'2'}); f.query.set({'z':'3'}); f.query.remove('z'); f.query.asdict()
f.path.add('c'); f.path.remove('c'); bool(f.path); bool(f.query)
f.remove(fragment=True, query=True)
additional = [
    lambda: f.path == furl.Path('/a'),
    lambda: f.path != furl.Path('/b'),
    lambda: f.query == furl.Query('a=1'),
    lambda: f.query != furl.Query('b=2'),
    lambda: f.fragment == furl.Fragment('part'),
    lambda: f.fragment != furl.Fragment('other'),
    lambda: f == furl.furl('http://example.org'),
    lambda: f != furl.furl('https://example.org'),
    lambda: f.set(origin='https://example.net:443'),
    lambda: f.remove(port=True, username=True, password=True),
    lambda: f.fragment.set(path='other', args={'a':'1'}),
    lambda: [getattr(f, name) for name in ('args','pathstr','querystr','fragmentstr','origin','url','netloc')],
    lambda: setattr(f, 'url', 'https://example.org/path?a=1'),
    lambda: setattr(f, 'origin', 'http://example.net'),
    lambda: setattr(f, 'fragment', 'new'),
]
import importlib
furl_module=importlib.import_module('furl.furl')
additional += [
    lambda: furl.Fragment().set(separator=False),
    lambda: furl.Path('/a').load(furl.Path('/b')),
    lambda: furl.Query()._items(furl.Query()),
    lambda: furl_module.QueryCompositionInterface(),
    lambda: furl_module.FragmentCompositionInterface(),
]
errors=[]
for number, action in enumerate(additional):
    try: action()
    except Exception as error: errors.append({'workload':number,'error':str(error)})
workloads += ['additional comparisons, property reads/writes, and component updates']
sys.setprofile(None)
