CPyGraph population reference audit — two-author review complete

This supplemental audit preserves the frozen scored reference. Selection reads
only the oracle, native disassembly, and existing supplemental facts; it does
not use CPyGraph predictions or scores. Both authors confirmed the manual
review on 2026-11-29; author_review.json records the user's confirmation.

Open adjudicated_review.html for the reviewed evidence. review.csv records
both authors' agreement on the proposed labels from the user's confirmation;
no individual author-written comments were supplied.
Negative labels require semantic reasoning, not absence from an execution.
The existing 31 targeted facts are in targeted.json and retain their original
review provenance. All 150 additional random-audit decisions are confirmed,
giving 181 reviewed items in total without pooling the two validation groups.

Independent preparatory review completed:
Two independent LLM-assisted reviews derived decisions from native bytecode
without reading proposed labels, the original reference generator, or analyzer
outputs. Scripted checks reconstructed CFG reachability and CDG postdominance;
local value/call relations were checked by LLM reasoning from native offsets.
Both final reviews agree on all 150 items (42 positive, 108 negative), and no
reference correction is proposed. The independent checks and subsequent
two-author manual approval are recorded separately.

Reconciliation clarified returned-value observations for RETURN_CONST and
the is-None branch predicate. Reviewer A's initial normal-only CFG pass missed
three native exception transfers; checking the selected calls and exception
tables resolved all three. Both final reviews include these transfers. The
superseded pass is retained in independent/reviewer_a_initial.json. A separate
stress check confirms that all 22 negative CFG items remain negative even if
every instruction in a protected region may transfer to its handler.

independent/adjudication.json records both final decisions, evidence, input
hashes, and reconciliation. independent/protocol.json records the relation
contracts. The original review.html remains available without the independent
decisions as prepared before author confirmation. Author fields in review.csv
and candidates.json now record the confirmed agreement and its provenance.

Reproduce the scripted checks and package the recorded evidence:
  python3 benchmarks/real_bytecode_accuracy/random_audit/independent/reviewer_a.py
  python3 benchmarks/real_bytecode_accuracy/random_audit/independent/reviewer_b.py
  python3 experiments/real_bytecode_accuracy/consolidate_random_audit.py
These commands replay recorded reasoning and graph checks; they do not rerun
an independent LLM review. Author approval comes from author_review.json.

Population: 99,747 candidate occurrences, including 27,824 expected and
71,923 negative occurrences. Sampling units are query/candidate occurrences,
not unique reference facts, functions, packages, or benchmark programs.
A reference fact can occur in multiple queries.

Sample-size planning:
  n = ceil(N*z^2*p*(1-p) / (e^2*(N-1)+z^2*p*(1-p)))
  N=99,747, z=1.96, p=0.5, e=0.08
  n = ceil(149.83858034945067) = 150
The nominal margin concerns the population proportion of reference-label
agreement, not CPyGraph's precision or recall. This calculation is a planning
approximation, not an observed validation result. The ten-stratum allocation,
with minimum representation and integer rounding, gives a worst-case normal
planning margin of about 8.04 points. The planning details are in plan.json.
Any overall agreement estimate must weight each group by its population share;
do not use an unweighted proportion or pool the targeted facts into it.

Sources:
  William G. Cochran. 1977. Sampling Techniques, 3rd ed. John Wiley & Sons.
  Section 4.4, pp. 75-76: finite-population sample size for a proportion.
  https://www.wiley.com/en-gb/sampling-techniques-3rd-edition-p-9780471162407
  Statistics Canada. 2010. Survey Methods and Practices. Catalogue 12-587-X.
  Section 8.1.3: sample-size planning and conservative proportion 0.5.
  Section 8.2.2.1: allocation proportional to stratum population sizes.
  https://www150.statcan.gc.ca/n1/en/pub/12-587-x/12-587-x2003001-eng.pdf
  Supplementary derivation of the exact finite-population formula:
  https://online.stat.psu.edu/stat506/Lesson02
The minimum of one candidate per nonempty stratum is this study's additional
coverage constraint, rather than a claim of exactly proportional allocation.

Reproduce into a fresh directory from the repository root:
  python3 experiments/real_bytecode_accuracy/prepare_random_audit.py \
    --output /tmp/real-bytecode-random-audit

Selection, allocation, and evidence export have been reproduced byte for byte.
No selected direct relation duplicates one of the 31 targeted facts; their
purposes and review records nevertheless remain separate.

The completed audit changed no reference labels or analysis results. The
manuscript and R2.C4 response report 150 random candidate occurrences and
31 targeted semantic facts, while retaining that most facts are rule-constructed.
