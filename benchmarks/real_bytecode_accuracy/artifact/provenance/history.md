# Study development and final review

The selected native inputs are unchanged across the evaluated generations.
The reference rules operate on native bytecode; reference development was not
blind to earlier analyzer disagreements. Retained corrections include:

- Removing contradictory outcome-stripped CDG paths before the first run.
- Correcting EXTENDED_ARG native offset projection.
- Correcting six direct-call labels that mistook a function argument to reduce
  or partial for the direct callee.
- Defining complementary None-check outcomes and correcting the adapter and reference.
- Expanding normal-graph block pairs, local flow, and 31 inspected semantic facts.
- Correcting reference loop self-dependence and the analyzer's direct self-loop case.
- Distinguishing None identity from truth conversion in path-sensitive correlation.

Both authors completed review and reached agreement on the final reference,
as confirmed on 2026-11-25. reference/review.json records that confirmation.
Original development generations were backed up outside the publication tree. No labels or numerical results changed during
packaging; portable paths and final review/provenance metadata were added.

Publication cleanup retains unversioned filenames and the core reproduction
tools. Historical source paths and the frozen random seed are preserved as
provenance, even where they identify a retired development generation.

On 2026-11-29, the authors confirmed the additional population audit: 150
candidate occurrences were selected from 99,747 using the recorded finite-
population calculation and stratified seed. Two independent LLM-assisted
checks preceded manual validation by both authors. The 31 targeted facts
remain separate, giving 181 reviewed items. No labels, queries, predictions,
or reported numerical results changed. reference/random_audit contains the
sampling plan, evidence, independent decisions, reconciliation, and approval.
