# RQ1: Accuracy

This directory covers the three parts of Section 5.2: PYGBench, real native
bytecode, and independent call-graph comparisons. Use fresh output directories.

## PYGBench

With a CPython 3.10 build:

```sh
python3 experiments/rq1/run.py \
  --executable builds/cpython-3.10/pygbench_case_analysis \
  --output experiments/results/rq1/pygbench
```

This runs insensitive and complete sensitivity. `summary.json` contains the
aggregate and component scores. Each `*-report.json` also contains per-query
TP/FP/FN/TN and the disjoint concrete/summary-admitted contributions; raw
observations, resources, and native analysis outputs are retained alongside it.
The same query labels and scorer are used by RQ2 and RQ3.

`audit_scoring.py` is the historical R1.C1 replay against revision `cc8e9c0`.
It requires the archived RQ3 observations and a paper checkout and regenerates
review evidence and a manuscript table. It is not needed for a fresh accuracy run.

## Real-world bytecode

The packaged reference, native inputs, manual-review provenance, and recorded
scores are verified without an analyzer rerun:

```sh
python3 benchmarks/real_bytecode_accuracy/artifact/scripts/verify.py
```

To evaluate those inputs with the current checkout's version-matched builds:

```sh
python3 experiments/rq1/real_bytecode_accuracy/reproduce.py \
  --build-root builds --output experiments/results/rq1/real-bytecode
```

This writes per-case observations and scores, pooled/per-sample counts in
`counts.json`, per-sample accuracy and mean/sample-SD in `summary.json`, and
differences from the recorded study in `comparison.json`.
It records current source and binary hashes and never changes the packaged
reference. It preserves the native study's per-file 300-second/16-GiB limits.
The frozen artifact's own `scripts/reproduce.py` remains available for an exact
rerun from its original source checkout; its source-hash checks are intentional.
See [real_bytecode_accuracy/](real_bytecode_accuracy/README.md) for sampling,
reference construction, review, and table generation.

## External call-graph comparisons

For CPyGraph on PyCG's published 112-case benchmark:

```sh
./baselines/pycg_micro/setup.sh
python3 baselines/pycg_micro/run.py \
  --tool builds/cpython-3.10/tools/pygCG \
  --output experiments/results/rq1/pycg.json
```

This generates CPyGraph's per-case edge differences and complete/sound counts.
The paper's PyCG row is the **published aggregate**, not a PyCG rerun.

Follow [jarvis_comparison/](jarvis_comparison/README.md) to build the measured
CG driver and run `verify_defaults.py` on all six applications, five repetitions
per tool. It generates per-edge scores, resource records, input/output hashes,
and `summary.json` with per-application and pooled accuracy and per-application
timing statistics. The paper's retained comparison is
[`default_comparison/`](../../benchmarks/jarvis_comparison/default_comparison/).
