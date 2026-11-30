# Matched JARVIS comparison

The current six-application comparison for R3.C2 is in `default_comparison/`,
with default sensitivity for both tools. `artifact/` retains the earlier
comparison and the unchanged source inputs; its results are historical.
See [protocol and reproduction](../../experiments/rq1/jarvis_comparison/README.md).

- `artifact/protocol.json`: frozen CPython 3.10.21 protocol, default argument 32, and 1,800-second/32-GiB limits.
- `artifact/manifest.json`: pinned sources, roots, commands, software hashes, and all 60 runs.
- `artifact/inputs/`: exact application sources and explicit roots; upstream project licenses are included.
- `artifact/references/`: original published reference graphs and initial projection records.
- `artifact/runs/`: raw graphs, logs, status, and process-tree resource measurements.
- `artifact/normalized/`: projected references and predictions, TP/FP/FN, and every excluded edge.
- `artifact/summary.json`: per-application counts and five-run timing statistics.
- `artifact/reference_observations.json`: source observations about reference omissions, kept separate from unchanged scoring labels.
- `artifact/source.patch`: implementation changes relative to the recorded CPyGraph commit.
- `artifact/aggregation-manifest.json`: aggregation input hashes.

Inputs and reference graphs originate from the JARVIS artifact at commit
`8871b86494a1aec0095686ffa543994a7361af88`. Scores refer to the common
application call relation, not the entire graph including dependencies.

`reference_validation/` and `reference_adjudication/` retain evidence and label decisions.
`corrected_reference/` retains the adjusted reference and the earlier flow-enabled
confirmation. `default_comparison/` contains the current 60 runs, per-edge scores,
summary, and hashes. The adjusted reference retains 566 inherited positive labels
that have not been independently revalidated.
