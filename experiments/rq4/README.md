# RQ4: Efficiency

Materialize the frozen 2,500-package corpus using the
[package instructions](../../benchmarks/README.md), then build the CPython
matrix using the [shared prerequisites](../README.md).

```sh
python3 experiments/rq4/run.py \
  --build-root builds --cpython-root /path/to/cpython-venvs \
  --output experiments/results/rq4
```

The default runs CPyGraph once per package using the matching interpreter and
insensitive analysis. It measures the full PTA/CG/CFG/CDG/DDG pipeline, including
compilation and child processes. `--workers N` controls concurrency; the default
is one. `--dry-run` checks the campaign plan, and `--limit N` runs a smoke subset.

Outputs include `campaign.json`, `environment.json`, per-package `analysis.json`
and `run.json`, `runs.jsonl`, and `summary.json`/`summary.csv` with status and
resource distributions. In-process profiles in `analysis.json` provide phase
costs and graph sizes. Resume checks the manifest, source revision, and tool
hashes; `--retry-failures` retries failed invocations.

For one package, the same runner accepts `--tool`, `--input`, and `--output`:

```sh
python3 experiments/rq4/run.py --tool builds/cpython-3.10/tools/pygDDG \
  --input benchmarks/packages/PACKAGE/source \
  --output experiments/results/rq4-single
```

## Repeated timing study

`run_repeated_timing.py` selects three size strata per Python version from a
retained campaign and runs each selected package five times, serially:

```sh
python3 experiments/rq4/run_repeated_timing.py \
  --baseline-runs experiments/results/rq4/runs.jsonl \
  --build-root builds \
  --output experiments/results/rq4-repeated
```

Use the same source revision and build configuration as the input campaign.
The public runner records the current revision and validates the selected
builds against it. It retains selection, per-run measurements, semantic-equality
checks, and summary statistics. These new timings do not replace the paper's
archived measurements.
