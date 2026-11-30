# Fixed-structure exception-flow ablation

This study addresses TOSEM R3.C8. It compares the full analyzer with
`CPYGRAPH_ABLATION=exception-flow` under insensitive PTA on all 195 synchronous
PYGBench cases (1,692 candidate occurrences). Both configurations use CPython
3.10, the same source tree, roots, frozen reference labels, and candidate rules.
Each policy run has a 1,800-second limit and a 32-GiB memory limit.

The control constructs the full CFG from normalized exception regions and then
removes exceptional edges, including their handler-transfer metadata. It retains
all blocks, instruction mappings, branches, and fallthrough edges. The projection
uses the full run's semantic endpoint-to-block mapping for both configurations;
otherwise the existing selector heuristics can change mappings when exception
edges disappear. This mapping step does not inspect expected/negative labels.
The full baseline's scores must remain identical after fixing the mappings.

Run from the repository root with a matching CPython installation:

```sh
python3 experiments/rq3/exception_flow_ablation/run.py \
  --python-root builds/cpython-venvs/cpython-3.10 \
  --output experiments/results/exception-flow-control-reproduction
```

The runner refuses to overwrite prior results. It records source hashes, the
working-tree patch, build/evaluation commands, binary hashes, raw observations,
per-query reports, and resource logs. `project.py` fixes endpoint mappings, and
`analyze.py` checks every CFG's blocks and non-exception edges, verifies that
ablated CFG predictions are a subset of the full predictions, records candidate
transitions, and generates `summary.json` and `table-row.tex`.

The archived `experiments/results/exception-flow-control` run verifies 810 code
objects and removes 126 exceptional edges. CFG changes from TP=277, FP=16, FN=0
to TP=273, FP=15, FN=4. Whole-suite changes are FP=-1 and FN=+10 (CFG=4, CDG=4,
DDG=2). No new false positives occur. The initial reports without frozen semantic
mappings are retained for diagnosis; only `fixed-mapping-report.json` supplies
the revised manuscript results. Historical results in `experiments/results/ablations`
and the prior synchronous ablation reports remain unchanged.

A second execution through the packaged runner is archived in
`experiments/results/exception-flow-control-reproduction`; its complete
summary exactly matches the first run. It includes the final command log,
source and executable hashes, and per-candidate verification.
