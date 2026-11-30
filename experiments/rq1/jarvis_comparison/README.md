# Matched JARVIS comparison (R3.C2)

The six-application comparison reported in the paper is in
[`default_comparison`](../../../benchmarks/jarvis_comparison/default_comparison).
The applications are bpytop, sshtunnel, sqlparse, furl, rich-cli, and
TextRank4ZH. Both tools run under CPython 3.10.21 on identical application
sources, roots, and default analysis configurations. CPyGraph uses its public
call-graph API with insensitive analysis and concrete-alternative bound 32;
no external bytecode-summary catalogue is supplied. JARVIS runs unmodified
with explicit `--entry_point` arguments, without `--precision` or `--decy`.
Both tools use the same module and named synchronous-function roots,
identity mapping, and 1,073-edge reference described below.

Each tool runs five times per application, serially, with alternating order,
a 1,800-second timeout and a 32-GiB memory limit. All 60 recorded runs complete.
After projection to the scored relation, each tool produces the same call-edge
set in all five repetitions. Process-tree elapsed time includes startup,
analysis, and output; for CPyGraph, it also includes source compilation.
CPyGraph's measured entry point constructs CG and its PTA/CFG prerequisites;
CDG and DDG are not constructed.

Aggregate TP/FP/FN are 970/128/103 for CPyGraph and 658/2/415 for JARVIS:
88.34% precision / 90.40% recall and 99.70% / 61.32%, respectively. Per-project
counts, five timing observations, medians, and sample standard deviations are
in [`summary.json`](../../../benchmarks/jarvis_comparison/default_comparison/summary.json).
Aggregate precision and recall pool TP, FP, and FN across the six applications;
runtime statistics remain per application. Concrete edges are scored without
summary expansion.

## Reference and scope

The scored relation connects application modules or named synchronous
functions to named synchronous functions in the application. Source import
aliases and statically resolvable inherited methods are mapped to their
declarations. The same mapping applies to both tools and the published
reference. Module/import
targets, class bodies, anonymous functions, external targets and ambiguous
identities are excluded. Comprehension callers are folded to their enclosing
function. Two source-supported spelling corrections apply uniformly.

The reference starts from 976 projected published EA edges and incorporates
103 additions and six removals supported by recorded evidence, yielding 1,073
edges. The original references and every adjustment are retained. Runtime
absence is never sufficient evidence for a negative label. Of the inherited
positive labels, 566 have not been independently revalidated. These are not
fully independently certified ground-truth results; precision and recall
measure agreement with this documented reference. The previous bundled-bytecode
study's author review does not apply to these labels.

## Reproduction

Use a matching CPython 3.10.21 installation. These commands use the public
setup scripts' default interpreter directory, `builds/cpython-venvs/`.
Adapt that directory if your installation is elsewhere.

```sh
git clone https://github.com/pythonJaRvis/pythonJaRvis.github.io.git builds/baselines/jarvis-upstream
git -C builds/baselines/jarvis-upstream checkout 8871b86494a1aec0095686ffa543994a7361af88
builds/cpython-venvs/cpython-3.10/bin/python -m venv builds/baselines/jarvis-python310
builds/baselines/jarvis-python310/bin/python -m pip install setuptools==80.9.0
cmake -S . -B builds/jarvis-default \
  -DPython3_EXECUTABLE=builds/cpython-venvs/cpython-3.10/bin/python \
  -DPython3_ROOT_DIR=builds/cpython-venvs/cpython-3.10 \
  -DBUILD_TESTING=OFF -DCPYGRAPH_BUILD_TOOLS=ON -DCPYGRAPH_ABLATION=none
cmake --build builds/jarvis-default --parallel 4
c++ -std=c++17 -I cpygraph -I tools experiments/rq1/jarvis_comparison/cg_driver.cpp \
  -L builds/jarvis-default -Wl,-rpath,"$PWD/builds/jarvis-default" -lcpygraph \
  -L builds/cpython-venvs/cpython-3.10/lib \
  -Wl,-rpath,"$PWD/builds/cpython-venvs/cpython-3.10/lib" -lpython3.10 -lpthread \
  -o builds/jarvis-default/matched_cg
builds/baselines/jarvis-python310/bin/python experiments/rq1/jarvis_comparison/verify_defaults.py \
  --driver builds/jarvis-default/matched_cg \
  --python builds/baselines/jarvis-python310/bin/python \
  --jarvis builds/baselines/jarvis-upstream/Jarvis/tool/Jarvis/jarvis_cli.py \
  --output experiments/results/jarvis-default-reproduction
python3 experiments/rq1/jarvis_comparison/test_identities.py
```

The runner refuses to overwrite an existing output directory. It uses only
preserved inputs and references, without the diagnostic build directories.
JARVIS is unmodified. Its environment needs `pkg_resources` supplied by the
pinned setuptools version.

## Earlier evidence

`artifact/` preserves the earlier insensitive-CPyGraph / flow-sensitive-JARVIS
study and the original inputs. Its timings and scores describe an earlier
implementation and are not current results. `corrected_reference/` preserves
the subsequent flow-enabled confirmation and reference adjustments.
`rescore_adjudicated.py` is the historical rescore driver and uses archived
local diagnostic paths; use `verify_defaults.py` for current reproduction.
Neither archive is overwritten by the default-setting experiment.
