"""Summarise an Instruments Time Profiler trace (M4.7).

Standard library only. Export the samples first, then aggregate:

    xcrun xctrace record --template 'Time Profiler' --output results/raw/profiles/engine.trace \
        --launch -- build/profile/bench/engine_bench --benchmark_filter=BM_Replay_Engine/reconstruction \
        --benchmark_min_time=15s
    xcrun xctrace export --input results/raw/profiles/engine.trace \
        --xpath '/trace-toc/run[@number="1"]/data/table[@schema="time-profile"]' > results/raw/profiles/engine.xml
    python3 bench/profile_summary.py results/raw/profiles/engine.xml "MatchingEngine::process" \
        --children "MatchingEngine::process"

usage: profile_summary.py EXPORT.xml ROOT_SUBSTRING [--top N] [--children FUNC]

Only samples whose call stack contains a frame matching ROOT_SUBSTRING count
(e.g. the function being benchmarked). Prints the P/E core split, self time by
library and by function, inclusive time of frames at or below the root, and
optionally the direct callees of FUNC. Template arguments and parameter lists
are stripped from names so instantiations group together.
"""
import sys, re, collections
import xml.etree.ElementTree as ET

path, root_sub = sys.argv[1], sys.argv[2]
top = int(sys.argv[sys.argv.index('--top') + 1]) if '--top' in sys.argv else 25
children_of = sys.argv[sys.argv.index('--children') + 1] if '--children' in sys.argv else None

frames, binaries, backtraces, cores, threads = {}, {}, {}, {}, {}

def frame_of(el):
    if 'ref' in el.attrib:
        return frames[el.attrib['ref']]
    b = el.find('binary')
    lib = '?'
    if b is not None:
        if 'ref' in b.attrib:
            lib = binaries[b.attrib['ref']]
        else:
            lib = b.attrib.get('name', '?')
            binaries[b.attrib['id']] = lib
    f = (el.attrib.get('name', '?'), lib)
    frames[el.attrib['id']] = f
    return f

def simplify(name):
    # Drop template args and parameter lists for grouping.
    out, depth = [], 0
    for ch in name:
        if ch == '<':
            depth += 1
        elif ch == '>':
            depth -= 1
        elif depth == 0:
            out.append(ch)
    s = ''.join(out)
    s = re.sub(r'\(.*\)( const)?$', '', s)
    return s.strip()

total = 0
self_fn = collections.Counter(); self_lib = collections.Counter(); incl = collections.Counter()
child = collections.Counter(); core_kind = collections.Counter(); per_thread = collections.Counter()
for _, row in ET.iterparse(path, events=('end',)):
    if row.tag != 'row':
        continue
    bt = row.find('backtrace')
    if bt is None:
        row.clear(); continue
    if 'ref' in bt.attrib:
        stack = backtraces[bt.attrib['ref']]
    else:
        stack = [frame_of(f) for f in bt.findall('frame')]
        backtraces[bt.attrib['id']] = stack
    c = row.find('core')
    if c is not None:
        if 'ref' in c.attrib: kind = cores[c.attrib['ref']]
        else:
            kind = 'P' if 'P Core' in c.attrib.get('fmt', '') else 'E'
            cores[c.attrib['id']] = kind
    else:
        kind = '?'
    t = row.find('thread')
    if t is not None:
        if 'ref' in t.attrib: tn = threads[t.attrib['ref']]
        else:
            tn = t.attrib.get('fmt', '?').split(' (')[0]; threads[t.attrib['id']] = tn
    names = [simplify(n) for n, _ in stack]  # leaf first
    idx = next((i for i, n in enumerate(names) if root_sub in n), None)
    row.clear()
    if idx is None:
        continue
    total += 1
    core_kind[kind] += 1
    per_thread[tn] += 1
    self_fn[names[0]] += 1
    self_lib[stack[0][1]] += 1
    for n in set(names[:idx + 1]):
        incl[n] += 1
    if children_of:
        j = next((i for i, n in enumerate(names) if children_of in n), None)
        if j is not None:
            child['(self)' if j == 0 else names[j - 1]] += 1

pct = lambda n: f'{100.0 * n / total:5.1f}%'
print(f'samples under "{root_sub}": {total} (1 ms each); cores: ' + ', '.join(f'{k} {pct(v)}' for k, v in core_kind.items()))
if len(per_thread) > 1:
    print('by thread: ' + ', '.join(f'{k} {pct(v)}' for k, v in per_thread.most_common()))
print('\nSelf time by library:')
for k, v in self_lib.most_common(8):
    print(f'  {pct(v)}  {k}')
print('\nSelf time by function:')
for k, v in self_fn.most_common(top):
    print(f'  {pct(v)}  {k[:110]}')
print('\nInclusive time (frames at or below the root):')
for k, v in incl.most_common(top):
    print(f'  {pct(v)}  {k[:110]}')
if children_of:
    print(f'\nDirect children of "{children_of}":')
    for k, v in child.most_common(top):
        print(f'  {pct(v)}  {k[:110]}')
