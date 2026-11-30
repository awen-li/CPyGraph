#!/usr/bin/env python3
"""Generate RQ1 PYGBench accuracy reports for default and complete sensitivity."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from PYGBench.groundtruths.evaluate import evaluate


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--executable', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--timeout-seconds', type=int, default=1800)
    parser.add_argument('--memory-gib', type=int, default=32)
    args = parser.parse_args()
    if args.timeout_seconds <= 0 or args.memory_gib <= 0:
        parser.error('resource limits must be positive')
    executable = args.executable.resolve()
    if not executable.is_file():
        parser.error(f'missing executable: {executable}')
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=False)
    result = evaluate(executable, output, args.timeout_seconds, args.memory_gib * 1024**3,
                      policies=('insensitive', 'complete'), retain_artifacts=True)
    (output / 'summary.json').write_text(json.dumps(result, indent=2, sort_keys=True) + '\n')
    print(f'Wrote RQ1 accuracy reports to {output}')


if __name__ == '__main__':
    main()
