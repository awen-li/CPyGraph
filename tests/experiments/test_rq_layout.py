#!/usr/bin/env python3
"""Check relocated entry points from outside the checkout without running studies."""
import subprocess
import sys
import tempfile
from pathlib import Path
import unittest
from unittest.mock import patch
import contextlib
import gzip
import importlib.util
import io
import json
from types import SimpleNamespace

ROOT = Path(__file__).resolve().parents[2]
ENTRY_POINTS = (
    'rq1/run.py',
    'rq1/jarvis_comparison/verify_defaults.py',
    'rq1/real_bytecode_accuracy/reproduce.py',
    'rq1/real_bytecode_accuracy/build_reference.py',
    'rq2/run.py',
    'rq2/audit_version_changes.py',
    'rq2/audit_running_example.py',
    'rq3/run_ablations.py',
    'rq3/run_sparse_sensitivity.py',
    'rq3/adapter_ablation/run.py',
    'rq3/adapter_ablation/analyze.py',
    'rq3/exception_flow_ablation/run.py',
    'rq3/exception_flow_ablation/project.py',
    'rq3/exception_flow_ablation/analyze.py',
    'rq4/run.py',
    'rq4/run_repeated_timing.py',
    'rq5/run.py',
    'rq5/audit_bundled_bytecode.py',
)


class ResearchQuestionLayoutTests(unittest.TestCase):
    def test_entry_points_are_relocatable(self):
        with tempfile.TemporaryDirectory() as cwd:
            for script in ENTRY_POINTS:
                with self.subTest(script=script):
                    result = subprocess.run(
                        [sys.executable, str(ROOT/'experiments'/script), '--help'],
                        cwd=cwd, capture_output=True, text=True, timeout=30)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assertIn('usage:', result.stdout)
            self.assertEqual(list(Path(cwd).iterdir()), [])

    def test_accuracy_runner_rejects_invalid_limits_without_writing(self):
        with tempfile.TemporaryDirectory() as cwd:
            output = Path(cwd)/'results'
            result = subprocess.run(
                [sys.executable, str(ROOT/'experiments/rq1/run.py'),
                 '--executable', sys.executable, '--output', str(output),
                 '--timeout-seconds', '0'], capture_output=True, text=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertFalse(output.exists())

    def test_native_runner_replays_archived_observations(self):
        script = ROOT/'experiments/rq1/real_bytecode_accuracy/reproduce.py'
        spec = importlib.util.spec_from_file_location('native_reproduction', script)
        runner = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(runner)
        artifact = ROOT/'benchmarks/real_bytecode_accuracy/artifact'
        cases = json.loads((artifact/'samples/manifest.json').read_text())['cases']
        archived = {str(artifact/case['input']):
                    artifact/'results/cases'/case['id']/'analysis.json.gz'
                    for case in cases}

        def replay(command, **kwargs):
            kwargs['stdout'].write(gzip.decompress(archived[command[4]].read_bytes()))
            return SimpleNamespace(exit_code=0, resources=SimpleNamespace(
                to_json=lambda: {'fixture_replay': True}))

        with tempfile.TemporaryDirectory() as temporary:
            build = Path(temporary)/'builds'
            for version in ('3.10', '3.11', '3.12', '3.13', '3.14'):
                binary = build/f'cpython-{version}'/'pygbench_case_analysis'
                binary.parent.mkdir(parents=True)
                binary.write_text('Fixture replay; not an analyzer binary.\n')
            output = Path(temporary)/'results'
            sys.path.insert(0, str(ROOT))
            with patch.object(sys, 'argv', [str(script), '--build-root', str(build),
                                           '--output', str(output)]), \
                 patch('experiments.resource_monitor.run_monitored', side_effect=replay), \
                 contextlib.redirect_stdout(io.StringIO()):
                runner.main()
            comparison = json.loads((output/'comparison.json').read_text())
            self.assertTrue(comparison['matches_recorded_counts'])
            self.assertEqual(comparison['differences'], {})
            self.assertEqual(len(list((output/'cases').glob('*/scores.json.gz'))), 30)
            summary = json.loads((output/'summary.json').read_text())
            expected = json.loads((artifact/'results/statistics.json').read_text())
            for product, metrics in summary['mean_sd'].items():
                for metric, values in metrics.items():
                    for field, value in values.items():
                        self.assertAlmostEqual(value, expected[product][metric][field])


if __name__ == '__main__':
    unittest.main()
