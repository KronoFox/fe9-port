#!/usr/bin/env python3
"""check_hooks.py: are the functions changed in src/ the ones the build links?

Many functions of the game exist in more than one file under src/ (a whole unit and pieces carved
from it); the link takes one of them. A change to another copy builds without a word and does
nothing. This compares the working tree with HEAD (or the commit given), finds the functions the
changes are in and names the file to change instead.

    python tools/port/check_hooks.py [commit]        exit 1 when a change is in an unused copy
"""
import os, re, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import win64_abi as w

ROOT = os.path.dirname(os.path.dirname(HERE))


def git(*a):
    return subprocess.run(['git', '-C', ROOT, *a], capture_output=True, text=True, encoding='utf-8', errors='replace').stdout


def read(rel):
    return open(os.path.join(ROOT, rel), encoding='utf-8', errors='replace').read()


def main():
    base = sys.argv[1] if len(sys.argv) > 1 else 'HEAD'
    changed, rel = {}, None
    for l in git('diff', '-U0', base, '--', 'src').splitlines():
        if l.startswith('+++ '):
            rel = l[6:].strip()
        elif m := re.match(r'@@ -\S+ \+(\d+)(?:,(\d+))? @@', l):
            at, n = int(m.group(1)), int(m.group(2) or 1)
            changed.setdefault(rel, set()).update(range(at, at + n))
    if not changed:
        return 0
    listed = {l.split('\t')[0] for l in open(os.path.join(ROOT, 'build', 'port-gfx', 'sources.tsv'), encoding='utf-8')}
    where = {}   # function -> file with a change in it
    for rel, lines in changed.items():
        if not rel.endswith(('.c', '.cpp', '.cp', '.cc')):
            continue
        t = w.Text(read(rel))
        starts = [(t.clean.count('\n', 0, m.start('sym')) + 1, m.group('sym')) for m in w._DEF_RE.finditer(t.clean) if w.valid_ret(m.group('ret'))]
        text = t.text.split('\n')
        for n in lines:
            sym = next((s for at, s in reversed(starts) if at <= n), None)
            if sym and n <= len(text) and not re.match(r'\s*(extern\b|#|$)', text[n - 1]):
                where.setdefault(sym, set()).add(rel)
    rk, bad = w.Ranker(), 0
    for sym, rels in sorted(where.items()):
        cands = [f for f in git('grep', '-l', '-w', sym, '--', 'src').split() if f in listed or f in rels]
        cands = [f for f in cands if sym in w.definitions(w.Text(read(f)))]
        used = min(cands, key=lambda f: rk.rank(f, sym), default=None)
        for rel in rels:
            if used and rel != used:
                bad += 1
                print(f'check_hooks: {sym} is changed in {rel}, but the build links the one in {used}')
    print(f'check_hooks: {len(where)} changed functions, {bad} in a copy that is not linked')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
