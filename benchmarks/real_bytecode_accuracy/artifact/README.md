# CPyGraph real-bytecode accuracy artifact

This is the authoritative, reviewed package for R2.C4. Both authors completed
reference review and reached agreement. The confirmation is recorded in
[reference/review.json](reference/review.json). Earlier development generations
are outside this directory.

## Contents

- `samples/`: all 30 native .pyc files, independent disassembly, and a portable manifest.
- `sampling/`: frozen selection rules, sample inventories, and source inventory.
- `reference/`: reviewed oracle, per-fact provenance, supplemental semantic facts, scope and configuration.
- `reference/random_audit/`: 150 population-sampled candidate occurrences, native evidence, independent checks, and completed two-author validation.
- `results/per-sample.csv`: all fifteen sample/product rows with TP/FP/FN/TN.
- `results/mean-sd.csv`: equal-weight mean and sample standard deviation across three samples.
- `results/cases/`: raw analyzer observations, candidate predictions, scores, and exact run records.
- `provenance/`: corrections, analysis/reference source snapshots and hashes, and validation records.
- `licenses/`: upstream notices found in the source materializations.
- `scripts/`: standalone verification and native-run reproduction commands.

## Counts and interpretation

Three samples contain ten distinct files from five packages each, covering
eleven packages overall. The study selects 594 synchronous function entries.
There are 94,796 underlying reference facts: 25,472 positive and 69,324 negative.
Query construction, including bounded graph paths, yields 21,682 queries with
27,824 expected candidate occurrences and 99,747 total scored candidate
occurrences. Expected occurrences are not a count of unique underlying facts.

All runs use the insensitive configuration: flow, context and path sensitivity
are disabled. PTA candidate precision is 94.68 ± 8.60 percent across samples;
its recall is 100 ± 0 percent. CG, CFG, CDG and DDG have 100 ± 0 percent for both.
Use the per-sample table to inspect variation and denominators. The pooled
counts are supplied separately and are not the main reported mean.

The reference covers selected properties, including all pairs of normal CFG
blocks and both CDG outcomes in 435 functions, local flow across branches and
loops, and inspected heap/call/closure examples. It is not complete coverage
of every Python relation. Per-function property gaps and excluded entries
are retained in the annotations. Captured functions can be reached through
parents; they are not directly seeded as external entries. Paths test adjacent
relations, not execution feasibility. Summary admissions contribute 513 PTA FP;
one further PTA FP is concrete. All TP in this study are concrete.

## Review provenance

Each fact records its generation method and two-author agreement separately.
Automatic facts retain their generating rule. Thirty-one facts also carry
LLM-assisted inspection evidence and the corresponding supplemental fact ID.
Two of those overlap automatically generated facts; their manual provenance
is retained as well. The review record states the authors' agreement on the final reference.

An additional audit samples 150 candidate occurrences from the population of
99,747, using a finite-population calculation with 95% confidence, planning
proportion 0.5, and a nominal eight-percentage-point margin (149.84, rounded up).
Selection is approximately proportional across product/label groups, with
every nonempty group represented. These 150 items validate the broader
reference population; the 31 targeted semantic facts remain separate.
Two independent LLM-assisted reviews preceded manual author validation.
Both authors confirmed agreement on all 150 labels on 2026-11-29, giving
181 reviewed items in total, with no reference-label corrections.
Most facts remain rule-constructed; manual validation covers a sample.
See [the evidence sheet](reference/random_audit/adjudicated_review.html) and
[author confirmation](reference/random_audit/author_review.json).

The unchanged scored reference is linked to its original SHA256 in
`reference/configuration.json`. Review metadata and portable source paths
change the packaged JSON hash, but not candidate identities or labels.

## Verify without building CPyGraph

From this directory, with Python 3.10 or newer:

```sh
python3 scripts/verify.py
```

This checks all package hashes, native input hashes, review provenance, sample
membership, candidate-level TP/FP/FN/TN, and mean/sample-standard-deviation
arithmetic. It requires no network or external packages and executes no sampled
package code.

## Reproduce the native analysis

Build `pygbench_case_analysis` in the matching CPyGraph checkout's
`builds/cpython-3.10` through `builds/cpython-3.14` directories using the project
build instructions. No original package corpus is required: the native inputs
are included here. Then run:

```sh
python3 scripts/reproduce.py --repo /path/to/CPyGraph --output /tmp/real-bytecode-rerun
```

Use a fresh output directory. The script checks recorded analysis/projector
source hashes, runs the thirty inputs with a 300-second/16-GiB per-file limit,
checks that predictions do not depend on the reference label partition, and
compares all candidate counts with the retained results. Original absolute
commands remain in run records as provenance; reproduction uses portable paths.

## Preparation tools

The CPyGraph checkout retains the core sampling, disassembly, reference-rule,
projection, test and table-generation tools in `experiments/real_bytecode_accuracy/`.
Pilot and superseded orchestration scripts are excluded. Original source and
run identifiers remain in provenance records where needed to identify the
retained measurements. `provenance/history.md` records the reference corrections.
