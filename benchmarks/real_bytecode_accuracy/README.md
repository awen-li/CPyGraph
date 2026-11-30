# Real bundled-bytecode accuracy study

The [reviewed artifact](artifact/README.md) contains the final samples,
reference facts, provenance and results for R2.C4. Two authors completed the
reference review and reached agreement. All experimental data and scripts
reside in the CPyGraph artifact, outside the paper repository.

- [Downloadable archive](real-bytecode-accuracy-artifact.tar.gz)
- [Sample manifest](artifact/samples/manifest.json): 30 native files across three samples.
- [Review record](artifact/reference/review.json): completed two-author review.
- [Population audit](artifact/reference/random_audit/adjudicated_review.html): 150 randomly sampled candidate occurrences, independently checked and confirmed by both authors; the 31 targeted facts remain separate.
- [Per-sample results](artifact/results/per-sample.csv): all five products and counts.
- [Mean and sample standard deviation](artifact/results/mean-sd.csv).
- [Development and correction provenance](artifact/provenance/history.md).
- [Core preparation tools](../../experiments/rq1/real_bytecode_accuracy/README.md).

Verify the packaged hashes, reference provenance, candidate scores and statistics:

```sh
python3 benchmarks/real_bytecode_accuracy/artifact/scripts/verify.py
```

The [RQ1 instructions](../../experiments/rq1/README.md) give the current native-analysis
runner. The artifact README retains the exact historical-checkout command.
Historical generations, pilot drafts and superseded scripts are excluded from
this publication package. Original run identifiers remain in provenance records.
