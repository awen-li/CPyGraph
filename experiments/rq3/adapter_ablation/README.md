# Version-adapter ablations

This paired study addresses R3.C10 using all 195 synchronous PYGBench cases,
with the existing oracle, candidate projection, roots and insensitive policy.
The controls are selected before observing scores. All five products are scored;
PTA and CG are the primary endpoints. No reference labels are changed. Each
variant has a 1,800-second evaluation limit and 32-GiB memory limit. Semantic
results are deterministic; no runtime comparison is claimed.

* **Call layout (3.11–3.14):** the adapter marks the two call-protocol inputs as
  having unspecified roles. The shared transfer retains both as possible callees
  but does not select an implicit receiver argument. It consumes both inputs,
  preserving stack depth. Explicit arguments, decoding and CFG are unchanged.
  This is coarsening of operand roles, not removal of instruction decoding.
* **Closure attribute (3.13–3.14):** the adapter clears the closure bit in the
  normalized `SET_FUNCTION_ATTRIBUTE` operand and attribute flags. The instruction
  still consumes the attribute and function, returns the function, and stores
  generic function attributes. The existing shared analysis also registers
  captured cells from code-object metadata. That independent path is preserved;
  this control must not be described as disabling all closure attachment.

The same shared solver is compiled for both variants; only adapter compile-time
switches select altered records. Audits compare instruction identities, stack
counts, CFG blocks/edges, and candidate transitions for each paired run. Full
analysis recall is checked separately from ablated recall. A zero effect is
reported as such, rather than modifying the solver to obtain a desired loss.

Run once for each version (substitute the version in all three paths):

```sh
python3 experiments/rq3/adapter_ablation/run.py --version 3.11 \
  --python-root builds/cpython-venvs/cpython-3.11 \
  --output experiments/results/adapter-ablation/3.11
```

The runner rejects nonempty output directories. It records source and interpreter
hashes, source patch, commands, executable hashes, raw observations, per-candidate
reports and resource logs. After all versions finish, run:

```sh
python3 experiments/rq3/adapter_ablation/analyze.py \
  --results experiments/results/adapter-ablation
```

## Measured results

The archived study is `experiments/results/adapter-ablation`. Full analysis has
100% recall for every product on every tested version. The call-layout control
loses six CG candidates per release, with CG recall 96.61% on 3.11 and 96.55% on
3.12–3.14. It also loses one DDG candidate on 3.11. PTA, CFG and CDG scores and
all FP counts stay unchanged. Clearing the closure attribute changes no scored
candidates. It changes 14 instruction records per release while leaving the
independent captured-cell registration active.

Each pair contains 195 cases and 1,692 candidates. The existing version-specific
labels yield 999 positives on 3.11 and 995 on 3.12–3.14; comparisons are paired
within a version. The audit checks 810, 807, 807 and 808 code objects respectively
and 431, 425, 425 and 433 changed call records. It checks equality of all emitted
CFGs, instruction identities and stack effects, recomputes scores from query
results, and retains each changed record and candidate transition. `table.tex`
is the compact manuscript table; `table-rows.tex` retains ungrouped PTA/CG rows.
