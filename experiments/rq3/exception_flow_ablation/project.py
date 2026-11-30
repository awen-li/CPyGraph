#!/usr/bin/env python3
"""Score paired raw runs with identical CFG semantic endpoint mappings."""
import argparse
import json
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / 'PYGBench/adapters'))
import cpygraph


class FixedCFGSelectors(cpygraph.CaseObservations):
    def __init__(self, raw, reference):
        super().__init__(raw)
        self.reference = reference

    def cfg_block_candidates(self, description):
        return self.reference.cfg_block_candidates(description)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--results', type=Path,
                        default=ROOT/'experiments/results/exception-flow-control')
    args = parser.parse_args()
    root = args.results.resolve()
    catalog = json.loads((ROOT/'PYGBench/groundtruths/oracle.json').read_text())
    cases = [c for c in catalog['cases'] if cpygraph.supported_case(c)]
    references = {}
    for case in cases:
        path = root/'none/artifacts/insensitive'/case['id']/'analysis.json'
        references[case['id']] = cpygraph.CaseObservations(json.loads(path.read_text()))
    for mode in ('none', 'exception-flow'):
        directory = root/mode
        metadata = json.loads((directory/'insensitive-observations.json').read_text())
        queries = []
        for case in cases:
            raw = json.loads((directory/'artifacts/insensitive'/case['id']/'analysis.json').read_text())
            view = FixedCFGSelectors(raw, references[case['id']])
            queries.extend(cpygraph.query_observations(case, raw, view))
        metadata['queries'] = queries
        output = directory/'fixed-mapping-observations.json'
        output.write_text(json.dumps(metadata, indent=2, sort_keys=True)+'\n')
        subprocess.run([sys.executable, str(ROOT/'PYGBench/groundtruths/score.py'),
                        '--observations', str(output), '--require-complete',
                        '--output', str(directory/'fixed-mapping-report.json')],check=True,
                       stdout=subprocess.DEVNULL)
    before=json.loads((root/'none/insensitive-report.json').read_text())
    after=json.loads((root/'none/fixed-mapping-report.json').read_text())
    assert before == after, 'Freezing mappings must not change the full baseline.'
    print('PASS: full baseline unchanged; both runs scored with full-graph semantic mappings.')


if __name__ == '__main__':
    main()
