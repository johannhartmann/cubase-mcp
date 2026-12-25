# SPDX-License-Identifier: Apache-2.0
"""Offline review of SDK declarations. Never adopts private interfaces automatically."""
import argparse
from collections import defaultdict
from pathlib import Path
import re
import sys

from interface_registry import ROOT, inventory, load

DECL = re.compile(r'\bDECLARE_CLASS_IID\s*\(\s*(\w+)\s*,\s*' +
                  r'\s*,\s*'.join([r'0[xX]([0-9A-Fa-f]{1,8})'] * 4) + r'\s*\)')
COMMENTS = re.compile(r'//[^\n]*|/\*.*?\*/', re.S)


def audit(sdk, rows):
    by_name, by_uid, mentions = defaultdict(set), defaultdict(set), defaultdict(set)
    problems = []
    for folder in ('pluginterfaces', 'base', 'public.sdk'):
        for file in sorted((sdk / folder).rglob('*.h')):
            text = file.read_text(errors='replace')
            for token in set(re.findall(r'\bI[A-Z]\w+', text)):
                mentions[token].add(file.relative_to(sdk).as_posix())
            for name, *words in DECL.findall(COMMENTS.sub('', text)):
                uid = ''.join(word.upper().zfill(8) for word in words)
                by_name[name].add(uid)
                by_uid[uid].add(name)
    if not by_uid:
        raise ValueError(f'No SDK declarations in {sdk}. Initialize submodules.')
    for row in rows:
        uid = row.get('uid')
        name = row.get('name', row.get('observed_interface', '?').split('::')[-1])
        if row['provenance'] == 'SDK_PUBLIC':
            if uid not in by_name[name]:
                problems.append(f'ERROR missing or changed SDK declaration {name} {uid}')
            else:
                print('MATCH', name, uid)
            continue
        if by_uid.get(uid):
            print('REVIEW public UID', uid, name, sorted(by_uid[uid]))
        if by_name.get(name) and uid not in by_name[name]:
            print('WARNING same name with another UID', name, uid, sorted(by_name[name]))
        refs = {p for p in mentions[name] if p.startswith('pluginterfaces/')}
        expected = {'pluginterfaces/' + p for p in row.get('references', [])}
        if refs - expected:
            print('REVIEW new reference', name, sorted(refs - expected))
        if expected - refs:
            print('WARNING missing reference', name, sorted(expected - refs))
        if 'kind' in row:
            print('REFERENCE' if refs else 'NO PUBLIC DECLARATION', name, uid or '(callback)')
    print(f'{len(by_uid)} SDK IDs, {len(rows)} registry and historical entries')
    return problems


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--sdk', type=Path, default=ROOT / 'third_party/vst3sdk')
    args = parser.parse_args()
    errors = audit(args.sdk, inventory(load()))
    for error in errors:
        print(error, file=sys.stderr)
    sys.exit(bool(errors))
