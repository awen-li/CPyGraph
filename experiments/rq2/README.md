# RQ2: Version awareness

Build all five CPython variants using the [shared prerequisites](../README.md).
Then run the same PYGBench policies with each version-matched build:

```sh
python3 experiments/rq2/run.py \
  --build-root builds --cpython-root /path/to/cpython-venvs \
  --output experiments/results/rq2
```

The runner writes `cpython-VERSION/*-report.json`, policy observations and
resource measurements, `summary.json`, and `semantic-consistency.json`.
Consistency compares exact predictions only for queries with matching reference
labels across the selected versions. Run all five versions for the paper's RQ2
comparison; `--python-version` can restrict a diagnostic run.

`summary.json` includes adapter source-size and generated-table measurements.
The historical opcode-name comparison (numeric codes 0–255, adjacent-release
unions, and retained-name renumbering) is regenerated with:

```sh
python3 experiments/rq2/audit_version_changes.py \
  --cpython-root /path/to/cpython-venvs
```

That audit reads revision `cc8e9c0` and its retained RQ2 summary, and writes
review evidence under `experiments/audits/` and the version table in the separate
paper checkout. It is distinct from running the current analyzer.
`audit_running_example.py` checks the paper's cross-version example and its
captured-cell trace; use `--help` for its interpreter/build options.
