# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
"""Validate that license records describe the exact locked dependencies."""


def validate_dependency_inventory(locked, licensed):
    def index(entries, label):
        result = {}
        for entry in entries:
            name = entry['name']
            if name in result:
                raise ValueError(f'Duplicate dependency in {label}: {name}')
            result[name] = entry
        return result

    expected = index(locked, 'dependencies.lock.json')
    actual = index(licensed, 'LICENSES/manifest.json')
    errors = []
    missing = sorted(expected.keys() - actual.keys())
    stale = sorted(actual.keys() - expected.keys())
    if missing:
        errors.append('Missing license entries: ' + ', '.join(missing))
    if stale:
        errors.append('Stale license entries: ' + ', '.join(stale))
    for name in sorted(expected.keys() & actual.keys()):
        for lock_key, notice_key in (('tag', 'version'), ('license', 'license')):
            if expected[name][lock_key] != actual[name].get(notice_key):
                errors.append(f'{name}: {notice_key} mismatch '
                              f'(locked {expected[name][lock_key]!r}, '
                              f'licensed {actual[name].get(notice_key)!r})')
    if errors:
        raise ValueError('Dependency license inventory mismatch:\n  ' +
                         '\n  '.join(errors) +
                         '\nUpdate LICENSES/manifest.json and the corresponding license texts '
                         'to match dependencies.lock.json.')
