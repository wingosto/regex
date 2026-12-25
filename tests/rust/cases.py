"""Asks this library and the Rust crates the same questions, and compares the answers.

    python cases.py kind count seed answers_c.exe answers.exe workdir

kind: grammar (valid patterns), soup (random syntax, mostly to compare errors), mutate (upstream's test
patterns, damaged), props (every Unicode property and value; count is ignored),
escape, debug (what rx_show_bytes makes of every codepoint)."""
import itertools, collections, glob, os, random, re, subprocess, sys, tomllib

kind, count, seed, exe_c, exe_rust, work = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), *sys.argv[4:7]
rnd = random.Random('%s %d' % (kind, seed))
ICASE, MULTI, DOTALL, SWAP, EXT, CRLF, NOUNI, BYTES, OCTAL, EMPTY_MIN = 1, 2, 4, 8, 16, 32, 64, 128, 512, 1024

ATOMS = ['a', 'b', 'c', 'ab', 'ba', 'abc', '.', '[ab]', '[^a]', r'\w', r'\W', r'\d', r'\D', r'\s', '[a-c]', 'é', '[é-☃]', r'\n', '☃', '(?i:B)', '[^\\w]', '_', ' ', r'\pL',
         '(?i:k)', r'(?-u:\w)', '[[:punct:]]', r'[\w&&[^b]]', r'[\w--a]', '[a-c~~b]', '(?s:.)', '(?i:σ)', '(?i:ſ)', '[^a-z]', '1', '@']
LOOKS = ['^', '$', r'\b', r'\B', '(?m:^)', '(?m:$)', r'\A', r'\z', r'(?-u:\b)', r'\b{start}', r'\b{end}', r'\b{start-half}', r'\b{end-half}', '(?Rm:^)', '(?Rm:$)', r'\r',
         r'(?-u:\b{start})', r'(?-u:\b{end-half})', r'\<', r'\>']
REPS = ['*', '+', '?', '*?', '+?', '??', '{2}', '{1,3}', '{0,2}?', '{2,}', '{0}']
SOUP = ['a', 'b', 'Z', '0', '1', '2', '9', '[', ']', '[^', '-', '&&', '--', '~~', '[:alpha:]', '[:^word:]', '[:nope:]', '(', ')', '(?', '(?:', '(?P<', '(?<', 'name', '>', '<', ':', '(?i', '(?-', 'u', 'x',
        's', 'm', 'U', 'R', '(?x) # c\n', '#', ' ', '\n', '{', '}', ',', '*', '+', '?', '|', '^', '$', '.', '\\', r'\b', r'\b{start}', r'\b{', 'end-half', r'\p', r'\p{', r'\P{^', 'Greek', 'sc=', 'gc!=', 'L}',
        r'\x', r'\x{', r'\u', r'\U', '41', '263A', '0000263A', 'FF', r'\xFF', r'(?-u:\xFF)', r'\d', r'\W', r'\n', r'\Q', r'\1', r'\8', r'\141', '(?=', '(?!', '(?<=', r'\-', r'\%', r'\é', 'é', '☃', '𝛃', '{2}', '{3,1}',
        '{,5}', '{99999999999}', '{ 2 , 3 }', '=', '!', r'\pN', r'\p{sc!=Latin}', r'\p{nope}', '\t', '\u2028', '\r', r'\a', r'\v']
BITS = ['a', 'b', 'c', 'a', 'b', 'ab', ' ', '_', '\n', '\r', '\r\n', '1', 'B', 'k', 'K', 'é', '☃', '\u212a', '😀', '-', '@', 'σ', 'ς', 'ſ', 's', '\0', ';']
WITH = ['', 'x', '$0', '[$1]', '${1}a', '$1a', '$name', '${name}-$2', '$$1', '$', '${', '${1', '$é', '<$3>☃', '${nope}', '$name1', '${ 1}']


def gen(d):
    k = rnd.randrange(12 if d else 5)
    if k < 4: return rnd.choice(ATOMS)
    if k == 4: return rnd.choice(LOOKS)
    if k < 8: return gen(d - 1) + gen(d - 1)
    op = rnd.choice(['(', '(?:'])
    if k < 10: return op + gen(d - 1) + ')' + rnd.choice(REPS)
    return op + '|'.join(gen(d - 1) if rnd.randrange(8) else '' for _ in range(rnd.choice([2, 2, 3]))) + ')'


def upstream():
    here = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'testdata')
    out = []
    for f in sorted(glob.glob(os.path.join(here, '**', '*.toml'), recursive=True)):
        for t in tomllib.load(open(f, 'rb')).get('test', []):
            r = t['regex']
            out += [(p, t['haystack']) for p in ([r] if isinstance(r, str) else r) if len(p) < 300]
    assert len(out) > 500
    return out


def damage(p):
    p = list(p)
    for _ in range(rnd.choice([0, 1, 1, 2, 3])):
        i = rnd.randrange(len(p) + 1)
        op = rnd.randrange(3)
        if op == 0 and p: del p[min(i, len(p) - 1)]
        elif op == 1: p.insert(i, rnd.choice(SOUP))
        elif p: p[min(i, len(p) - 1)] = rnd.choice(SOUP)
    return ''.join(p)


def properties():
    d = glob.glob(os.path.join(os.path.expanduser('~'), '.cargo', 'registry', 'src', '*', 'regex-syntax-0.8.12', 'src', 'unicode_tables'))[0]
    text = lambda f: open(os.path.join(d, f), encoding='utf-8').read()
    out = []
    for a, b in re.findall(r'\("([^"]+)", "([^"]+)"\)', text('property_names.rs')):
        out += [r'\p{%s}' % a, r'\P{%s}' % b, r'(?i)\p{%s}' % b, r'\p{%s=Yes}' % a]
    for name, block in re.findall(r'\(\s*"(\w+)",\s*&\[(.*?)\n        \],', text('property_values.rs'), re.S):
        for a, b in re.findall(r'\("([^"]+)", "([^"]+)"\)', block):
            out += [r'\p{%s}' % a, r'\p{%s=%s}' % (name, a), r'\P{%s:%s}' % (name, b), r'(?i)\p{%s!=%s}' % (name, b), r'\p{is%s}' % b.lower().replace('_', ' - ')]
    for n in 'Any ASCII Assigned any ascii assigned L Lu cf sc scx age gc'.split(): out += [r'\p{%s}' % n, r'(?i)[^\p{%s}a]' % n]
    out += [r'\d', r'\D', r'\s', r'\S', r'\w', r'\W', r'(?i)\w', '(?i)[a-z]', '(?i)[^a-z]'] + ['(?i)%s' % chr(c) for c in range(0x80, 0x20000) if chr(c).lower() != chr(c) or chr(c).upper() != chr(c)]
    assert len(out) > 5000
    return out


def text(pat, invalid):
    lits = [c for c in pat if c.isalnum()] or ['a']
    b = b''
    for _ in range(rnd.choice([0, 3, 8, 16, 30])):
        if invalid and not rnd.randrange(6): b += bytes([rnd.randrange(128, 256)])
        else: b += (rnd.choice(lits) if rnd.randrange(2) else rnd.choice(BITS)).encode()
    return b


hexed = lambda b: b.hex() or '-'
lines, what = [], []
if kind == 'escape':
    for i in range(count):
        t = ''.join(rnd.choice([chr(rnd.randrange(128)), rnd.choice(SOUP), chr(rnd.randrange(0x80, 0xD800))]) for _ in range(rnd.randrange(12)))
        lines.append('esc ' + hexed(t.encode())); what.append(t)
elif kind == 'debug':       # every codepoint that the Unicode version of Rust's core library knows of or no version does, and random bytes
    version = subprocess.run([exe_rust, 'unicode'], capture_output=True, text=True, check=True).stdout.strip()
    ages = [subprocess.run([exe_c, 'age', v], capture_output=True, text=True, check=True).stdout.split() for v in (version, '18.0')]
    then, now = (set(itertools.chain(*(range(int(a), int(b) + 1) for a, b in zip(v[::2], v[1::2])))) for v in ages)
    assert then < now or then == now
    every = [c for c in range(0x110000) if not 0xD800 <= c < 0xE000 and (c not in now or c in then)]
    print('debug: %d codepoints, without %d that are newer than Unicode %s' % (len(every), len(now - then), version))
    for i in range(0, len(every), 32):
        t = ''.join(map(chr, every[i:i + 32]))
        lines.append('dbg ' + hexed(t.encode())); what.append(t)
    for i in range(count):
        t = bytes(rnd.choice([rnd.randrange(256), rnd.randrange(128), rnd.choice(b'\xe2\x82\xac\xf0\x9f\x98\x80')]) for _ in range(1 + rnd.randrange(12)))
        lines.append('dbg ' + hexed(t)); what.append(t)
else:
    fixed = properties()[seed::count] if kind == 'props' else None
    tests = upstream() if kind == 'mutate' else None
    for i in range(len(fixed) if fixed else count):
        flags = BYTES if rnd.randrange(2) else 0
        hay = None
        if fixed: pats, flags = [fixed[i]], 0
        elif kind == 'mutate': (p, hay), pats = rnd.choice(tests), None; pats = [damage(p)]
        else:
            pats = [gen(4) if kind == 'grammar' else ''.join(rnd.choice(SOUP) for _ in range(rnd.randrange(1, 9))) for _ in range(rnd.choice([1, 1, 1, 2, 3]))]
        if not fixed:
            for f, odds in ((ICASE, 8), (MULTI, 5), (DOTALL, 8), (SWAP, 10), (EXT, 12), (CRLF, 10), (NOUNI, 10), (OCTAL, 10), (EMPTY_MIN, 10)):
                if not rnd.randrange(odds): flags |= f
        term = rnd.choice([0, 0x3B, 0x61]) if not fixed and not rnd.randrange(10) else 0x0A
        hays = []
        for j in range(1 if fixed else 4):
            h = hay.encode() if hay is not None and j == 0 else text(''.join(pats), flags & BYTES)
            s, e = (0, len(h)) if j < 2 else sorted((rnd.randrange(len(h) + 1), rnd.randrange(len(h) + 1)))
            hays.append('%s:%d:%d:%d' % (hexed(h), s, e, j == 3))
        lines.append('%x %x %s %s %s' % (flags, term, ','.join(hexed(p.encode()) for p in pats), ','.join(hays), hexed(rnd.choice(WITH).encode())))
        what.append((pats, hex(flags), hex(term), hays))

os.makedirs(work, exist_ok=True)
base = os.path.join(work, '%s%d' % (kind, seed))
open(base + '.txt', 'w', newline='\n').write('\n'.join(lines) + '\n')
procs = [subprocess.Popen([e, base + '.txt'], stdout=open(base + x, 'wb'), stderr=subprocess.PIPE) for e, x in ((exe_c, '.c'), (exe_rust, '.rs'))]
for p, n in zip(procs, ('C', 'Rust')):
    err = p.communicate(timeout=240)[1]
    if p.returncode: print('%s FAILED at exit %d: %s' % (n, p.returncode, err.decode(errors='replace')[-600:]))


def load(x):
    d = {}
    for l in open(base + x, encoding='utf-8', errors='replace', newline='\n').read().split('\n'):
        v = l.split('\t')
        if len(v) == 3: d[int(v[0]), v[1]] = v[2].strip()
    return d


c, r = load('.c'), load('.rs')
limited, fixed_kind = 0, kind in ('escape', 'debug')
for i in range(len(lines)):
    for t, dependent in (('dfa', ('overlap',)), ('build', ('static', 'onepass', 'dfa', 'overlap', 'is_match', 'find', 'captures', 'which', 'split', 'splitn', 'replace'))):
        a, b = c.get((i, t)), r.get((i, t))
        if a and b and a != b and not (t == 'dfa' and what[i][2] == '0x61'):          # one of them was too large: the libraries count that differently
            limited += 1
            for d in (c, r):
                d.pop((i, t))
                for j in ('', *'01234'):
                    for e in dependent: d.pop((i, e + j), None)
# Differences with a known cause, each of them checked. OLD: the assertions that upstream's one-pass DFA knows.
OLD = {0x41, 0x7A, 0x5E, 0x24, 0x72, 0x52, 0x62, 0x42, 0x1D6C3, 0x1D6A9}
known = collections.Counter()
panicked = set()
for k in sorted(set(c) | set(r)):
    i, t = k
    a, b, why = c.get(k), r.get(k), None
    if t.startswith('whichtrue'):
        w = (i, 'which' + t[9:])
        if c.get(w) != r.get(w) and c.get(w) == b: known['anchored set: Rust also reports later matches'] += 1; r[w] = c[w]
        elif c.get(w) != b: r[w] = b
        r.pop(k)
        continue
    if a == b: continue
    if 'should find a match' in (r.get((i, 'panic')) or '') or (t == 'panic' and 'should find a match' in (b or '')):
        # upstream's meta engine: sets with \b{end-half} and the like, before a character that is not ASCII. Alone, the pattern gives what we give
        panicked.add(i); c.pop(k, None)
        if t != 'panic': r.pop(k, None)
        continue
    if t == 'onepass' and (a, b) == ('1', '0'):
        used = {int(x, 16) for (j, q), v in c.items() if j == i and q.startswith('props') for x in re.search('looks (.*) utf8', v)[1].replace(',', ' ').split()} if (i, 'props0') in c else set()
        if used - OLD: why = 'one-pass: assertions that Rust does not do'
    elif t.startswith('props') and 'cb0:' in c.get((i, 'hir' + t[5:]), '') and re.sub(r'min \d+', 'min none', a) == b: why = 'minimum length: Rust gives up when a branch never matches'
    elif not fixed_kind and t.startswith(('dfa', 'overlap')) and what[i][2] == '0x61' and not (b and t != 'dfa'): why = 'full DFA not asked, as a letter ends lines'
    if why: known[why] += 1; c.pop(k, None); r.pop(k, None)
for i in panicked: r.pop((i, 'panic'), None); known['Rust panics: should find a match'] += 1
same, diff = collections.Counter(), collections.defaultdict(list)
for k in sorted(set(c) | set(r)):
    t = k[1].rstrip('0123456789')
    if c.get(k) == r.get(k): same[t] += 1
    else: diff[t].append(k)
print('%s %d: %d cases, %d answers the same, %d different' % (kind, seed, len(lines), sum(same.values()), sum(map(len, diff.values()))))
if limited: print('   too large for one of the two: %d' % limited)
for x in known.items(): print('   known: %s: %d' % x)
print('   same: ' + ', '.join('%s %d' % x for x in sorted(same.items())))
show = lambda t, v: repr(bytes.fromhex(v).decode(errors='replace')) if v and t in ('error', 'ast', 'replace', 'escape', 'debug', 'debugbyte') else v
for t, ks in diff.items():
    print('   DIFFERENT %s: %d' % (t, len(ks)))
    for k in ks[:int(os.environ.get('SHOW', 3))]:
        print('      %s %s\n         C:    %s\n         Rust: %s' % (ascii(what[k[0]])[:400], k[1], ascii(show(t, c.get(k)))[:500], ascii(show(t, r.get(k)))[:500]))
sys.exit(bool(diff) or any(p.returncode for p in procs))