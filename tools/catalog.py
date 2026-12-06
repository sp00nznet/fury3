#!/usr/bin/env python3
"""The function catalog for a game executable, with pcrecomp's own disasm32.

Fury3 is plain C (no C++ classes, no RTTI), so disasm32's recursive descent
from the entry point, the exports and the code's pointers finds it all; no
IDA, no seeds. About a minute; skipped when the catalog exists.

    py -3 tools/catalog.py                    # game/FURY3.EXE -> work/fury3.functions.json
    py -3 tools/catalog.py --force            # again
    py -3 tools/catalog.py --exe X --name N   # another executable (hellbender)
"""
import argparse
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PCR = os.environ.get('PCRECOMP', os.path.join(ROOT, '..', 'pcrecomp'))
WORK = os.path.join(ROOT, 'work')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--exe', default=os.path.join(ROOT, 'game', 'FURY3.EXE'))
    ap.add_argument('--name', default='fury3')
    ap.add_argument('--force', action='store_true')
    a = ap.parse_args()
    disasm = os.path.join(PCR, 'tools', 'disasm', 'disasm32.py')
    if not os.path.exists(disasm):
        sys.exit('no pcrecomp at %s (clone it beside this folder, or set PCRECOMP)' % PCR)
    if not os.path.exists(a.exe):
        sys.exit('no %s (game/ is your Fury3 folder: README, Getting Started)' % a.exe)
    cat = os.path.join(WORK, a.name + '.functions.json')
    if os.path.exists(cat) and not a.force:
        print('catalog already there (--force redoes it)')
        return 0
    os.makedirs(WORK, exist_ok=True)
    logp = os.path.join(WORK, a.name + '.catalog.log')
    with open(logp, 'w') as log:
        if subprocess.run([sys.executable, disasm, a.exe, '-o', cat], stdout=log, stderr=subprocess.STDOUT).returncode:
            print('disasm32 failed, see %s' % logp)
            return 1
    for line in open(logp):
        if 'Functions:' in line or 'coverage' in line:
            print(line.strip())
    return 0


if __name__ == '__main__':
    sys.exit(main())
