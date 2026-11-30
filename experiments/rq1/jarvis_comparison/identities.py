"""Source-derived named-function identity projection, independent of predictions."""
import ast
from pathlib import Path

class SourceDomain:
    def __init__(self,root,corrections):
        self.root=Path(root)
        self.symbols={}
        self.aliases={}
        self.classes={}
        self.corrections=corrections
        for file in sorted(self.root.rglob('*.py')):
            parts=list(file.relative_to(self.root).with_suffix('').parts)
            is_package=parts[-1]=='__init__'
            if is_package:parts.pop()
            module='.'.join(parts)
            self.symbols[module]={'kind':'module','file':str(file.relative_to(self.root)),'line':1}
            self._visit(ast.parse(file.read_text()),[module],file,module,is_package)
        self.top_modules={n.split('.')[0] for n,s in self.symbols.items() if s['kind']=='module'}
        for raw,correction in corrections.items():
            target=correction['canonical']
            assert target in self.symbols and self.symbols[target]['kind']=='function'
            assert correction['evidence_file']==self.symbols[target]['file']
            assert correction['evidence_line']==self.symbols[target]['line']

    def _visit(self,node,scope,file,module,is_package):
        if isinstance(node,(ast.FunctionDef,ast.AsyncFunctionDef,ast.ClassDef)):
            kind='class' if isinstance(node,ast.ClassDef) else 'async' if isinstance(node,ast.AsyncFunctionDef) else 'function'
            name='.'.join(scope+[node.name])
            self.symbols[name]={'kind':kind,'file':str(file.relative_to(self.root)),'line':node.lineno}
            if kind=='class':self.classes[name]={'scope':'.'.join(scope),'bases':[ast.unparse(b) for b in node.bases]}
            # Defaults and decorators belong to the enclosing scope; anonymous
            # functions are outside the named-function comparison in either case.
            for child in node.body:self._visit(child,scope+[node.name],file,module,is_package)
            return
        if isinstance(node,ast.Import):
            for alias in node.names:
                self.aliases['.'.join(scope+[alias.asname or alias.name.split('.')[0]])]=alias.name if alias.asname else alias.name.split('.')[0]
        if isinstance(node,ast.ImportFrom):
            if node.level:
                package=module.split('.') if is_package else module.split('.')[:-1]
                remove=node.level-1
                if remove:package=package[:-remove]
                base='.'.join(package+([node.module] if node.module else []))
            else:base=node.module or ''
            for alias in node.names:
                if alias.name!='*':self.aliases['.'.join(scope+[alias.asname or alias.name])]='.'.join(x for x in [base,alias.name] if x)
        for child in ast.iter_child_nodes(node):self._visit(child,scope,file,module,is_package)

    def expand(self,name):
        seen=set()
        while name not in seen:
            seen.add(name)
            parts=name.split('.')
            changed=False
            for count in range(len(parts),0,-1):
                prefix='.'.join(parts[:count])
                if (prefix in self.aliases and self.aliases[prefix]!=prefix
                        and not self.aliases[prefix].startswith(prefix+'.')
                        and not (prefix in self.symbols and self.symbols[prefix]['kind']=='module')):
                    name='.'.join([self.aliases[prefix],*parts[count:]])
                    changed=True
                    break
            if not changed:break
        return name

    def base_name(self,scope,expression):
        if expression=='object':return 'object'
        candidates=[]
        parts=scope.split('.')
        for count in range(len(parts),0,-1):candidates.append('.'.join(parts[:count])+'.'+expression)
        candidates.append(expression)
        for candidate in candidates:
            resolved=self.expand(candidate)
            if resolved in self.classes:return resolved
        return None

    def mro(self,name,visiting=()):
        if name=='object':return ['object']
        if name in visiting:return None
        spec=self.classes[name]
        bases=[self.base_name(spec['scope'],b) for b in spec['bases']]
        if any(b is None for b in bases):return None
        if not bases:bases=['object']
        sequences=[self.mro(b,visiting+(name,)) for b in bases]
        if any(s is None for s in sequences):return None
        sequences=[list(s) for s in sequences]+[list(bases)]
        result=[name]
        while any(sequences):
            sequences=[s for s in sequences if s]
            candidate=next((s[0] for s in sequences if all(s[0] not in t[1:] for t in sequences)),None)
            if candidate is None:return None
            result.append(candidate)
            for seq in sequences:
                if seq and seq[0]==candidate:seq.pop(0)
        return result

    def canonical(self,raw,caller=False):
        name=self.corrections.get(raw,{}).get('canonical',raw)
        name=name.replace('.<locals>.','.')
        if '<lambda' in name or '<listcomp' in name or '<genexpr' in name or '<dictcomp' in name or '<setcomp' in name:
            return None,'anonymous_or_implicit_function'
        if name not in self.symbols:name=self.expand(name)
        if name not in self.symbols:
            owner,_,member=name.rpartition('.')
            if owner in self.classes:
                order=self.mro(owner)
                if order:
                    for base in order[1:]:
                        target=base+'.'+member
                        if target in self.symbols:
                            name=target
                            break
        symbol=self.symbols.get(name)
        if symbol:
            if symbol['kind']=='function' or (caller and symbol['kind']=='module'):return name,'included'
            return None,('module_import_target' if symbol['kind']=='module' else 'class_body' if symbol['kind']=='class' else 'asynchronous_function')
        if name.split('.')[0] not in self.top_modules:return None,'external_or_builtin'
        return None,'unmapped_application_identity'

    def project(self,edges):
        result=set();audit=[]
        for caller,callee in sorted(set(edges)):
            a,ar=self.canonical(caller,True)
            b,br=self.canonical(callee,False)
            if a is not None and b is not None:result.add((a,b))
            audit.append({'raw':[caller,callee],'canonical':[a,b] if a is not None and b is not None else None,
                          'caller_reason':ar,'callee_reason':br})
        return result,audit
