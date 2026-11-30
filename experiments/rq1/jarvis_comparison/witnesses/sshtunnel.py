import sys,types,json,hashlib,importlib.util,logging,queue,socketserver
from pathlib import Path
root=Path.cwd();source=root/'benchmarks/jarvis_comparison/artifact/inputs/sshtunnel/sshtunnel.py'
out=root/'builds/jarvis-diagnosis/return-alias-refinement'
# The selected property bodies do not call Paramiko. Supply only its import
# name; do not simulate any transport/API effects.
sys.modules['paramiko']=types.ModuleType('paramiko')
spec=importlib.util.spec_from_file_location('sshtunnel',source);m=importlib.util.module_from_spec(spec);spec.loader.exec_module(m)
identities={};implicit={'<listcomp>','<genexpr>','<setcomp>','<dictcomp>'}
def walk(c,name,parent):
 q=name if c.co_name=='<module>' else name+'.'+c.co_name
 projected=parent if c.co_name in implicit else q
 identities[c]=(q,projected)
 for x in c.co_consts:
  if isinstance(x,types.CodeType):walk(x,q,projected)
walk(compile(source.read_text(),str(source),'exec'),'sshtunnel','sshtunnel')
edges=set();sites=[]
def trace(frame,event,arg):
 if event!='call' or frame.f_back is None:return
 a=identities.get(frame.f_back.f_code);b=identities.get(frame.f_code)
 if a and b and frame.f_code.co_name not in implicit:
  edges.add((a[1],b[0]));sites.append([a[1],b[0],frame.f_back.f_lineno])
class Handler(socketserver.BaseRequestHandler): remote_address=('example.invalid',22)
tcp=object.__new__(m._ForwardServer);tcp.server_address=('127.0.0.1',0);tcp.RequestHandlerClass=Handler
unix=object.__new__(m._StreamForwardServer);unix.server_address='/tmp/cpygraph-not-bound';unix.RequestHandlerClass=Handler
f=object.__new__(m.SSHTunnelForwarder);f.is_alive=True;f._transport=types.SimpleNamespace(is_active=lambda:True)
f._server_list=[tcp,unix];f.tunnel_is_up={tcp.local_address:True,unix.local_address:True}
sys.setprofile(trace)
results={}
for name in ['local_bind_addresses','local_bind_hosts','local_bind_ports','tunnel_bindings']:results[name]=getattr(f,name)
f._server_list=[tcp]
for name in ['local_bind_address','local_bind_host','local_bind_port']:results[name]=getattr(f,name)
# Controlled environment: no network, threads, transport activity or unlink.
class Socket:
 def settimeout(self,*a): pass
 def connect(self,*a): pass
 def close(self): pass
class Thread:
 def __init__(self,*a,**k): pass
 def start(self): pass
m.socket.socket=lambda *a,**k:Socket()
m.threading.Thread=Thread
m.os.unlink=lambda *a:None
f.logger=logging.getLogger('isolated-witness');f.logger.addHandler(logging.NullHandler())
f.skip_tunnel_checkup=False;f.daemon_forward_servers=True
f._transport=types.SimpleNamespace(is_active=lambda:True,close=lambda:None,stop_thread=lambda:None)
for srv in [tcp,unix]:
 srv.tunnel_ok=queue.Queue();srv.tunnel_ok.put(True)
 srv.shutdown=lambda:None;srv.server_close=lambda:None;srv.logger=f.logger
 f._check_tunnel(srv)
f._server_list=[tcp,unix];f.is_alive=True
f.stop()
f._server_list=[unix];f.is_alive=False;f._create_tunnels=lambda:None
unix.tunnel_ok.put(True)
f.start()
tcp.handle_error(types.SimpleNamespace(getsockname=lambda:('127.0.0.1',0)),None)
# Execute the original stream constructor but replace its external socket-server
# initialization; this establishes dispatch, not successful socket creation.
def server_init(self,address,handler,*a,**k):
 self.server_address=address;self.RequestHandlerClass=handler
m._StreamServer.__init__=server_init
f._threaded=False;f._server_list=[];f.tunnel_is_up={}
f._make_ssh_forward_server(('example.invalid',22),'/tmp/cpygraph-not-bound')
sys.setprofile(None)
f._server_list=[]
f.is_alive=False;f._transport.is_active=lambda:False
