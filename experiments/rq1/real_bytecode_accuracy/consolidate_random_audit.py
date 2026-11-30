#!/usr/bin/env python3
"""Package independent audit decisions for authors, without granting approval."""
import argparse
import hashlib
import html
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]


def read(path):
    return json.loads(path.read_text())


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--audit', type=Path, default=ROOT / 'benchmarks/real_bytecode_accuracy/random_audit')
    args = parser.parse_args()
    base = args.audit
    independent = base / 'independent'
    candidates = read(base / 'candidates.json')
    decisions = []
    for name in ('reviewer_a.json', 'reviewer_b.json'):
        rows = read(independent / name)['entries']
        assert len(rows) == len({r['audit_id'] for r in rows}) == len(candidates)
        assert all(r['label'] in ('positive', 'negative', 'unresolved') and r['evidence'] for r in rows)
        decisions.append({r['audit_id']: r for r in rows})
    ids = {r['audit_id'] for r in candidates}
    assert ids == decisions[0].keys() == decisions[1].keys()
    author_complete = all(r['review']['status'] == 'two_author_agreement' for r in candidates)
    assert author_complete or all(r['review']['status'] == 'pending' for r in candidates)
    entries = []
    for row in candidates:
        a, b = (d[row['audit_id']] for d in decisions)
        agreed = a['label'] == b['label'] and a['label'] != 'unresolved'
        entries.append({
            'audit_id': row['audit_id'], 'product': row['product'],
            'reference_label': row['reference_label'],
            'reviewer_a': a, 'reviewer_b': b,
            'independent_consensus': a['label'] if agreed else None,
            'matches_reference': a['label'] == row['reference_label'] if agreed else None,
            'author_review_status': row['review']['status'],
        })
    inputs = [base / 'candidates.json', base / 'review.html',
              independent / 'blind_candidates.json', independent / 'cg_module_context.json',
              independent / 'reviewer_a.json', independent / 'reviewer_a_initial.json',
              independent / 'reviewer_b.json', independent / 'reviewer_a.py',
              independent / 'reviewer_b.py', independent / 'input_integrity.json',
              independent / 'graph_stress_check.json', independent / 'protocol.json']
    if author_complete:
        inputs.append(base / 'author_review.json')
    report = {
        'status': 'author_review_complete' if author_complete else 'independent_reviews_complete_awaiting_author_review',
        'review_type': 'Two independent LLM-assisted native-bytecode reviews, with scripted graph checks.',
        'candidate_occurrences': len(entries),
        'agreed': sum(r['independent_consensus'] is not None for r in entries),
        'unresolved': sum(r['independent_consensus'] is None for r in entries),
        'reference_discrepancies': [r['audit_id'] for r in entries if r['matches_reference'] is False],
        'reconciliation': [
            'Both reviewers queried whether RETURN_CONST has a PTA value. The existing observation contract includes returned values; native co_consts evidence resolves random-143 and random-149.',
            'The coordinator clarified that IF_NONE/IF_NOT_NONE outcomes use the is-None predicate, not truthiness.',
            'Reviewer A initially used normal-flow reachability. The declared CFG relation includes exception edges. Native exception tables and selected CALL instructions resolve random-106, random-111, and random-116 as positive. The superseded pass is retained.',
            'Native module binding evidence was supplied to both reviewers for the two CG candidates.',
            'Both final reviews were compared with the frozen labels only after their independent decisions were complete.',
        ],
        'limits': 'This is preparatory LLM-assisted validation, not two-author manual review or proof that all population labels are correct. The 31 previously reviewed targeted facts are separate and were not counted in this 150-item agreement.',
        'inputs_sha256': {str(p.relative_to(base)): digest(p) for p in inputs},
        'entries': entries,
    }
    (independent / 'adjudication.json').write_text(json.dumps(report, indent=2) + '\n')
    esc = html.escape
    heading = 'Independent and two-author reviews completed' if author_complete else 'Independent review completed; author review pending'
    summary = '<h2>' + heading + '</h2><p>' + esc(report['review_type']) + '</p>'
    summary += f'<p>{report["agreed"]}/{len(entries)} agreed decisions; {report["unresolved"]} unresolved; {len(report["reference_discrepancies"])} proposed reference corrections. '
    summary += 'Agreement here is between the two preparatory reviews, not between the authors.</p>'
    summary += ('<p>Both authors confirmed agreement on all 150 labels; see <a href="author_review.json">confirmation provenance</a> and <a href="review.csv">recorded decisions</a>. '
                if author_complete else '<p>Please inspect the evidence below and enter both authors’ decisions and any corrections in <a href="review.csv">review.csv</a>. ')
    summary += 'The 31 previously reviewed targeted facts remain separate.</p><ul>'
    summary += ''.join('<li>' + esc(x) + '</li>' for x in report['reconciliation']) + '</ul>'
    summary += '<p><a href="independent/adjudication.json">Full reconciliation record</a> · <a href="independent/protocol.json">Review contract</a></p>'
    text = (base / 'review.html').read_text()
    if author_complete:
        start = text.index('<p>Status: pending author review.')
        end = text.index('</p>', start) + len('</p>')
        text = text[:start] + '<p>Status: two-author agreement confirmed. The native evidence and both preparatory reviews are retained below.</p>' + text[end:]
    text = text.replace('<h1>Reference audit: 150 candidate occurrences</h1>', '<h1>Reference audit: 150 candidate occurrences</h1>' + summary, 1)
    for row in entries:
        marker = '<section><h2>' + row['audit_id'] + ' · '
        assert text.count(marker) == 1
        proof = '<section id="' + row['audit_id'] + '"><h3>Independent evidence: ' + row['audit_id'] + '</h3>'
        for key, label in [('reviewer_a', 'Reviewer A'), ('reviewer_b', 'Reviewer B')]:
            item = row[key]
            evidence = item['evidence']
            if isinstance(evidence, list):
                evidence = '\n'.join(evidence)
            proof += '<details><summary>' + label + ': ' + esc(item['label']) + '</summary><pre>' + esc(evidence) + '</pre></details>'
        author_decision = row['independent_consensus'] + ' (confirmed agreement)' if author_complete else 'pending'
        proof += '<p>Authors’ decision: ' + author_decision + '.</p><h2>' + row['audit_id'] + ' · '
        text = text.replace(marker, proof, 1)
    (base / 'adjudicated_review.html').write_text(text)
    print(json.dumps({k: report[k] for k in ('candidate_occurrences', 'agreed', 'unresolved', 'reference_discrepancies')}, indent=2))


if __name__ == '__main__':
    main()
