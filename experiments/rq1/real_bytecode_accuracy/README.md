# Real-bytecode accuracy tools

The [reviewed artifact](../../../benchmarks/real_bytecode_accuracy/artifact/README.md)
is the authoritative source for the 30 native inputs, reference facts and
results. Two authors completed reference review and reached agreement.

Only the core preparation, analysis and reporting tools are retained here:

| Tool | Purpose |
|---|---|
| `prepare.py` | Reproduce the three disjoint ten-file samples from the frozen corpus inventory. |
| `decode.py` | Decode native bytecode with the matching CPython runtime, without executing package code. |
| `build_reference.py` | Reconstruct reference queries from native disassembly and the reviewed supplemental facts. |
| `expanded_reference.py` | Reference rules for normal CFG/CDG block pairs and local flow. |
| `project.py` | Project native observations onto the fixed candidate domains without consulting labels. |
| `reproduce.py` | Evaluate the frozen native inputs with current builds and record differences from the archived scores. |
| `test_pipeline.py` | Check the reference rules, native exporter and projection. |
| `render_paper_results.py` | Generate manuscript tables from the artifact's final per-sample counts. |
| `prepare_random_audit.py` | Select the 150-candidate population audit and export native evidence with pending author-review fields. |
| `consolidate_random_audit.py` | Compare independent review decisions and prepare the evidence sheet without marking author approval. |

The artifact's `scripts/verify.py` independently checks its hashes and scores.
Its `scripts/reproduce.py` requires the exact historical source checkout and
script paths recorded in the artifact. Use this directory's `reproduce.py` for
a new run with the reorganized checkout; it retains current provenance and
compares counts without changing the reference or archived results.

From the repository root:

```sh
python3 benchmarks/real_bytecode_accuracy/artifact/scripts/verify.py
python3 experiments/rq1/real_bytecode_accuracy/reproduce.py \
  --build-root builds --output /tmp/real-bytecode-rerun
python3 experiments/rq1/real_bytecode_accuracy/build_reference.py \
  --output /tmp/real-bytecode-reference
python3 experiments/rq1/real_bytecode_accuracy/test_pipeline.py --cpython-root /path/to/cpython-venvs
python3 experiments/rq1/real_bytecode_accuracy/render_paper_results.py
```

Reference reconstruction writes a fresh, unreviewed generation; it never
replaces or automatically grants author approval to the retained reviewed
reference. All scored labels can be compared with the packaged oracle.

To reproduce selection, materialize the original frozen corpus using the
[package instructions](../../../benchmarks/README.md), and provide matching
CPython installations named `cpython-VERSION/bin/python`:

```sh
python3 experiments/rq1/real_bytecode_accuracy/prepare.py \
  --cpython-root /path/to/cpython-venvs --output /tmp/real-bytecode-selection
```

The original selection seed and input hashes are preserved. Reproduction of
accuracy runs uses the 30 packaged inputs and does not need the full corpus.

The additional [population audit](../../../benchmarks/real_bytecode_accuracy/random_audit/README.txt)
keeps its review records separate from the frozen artifact. Two independent
LLM-assisted reviews now agree on all 150 candidates and propose no reference
corrections. The [evidence sheet](../../../benchmarks/real_bytecode_accuracy/random_audit/adjudicated_review.html)
contains both reviews and their reconciliation. Both authors confirmed the
additional manual review on 2026-11-29. The 150 random candidate occurrences
and 31 targeted semantic facts total 181 reviewed items. No reference labels
or reported accuracy changed. The publication artifact includes the audit at
`reference/random_audit/`.
