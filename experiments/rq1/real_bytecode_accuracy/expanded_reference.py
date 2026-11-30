"""Independent structural CFG/CDG and local reaching-value reference rules.

Uses native bytecode only. The relation is structural may-flow, not path
feasibility. Heap/interprocedural examples are separately annotated.
"""
from collections import defaultdict

MUTABLE_ALLOCATIONS = {'BUILD_LIST', 'BUILD_MAP', 'BUILD_SET', 'BUILD_CONST_KEY_MAP'}
UNKNOWN, OTHER = 'unknown-external-or-computed-value', 'known-nonallocation-value'


def local_states(code, blocks, edges):
    """Forward reaching definitions and allocation identities with local kills."""
    if any(i['opname'].startswith('STORE_FAST_') or i['opname'] == 'LOAD_FAST_AND_CLEAR'
           for i in code['instructions']):
        return None  # Combined/clearing accesses need their own independently checked rules.
    predecessors = defaultdict(set)
    for a, b, _ in edges:
        predecessors[b].add(a)
    first = next(iter(blocks))
    values, definitions = {b: {} for b in blocks}, {b: {} for b in blocks}
    states = {}
    changed = True
    while changed:
        changed = False
        for b, body in blocks.items():
            v, d = defaultdict(set), defaultdict(set)
            if b == first:
                # Unknown also covers uninitialized locals; do not infer negative
                # memberships on paths where a local lacks a checked definition.
                for name in code['varnames']: v[name].add(UNKNOWN)
            for p in predecessors[b]:
                for name, origins in values[p].items(): v[name].update(origins)
                for name, origins in definitions[p].items(): d[name].update(origins)
            for k, ins in enumerate(body):
                op, name, offset = ins['opname'], ins['argval'], ins['offset']
                if op in {'LOAD_FAST', 'LOAD_FAST_BORROW', 'LOAD_FAST_CHECK'}:
                    states[offset] = (set(v[name]), set(d[name]))
                if op == 'STORE_FAST':
                    previous = body[k-1] if k else None
                    if previous and previous['opname'] in MUTABLE_ALLOCATIONS:
                        origins = {previous['offset']}
                    elif previous and previous['opname'] in {'LOAD_FAST', 'LOAD_FAST_BORROW', 'LOAD_FAST_CHECK'}:
                        origins = set(v[previous['argval']])
                    elif previous and previous['opname'] in {'LOAD_CONST', 'LOAD_SMALL_INT'}:
                        origins = {OTHER}
                    else:
                        origins = {UNKNOWN}
                    v[name], d[name] = origins, {offset}
                elif op == 'DELETE_FAST':
                    v[name], d[name] = {UNKNOWN}, set()
            new_v, new_d = dict(v), dict(d)
            if new_v != values[b] or new_d != definitions[b]:
                values[b], definitions[b] = new_v, new_d
                changed = True
    return states


def extend(ref, code, blocks, edges, dependencies):
    cid = code['id']
    if code['exception_entries'] or code['flags'] & 32 or any(i['opname'].startswith('SETUP_') for i in code['instructions']):
        ref.property_gaps.append({'code': cid, 'reason': 'all-pairs/local-flow excludes exceptional and suspended functions'})
        return
    anchors = {b: body[-1]['offset'] for b, body in blocks.items()}
    block_node = lambda b: ref.node(cid, anchors[b], 'block')
    adjacency = defaultdict(set)
    for a,b,_ in edges: adjacency[a].add(b)
    for a in blocks:
        seen, pending = {a}, [a]
        while pending:
            for b in adjacency[pending.pop()] - seen:
                seen.add(b); pending.append(b)
        for b in blocks:
            ref.add('cfg', block_node(a), block_node(b), b in seen, 'all-normal-block-pairs-reachability')
    deps = dependencies(blocks, edges)
    if deps is None:
        ref.property_gaps.append({'code': cid, 'reason': 'all-pairs CDG excludes closed nonterminating regions'})
    else:
        for a in blocks:
            for b in blocks:
                for outcome in ('true', 'false'):
                    ref.add('cdg', block_node(a), block_node(b), (a,b,outcome) in deps,
                            'all-normal-block-pairs-postdominance', outcome)
    states = local_states(code, blocks, edges)
    if states is None:
        ref.property_gaps.append({'code': cid, 'reason': 'local-flow excludes combined/clearing fast-local instructions'})
        return
    allocations = [i['offset'] for i in code['instructions'] if i['opname'] in MUTABLE_ALLOCATIONS]
    for offset, (origins, definitions) in states.items():
        use = ref.node(cid, offset)
        for definition in definitions:
            ref.add('ddg', ref.node(cid, definition), use, True, 'reaching-local-definition-across-cfg')
        if not origins or UNKNOWN in origins:
            continue
        for allocation in allocations:
            ref.add('pta', use, ref.node(cid, allocation, 'object'), allocation in origins,
                    'local-allocation-flow-across-cfg')
