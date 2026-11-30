# Manuscript evidence audits

These historical evidence records belong to the CPyGraph research artifact.
The generating scripts now live in the corresponding RQ directories.
Run commands from the CPyGraph repository root. The paper repository contains
the resulting manuscript tables and revision notes, not experimental scripts
or JSON data.

- [RQ1 scoring audit](../rq1/audit_scoring.py) replays the retained RQ3 observations and generates
  `r1-scoring-audit.json` plus the manuscript scoring-contribution table.
- [RQ2 version audit](../rq2/audit_version_changes.py) checks opcode maps against archived headers and
  generates `r2-version-changes-audit.json` plus the manuscript version table.
- [RQ2 running-example audit](../rq2/audit_running_example.py) checks
  the unchanged figure source on CPython 3.10–3.14 and verifies the explicit
  callback-entry trace under context sensitivity. Its evidence is retained in
  `r2-running-example-audit.json`.
- The remaining JSON records preserve baseline provenance and source audits for
  the representation and PTA/CG rules.

The two generators expect the separate paper checkout at `CPyGraph-paper/`
when updating its tables. Archived inputs remain under `experiments/results/`;
their revisions and hashes are recorded in the evidence. Relocation does not
constitute a new analyzer experiment or change the reported results.

The JARVIS reference audit is separate from manuscript generation:

```sh
builds/baselines/jarvis-python310/bin/python -m pip install six==1.17.0 orderedmultidict==1.0.2 click==8.1.3
PYTHONDONTWRITEBYTECODE=1 builds/baselines/jarvis-python310/bin/python experiments/rq1/jarvis_comparison/audit_reference.py
PYTHONDONTWRITEBYTECODE=1 builds/baselines/jarvis-python310/bin/python experiments/rq1/jarvis_comparison/adjudicate_reference.py
```

These commands preserve the original JARVIS reference and results. They write
provenance and runtime evidence to `benchmarks/jarvis_comparison/reference_validation`,
edge decisions to `reference_adjudication`, and a separate corrected-reference
comparison to `corrected_reference`. The decisions distinguish present, absent,
and unresolved edges. They record technical adjudication by Codex, not human
author agreement. The corrected-reference comparison retains unreviewed upstream
labels and is therefore supplemental evidence, not a fully independently
validated ground truth. `--rerun` performs one fresh confirmation run per tool and
package and checks graph equality; it does not replace repeated timing trials.

Runtime witness workloads are retained in `../rq1/jarvis_comparison/witnesses/`. The audit reads the
packaged inputs and archived predictions directly. The recorded manifests retain
the original script hashes; relocation is not a new reference adjudication.
For the current default-setting comparison, use the reproduction command in
[RQ1's JARVIS README](../rq1/jarvis_comparison/README.md).
