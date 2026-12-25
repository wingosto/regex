"""Differential test against an engine that shares no code or ideas with ours: Python's backtracking
`re`, which has the same leftmost-first semantics. Compares the first match and all its groups.

    python tests/diff_python.py [count] [seed] [rx.exe]

Only shapes where the two are meant to agree are generated. In particular nothing that can match the
empty string is repeated: there `re` and rust-lang/regex deliberately differ.
"""
import multiprocessing, os, random, re, subprocess, sys

count = int(sys.argv[1]) if len(sys.argv) > 1 else 20000
rnd = random.Random(int(sys.argv[2]) if len(sys.argv) > 2 else 1)
exe = sys.argv[3] if len(sys.argv) > 3 else os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'bin', 'rx.exe')

ATOMS = ['a', 'b', 'c', 'ab', 'bca', '.', '[ab]', '[^a]', r'\w', r'\W', r'\d', r'\s', '[a-c1]', 'é', '[é-☃]', '☃', r'\n', '[^é]']
LOOKS = ['^', r'\b', r'\B', r'\A', r'\Z', '(?m:^)', '(?m:$)']
HAY = list('aaabbbccc1 _\n') + ['é', '☃', '😀', 'ab', 'bca']


def gen(d):
    """-> (pattern, can it match empty)"""
    k = rnd.randrange(12 if d else 5)
    if k < 4:
        return rnd.choice(ATOMS), False
    if k == 4:
        return rnd.choice(LOOKS), True
    if k < 8:
        (a, x), (b, y) = gen(d - 1), gen(d - 1)
        return a + b, x and y
    op = rnd.choice(['(', '(?:'])
    if k < 10:
        a, x = gen(d - 1)
        if x:
            return op + a + ')', True
        q = rnd.choice(['*', '+', '?', '{2}', '{1,3}', '{0,2}', '{2,}'])
        return op + a + ')' + q + rnd.choice(['', '?']), q in ('*', '?', '{0,2}')
    parts = [gen(d - 1) for _ in range(rnd.choice([2, 2, 3]))]
    return op + '|'.join(p for p, _ in parts) + ')', any(e for _, e in parts)


def off(s, i):
    return len(s[:i].encode()) if i >= 0 else -1


def answer(p, h):
    """What Python says, in the format of `rx -b`; None if it does not take the pattern."""
    try:
        m = re.compile(p).search(h)
    except (re.error, RecursionError):
        return None
    if not m:
        return 'none'
    return ' '.join('%d,%d' % (off(h, m.start(g)), off(h, m.end(g))) for g in range(m.re.groups + 1))


def serve(pipe):
    while True:
        pipe.send(answer(*pipe.recv()))


class Python:
    """`re` can take exponential time, and cannot be interrupted: so it runs in a process of its own, which
    is replaced if it takes too long."""
    LIMIT = 2.0

    def __init__(self):
        self.proc = None
        self.skipped = 0

    def ask(self, p, h):
        if not self.proc:
            self.pipe, theirs = multiprocessing.Pipe()
            self.proc = multiprocessing.Process(target=serve, args=(theirs,), daemon=True)
            self.proc.start()
            self.pipe.send(('a', 'a'))              # starting up does not count
            self.pipe.recv()
        self.pipe.send((p, h))
        if self.pipe.poll(self.LIMIT):
            return self.pipe.recv()
        self.stop()
        self.skipped += 1
        return None

    def stop(self):
        if self.proc:
            self.proc.kill()
            self.proc.join()
            self.proc = None


def main():
    python, cases = Python(), []
    while len(cases) < count:
        p, _ = gen(5)
        h = ''.join(rnd.choice(HAY) for _ in range(rnd.randrange(16)))
        want = python.ask(p, h)
        # Python spells \z as \Z, and its \B is false on an empty string (before 3.14)
        if want is None or (r'\B' in p and not h):
            continue
        cases.append((p.replace(r'\Z', r'\z'), h, want))
    python.stop()

    data = ''.join('%s %s\n' % (p.encode().hex(), h.encode().hex()) for p, h, _ in cases).encode()
    bad = 0
    for extra in ([], ['--no-dfa', '--no-prefilter']):
        got = subprocess.run([exe, '-b'] + extra, input=data, capture_output=True, check=True).stdout.decode().split('\n')
        assert len(got) == len(cases) + 1, (len(got), len(cases))
        for (p, h, want), g in zip(cases, got):
            if g.strip() != want:
                bad += 1
                if bad <= 10:
                    print('MISMATCH %r on %r\n  python: %s\n  rx %s: %s' % (p, h, want, extra, g.strip()))
    print('diff_python: %d cases (%d matching), %d skipped as too slow for Python, %d mismatches'
          % (len(cases), sum(c[2] != 'none' for c in cases), python.skipped, bad))
    sys.exit(bad != 0)


if __name__ == '__main__':
    main()
