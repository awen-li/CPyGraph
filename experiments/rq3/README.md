# RQ3: Design contributions

## Sensitivity and field/exception/DDG controls

Build and evaluate the controlled variants under CPython 3.10:

```sh
CPYGRAPH_CPYTHON_ROOT=/path/to/cpython-venvs \
  CPYGRAPH_ABLATION_BUILD_ROOT=builds/ablations \
  ./scripts/build_ablation_matrix.sh
python3 experiments/rq3/run_ablations.py \
  --build-root builds/ablations --output experiments/results/rq3/ablations
```

Each variant retains policy reports, observations, resources, and raw native
analysis outputs. The combined `summary.json` reports changes relative to the
full analyzer. Exception-flow scoring uses the full run's endpoint-to-block
mapping in both variants. The full variant also supplies the sensitivity-policy
comparison. `--allow-unsound` is applied internally to ablated variants only.

Generate the per-product field-ablation breakdown from those observations:

```sh
python3 experiments/rq3/audit_field_ablation.py \
  --archive experiments/results/rq3/ablations \
  --output experiments/results/rq3/field-breakdown
```

Repeat the sparse function-selection policy five times:

```sh
python3 experiments/rq3/run_sparse_sensitivity.py \
  --executable builds/cpython-3.10/pygbench_case_analysis \
  --output experiments/results/rq3/sparse-repeated
```

The frozen selection is in `configurations/sparse-entry.json`. Outputs include
`manifest.json`, per-repetition policy reports, and `summary.json`.

## Structural and version-adapter checks

The [exception-flow runner](exception_flow_ablation/README.md) builds the paired
variants, checks identical blocks and non-exception edges, and generates a
verified summary and table row.

The [adapter-control runner](adapter_ablation/README.md) evaluates call-layout
roles under CPython 3.11–3.14 and closure-attribute flags under 3.13–3.14. Run
one paired study per release, then aggregate:

```sh
for version in 3.11 3.12 3.13 3.14; do
  python3 experiments/rq3/adapter_ablation/run.py --version "$version" \
    --python-root "/path/to/cpython-venvs/cpython-$version" \
    --output "experiments/results/rq3/adapters/$version"
done
python3 experiments/rq3/adapter_ablation/analyze.py \
  --results experiments/results/rq3/adapters
```

The summaries and tables record both changed and unchanged scores. References
and candidate domains remain fixed within each paired comparison.
