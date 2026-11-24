"""Distinguish missing read occurrences from previously observed payloads.

Consumes source-verified check_read_trace proofs. A repeated payload can still
matter to guest execution: this diagnostic does not prove delivery, script
initialization, cache correctness, or concurrent state equivalence.
"""
from collections import Counter


def payload_identity(row):
    return (row['source'].replace('\\', '/').casefold(), row['offset'],
            row['bytes'], row['sha256'])


def compare_verified_payloads(reference, observed):
    if reference.get('passed') is not True or observed.get('passed') is not True:
        raise ValueError('both inventories must be independently source-verified')
    expected = Counter(map(payload_identity, reference['reads']))
    actual = Counter(map(payload_identity, observed['reads']))
    remaining = actual.copy()
    missing = []
    for index, row in enumerate(reference['reads'], 1):
        key = payload_identity(row)
        if remaining[key]:
            remaining[key] -= 1
        else:
            missing.append(dict(row, reference_read_index=index,
                                observed_occurrences=actual[key],
                                reference_occurrences=expected[key],
                                payload_previously_observed=bool(actual[key])))
    return {
        'missing_occurrences': len(missing),
        'missing_unique_payloads': len(expected.keys() - actual.keys()),
        'extra_occurrences': sum((actual - expected).values()),
        'missing': missing,
        'guest_delivery_or_state_equivalence': False,
    }
