# RQ5: Bundled-bytecode applicability

Use the frozen corpus from [benchmarks/](../../benchmarks/README.md) and all five
version-matched builds described in the [shared prerequisites](../README.md).

```sh
python3 experiments/rq5/run.py \
  --package-root benchmarks/packages --build-root builds \
  --cpython-root /path/to/cpython-venvs \
  --output experiments/results/rq5 --workers 4
```

The runner inventories bundled `.pyc` files, classifies native magic headers,
and passes each supported file directly to the matching `pygDDG` executable.
It never substitutes adjacent source. Outputs include the inventory, per-file
analysis and resource records, and `summary.json` with runtime-family counts,
product completion, recovered code objects, and time/memory distributions.
Every file is analyzed independently; package-wide dependency context is not
part of this experiment.

Audit adjacent-source presence, runtime-compatible package groups, and one
median-size file per supported version using independent `marshal` traversal:

```sh
python3 experiments/rq5/audit_bundled_bytecode.py \
  --input experiments/results/rq5 \
  --cpython-root /path/to/cpython-venvs \
  --output experiments/results/rq5-audit
```

The audit writes separate evidence and summary files. It does not change the
analyzer results or infer graph accuracy from code-object counts. RQ1's sampled
native-bytecode accuracy study is in [rq1/](../rq1/README.md).
