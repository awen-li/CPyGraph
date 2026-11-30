"""Checks for the tool-independent identity projection and its boundaries."""
import json
from pathlib import Path
import tempfile
import unittest
from identities import SourceDomain

class ProjectionTests(unittest.TestCase):
    def test_aliases_inheritance_and_scope(self):
        with tempfile.TemporaryDirectory() as tmp:
            root=Path(tmp)
            (root/'m.py').write_text('class Base:\n def f(self): pass\nclass Child(Base): pass\ndef run(): pass\n')
            (root/'n.py').write_text('from m import Child as Alias\ndef run(): pass\n')
            d=SourceDomain(root,{})
            self.assertEqual(d.canonical('m.Child.f'),('m.Base.f','included'))
            self.assertEqual(d.canonical('n.Alias.f'),('m.Base.f','included'))
            self.assertEqual(d.canonical('m',True),('m','included'))
            self.assertEqual(d.canonical('m'),(None,'module_import_target'))
            self.assertEqual(d.canonical('m.Child'),(None,'class_body'))
            self.assertEqual(d.canonical('m.<lambda1>'),(None,'anonymous_or_implicit_function'))
            self.assertEqual(d.canonical('m.unknown'),(None,'unmapped_application_identity'))
            self.assertEqual(d.canonical('external.f'),(None,'external_or_builtin'))
    def test_import_with_same_name_as_submodule_terminates(self):
        with tempfile.TemporaryDirectory() as tmp:
            root=Path(tmp);(root/'p').mkdir()
            (root/'p/__init__.py').write_text('from p.p import p\n')
            (root/'p/p.py').write_text('class p:\n def f(self): pass\n')
            d=SourceDomain(root,{})
            self.assertEqual(d.canonical('p.p.p.f'),('p.p.p.f','included'))
            self.assertEqual(d.canonical('p.p.missing'),(None,'unmapped_application_identity'))
    def test_corrections_require_source_evidence(self):
        with tempfile.TemporaryDirectory() as tmp:
            root=Path(tmp);(root/'m.py').write_text('def f(): pass\n')
            c={'m.f,':{'canonical':'m.f','evidence_file':'m.py','evidence_line':1}}
            d=SourceDomain(root,c)
            self.assertEqual(d.canonical('m.f,'),('m.f','included'))
            c['m.f,']['evidence_line']=2
            with self.assertRaises(AssertionError):SourceDomain(root,c)

if __name__=='__main__':unittest.main()
