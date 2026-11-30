# Experiments by research question

Run commands from the repository root. Each research question has its own
script directory and reproduction instructions:

| Question | Directory | Results generated |
|---|---|---|
| RQ1: Accuracy | [rq1/](rq1/README.md) | PYGBench component scores and concrete/summary contributions, real-bytecode accuracy, PyCG case scores, and JARVIS comparison |
| RQ2: Version awareness | [rq2/](rq2/README.md) | Per-version accuracy, exact prediction agreement, and adapter measurements |
| RQ3: Design contributions | [rq3/](rq3/README.md) | Sensitivity results, repeated sparse-policy measurements, field/exception/DDG ablations, and version-adapter controls |
| RQ4: Efficiency | [rq4/](rq4/README.md) | Full-corpus time/memory measurements and repeated timing checks |
| RQ5: Bundled-bytecode applicability | [rq5/](rq5/README.md) | Native-file inventory, completion and cost, source-presence audit, and independent code-object checks |

`resource_monitor.py` is shared execution infrastructure. Historical review
records remain in [audits/](audits/README.md). Recorded results stay in their
existing `experiments/results/` and `benchmarks/` locations; moving a script
neither reruns an experiment nor changes its recorded provenance.

## Prerequisites

Use Python 3.10 or later for the orchestration scripts. Native analysis needs
matching CPython development installations for versions 3.10–3.14. See
[scripts/setup_cpython_venvs.sh](../scripts/setup_cpython_venvs.sh) and
[the package-corpus instructions](../benchmarks/README.md).

Build the version matrix in a clean checkout:

```sh
./scripts/build_cpython_matrix.sh --env-root /path/to/cpython-venvs --build-root builds
```

The build script runs unit tests and records revision, interpreter, and binary
identities in `cpygraph-build.json`. Corpus and cross-version runners reject
stale or mismatched builds. The JARVIS comparison specifically uses CPython
3.10.21; its isolated environment and driver build are documented under RQ1.

Use fresh output directories for new experiments. Published measurements were
made with the revisions and binaries recorded in their manifests. A run of the
current checkout is a new measurement; it does not replace the paper's results.
To reproduce a frozen study exactly, use its recorded checkout and configuration.
The archive's strict source checks and original reproduction scripts remain intact.

## Measurement boundary

Measured analyzer invocations retain commands, status, and process-tree wall
time, CPU time, and peak RSS in `run.json` (or policy-specific resource JSON for
PYGBench). The shared process-tree sampling interval is 10 ms. Source compilation
and other analyzer child processes are included. RQ1's JARVIS comparison builds
CG and its PTA/CFG prerequisites; RQ4 and RQ5 construct all five products.

The study READMEs state output filenames, prerequisites, and which steps use
archived evidence. Source and reference generation never grants manual-review
approval to newly generated labels.
