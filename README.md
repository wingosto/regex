# rx: rust-lang/regex in C

A C17 port of [rust-lang/regex](https://github.com/rust-lang/regex) (based on 1.13.2, Unicode 18),
built to go through `../PIPELINE.md`: C first, then hand-tuned assembly for the parts that earn it.
Same syntax, same leftmost-first semantics, same guarantee: search time is linear in the haystack.

```c
rx_regex *re;  rx_error err;
if (rx_compile("(?<y>\\d{4})-(\\d{2})", 19, NULL, &re, &err)) puts(rx_strerror(err.code));
rx_cache *c = rx_cache_new(re);                 /* one per thread; searching never allocates */
rx_iter it = rx_iter_of(text, len);
rx_match m;  rx_span g[3];
while (rx_next_captures(re, c, &it, &m, g, 3)) printf("%zu..%zu\n", m.start, m.end);
```

Also there: `rx_next_piece` (split), `rx_replace` and `rx_replace_with` (template or callback),
`rx_escape`, `rx_which` (sets), `rx_next_half` (ends only), `rx_lazy`, a static regex compiled on first use,
and `rx_cache_pool`, for when there is no good place to keep a cache per thread. `rx_cache_reset` makes a cache fit
another regex, `rx_get_options` gives back the options a regex was compiled with, and `rx_set_logger` receives
messages about what the library decides and does.

To go through many matches, ask for them in batches:

```c
rx_match m[256];
for (size_t k; (k = rx_next_batch(re, c, &it, m, 256, NULL, 0)); ) for (size_t i = 0; i < k; i++) use(m[i].start, m[i].end);
```

It gives what `rx_next` gives, for every pattern; instead of `NULL, 0` it can fill in groups too. For patterns of a few simple shapes it is
many times as fast: see "Many matches at once". 0 means that there are no more matches; fewer than 256 does not. Below 64 at a time it is slower.

For one large text there is a call that uses several cores:

```c
static void found(void *user, size_t first, const rx_match *m, size_t n) { ... }   /* called by several threads at once */

rx_team *t = rx_team_new(re, 0);                /* 0: a thread for each processor; keep it for the next text */
size_t count = rx_team_find(t, text, len, found, user);
rx_team_free(t);
```

The matches are the same ones, and `first` is the number of the first in `m`; so `memcpy((rx_match *)user + first, m, n * sizeof *m)` puts them all in order. See "Several cores".

Three headers, one per upstream crate:

| | upstream | for |
|---|---|---|
| `rx.h` | `regex` | searching |
| `rx_automata.h` | `regex-automata` | the engines by themselves: DFAs built ahead of time, minimized, saved and loaded in either byte order; lazy DFAs; overlapping matches; feeding text byte by byte; Pike VM, backtracker, one-pass; prefilters; NFAs built by hand |
| `rx_syntax.h` | `regex-syntax` | parsing to an AST or HIR, walking, building and printing them; literal extraction; class operations; UTF-8 ranges |

 `rx PATTERN [FILE]` tries a pattern from the command line (`bin\rx.exe` or `build/cmake/rx`).

## Build and test

It runs on Windows, Linux and macOS, on x86-64 and 64-bit ARM (Apple's processors among them), with GCC or clang; on Windows those of MinGW-w64, not
Visual C++. With CMake, on all of them:

```sh
cmake -S . -B build/cmake -DCMAKE_BUILD_TYPE=Release       # on Windows add -G Ninja -DCMAKE_C_COMPILER=gcc
cmake --build build/cmake --parallel
ctest --test-dir build/cmake --parallel 4
cmake --install build/cmake --prefix /usr/local            # if you like: librx.a, the headers and the program
```

| option | |
|---|---|
| `-DRX_DEFINE="RX_WITH_UNICODE=0;RX_WITH_FULL_DFA=0"` | leave parts out, see below |
| `-DRX_SANITIZE=address,undefined` or `thread` | with the compiler's sanitizers (MinGW has none) |
| `-DRX_GUARD=ON` | stop on any access past an allocation or after a free, without them (`tests/guard.c`); slow: `-DRX_FUZZ=60` |
| `-DRX_WERROR=ON` | stop at warnings |

In your own CMake project `add_subdirectory(regex)` and `target_link_libraries(yours PRIVATE rx::rx)` are enough. Without CMake, compile all of `src/*.c`:

```sh
cc -std=c17 -O2 -march=x86-64-v2 -c src/*.c && ar rcs librx.a *.o       # on ARM without -march; programs need -pthread
```

Do not forget `-march=x86-64-v2` (or higher) on x86-64: without it many of the fast ways are left out. AVX2 is used where there is one in any case.

`.github/workflows/test.yml` builds and tests all this on GitHub.

On Windows there are also the scripts that this was developed with; the assembly stages of the pipeline and the comparison with Rust are only there:

```powershell
.\build.ps1                 # -> bin\rx.exe, build\c\*
.\build.ps1 -EmitAsm        # and the compiler baseline in build\asm (pipeline stage 1)
.\build.ps1 -FromBaseline   # build from that untouched assembly: the stage 1 gate
.\build.ps1 -FromAsm        # build from asm\*.s where a tuned file exists
.\build.ps1 -Sanitize       # trap on undefined behaviour
.\build.ps1 -Guard          # stop on any access past an allocation or after a free (tests\guard.c)
.\tests\run.ps1 [-Kind c|baseline|fromasm|san|guard] [-Seed n] [-Fuzz n]     # guard is slow: -Fuzz 60
.\build\c\bench.exe
.\build\c\cores.exe FILES [ms] [KB]       # rx_team_find with 1 to 16 threads; FILES: see tests\cores.c
.\tests\rust\run.ps1 [-Upstream dir] [-Seed n] [-Scale n]      # against the Rust crates; needs Rust
.\build.ps1 -Name small -Define RX_WITH_UNICODE=0,RX_WITH_FULL_DFA=0      # -> build\small: leave parts out
.\tests\builds.ps1 [-Only names]         # 25 such builds, and what can be tested of each
```

What can be left out, like the Cargo features of the crates, is in `src\rx_config.h`. Whatever includes the headers must
be compiled with the same switches as the library.

| switch, `RX_WITH_...` | default | |
|---|---|---|
| `UNICODE` | 1 | all Unicode tables; or one by one: `UNICODE_AGE`, `_BOOL`, `_CASE`, `_GENCAT`, `_PERL`, `_SCRIPT`, `_SEGMENT`, `_WORD_BOUNDARY`. Patterns that need a missing one do not compile |
| `ENGINES` | 1 | everything but the Pike VM, which can do all by itself; or one by one: `LAZY_DFA`, `FULL_DFA`, `ONEPASS`, `BACKTRACK`, `PREFILTER`. Only costs speed |
| `BATCH` | as `ENGINES` | the fast ways of `rx_next_batch`; without them it does the same, at the speed of `rx_next` |
| `THREADS` | as `STD` | the threads of `rx_team_find`, from Windows or pthreads; without them it uses the calling one |
| `LOGGING` | 0 | messages for `rx_set_logger`. Without it they leave nothing in the code |
| `AVX2` | 1 on x86-64 | literal searches and `rx_next_batch` with AVX2 where the processor has it, else SSE |
| `SIMD` | 1 | SSE on x86-64, NEON on 64-bit ARM. Without it, and on other processors, plain C does the same; then there is no `BATCH` and several literals are looked for more slowly |
| `STD` | 1 | 0: needs only `memcpy`, `memmove`, `memset`, `memcmp` and three memory functions that you provide |

`bin\rx.exe` is 432 KB with everything; with only the Pike VM and no tables it is 160 KB, stripped as well.

`tests\run.ps1` runs, in parallel:

| test | what it checks |
|---|---|
| `suite` | upstream's own test suite (`tests/testdata`, 1198 tests), each under 9 engine configurations |
| `features` | what holds in every build, whatever was left out; options read back; caches and engines used again; `RX_SHRINK`; escaping; messages |
| `vec` | each operation on vectors against a plain loop: the one part that differs from processor to processor |
| `unit` | error codes and positions, limits, groups, sets, replacement, splitting, escaping, Unicode classes, choice of strategy, lazy regexes and pools across threads |
| `automata` | that suite again on each engine by itself, with the spans of overlapping matches; upstream's literal extraction tests; AST and HIR printing; every NFA of the suite rebuilt by hand; accelerated tables against plain ones; damaged tables |
| `fuzz` | random patterns: every engine configuration, table and printed HIR against the plain Pike VM |
| `diff_python.py` | random patterns against Python's `re`, an independent backtracking engine; cases that take `re` over 2 s are skipped, and counted |

The 72 checks that `suite` skips are 8 tests of leftmost-first *overlapping* search, which upstream
only offers on its raw DFAs. `automata` runs them.

`tests\rust` asks this library and the Rust crates the same questions and compares the answers: syntax trees,
properties, literals, error messages, matches, groups, sets, overlapping matches, splitting, replacing, escaping,
every Unicode property, and how every codepoint is shown (`rx_show_bytes`). Half the cases are compiled with
`RX_SHRINK`, and one cache is used for all of them. The patterns are random, damaged ones of upstream's tests, and random syntax. The
released crates (regex 1.13.2, regex-syntax 0.8.12) have the tables of Unicode 16 and these are of Unicode 18,
so give it the checkout the tables came from with `-Upstream`: then there should be no differences. Known causes are listed with their number; one is a panic
in the Rust crate ("should find a match"), found with the set `(?i:ſ)`, `\b{end-half}`, `[\w--a]((?m:$)){2}`.

## How it works

| file | |
|---|---|
| `parse.c` | pattern -> HIR in one pass (upstream: AST, then translation); the AST is an optional by-product |
| `syntax.c` | building and printing HIR and AST, properties, Unicode helpers |
| `literal.c` | prefixes and suffixes every match must have |
| `unicode.c`, `unicode_tables.c` | codepoint classes, `\p{..}`, case folding; tables generated from upstream's |
| `word_tables.c` | the NFA states of the part of `\w` that is not ASCII; generated by `tools/gen_word.c` |
| `nfa.c` | HIR -> byte-based Thompson NFA, forward and reversed; UTF-8 is compiled into the automaton; building one by hand |
| `prefilter.c`, `simd.h` | SIMD search for up to 3 bytes, a literal, or several (Teddy); byte sets; Aho-Corasick |
| `batch.c`, `batch_simd.h` | `rx_next_batch` for simple shapes: 64 bytes of text at a time as bit masks |
| `team.c` | `rx_team_find`: one text, several threads |
| `strategy.c` | whether to search backwards from the end, or from a literal at the end or inside, instead |
| `dfa.c` | lazy DFA: forward finds where a match ends, reversed finds where it starts; or both at once, trying likely starts; skips with SIMD where few bytes matter |
| `table.c` | full DFAs, dense and sparse: building, minimizing, accelerating, saving, loading |
| `captures.c` | one-pass DFA and bounded backtracker: capture groups, faster |
| `pikevm.c` | Pike VM: the fallback for everything |
| `automata.c` | the rest of `rx_automata.h` |
| `util.c` | pools, one-time initialization, printing raw bytes, messages |
| `rx_config.h`, `rx_port.h` | what to build in; what the library needs from the C library |
| `rx_vec.h` | vectors of 16 bytes for SSE, NEON and plain C: all that depends on the processor, but for the AVX2 in `prefilter.c` and `batch.c` |
| `regex.c` | API, engine choice, iteration, replacement |

Capture groups: if the one-pass DFA can do it all, it does; or the DFA finds the match, then the one-pass DFA fills in the groups if the pattern
allows it, else the backtracker if the match is short enough, else the Pike VM.

The DFA gives up, and another engine takes over, when its cache thrashes, as upstream's does.

**Unicode `\b` next to characters that are not ASCII.** Upstream's DFA gives up there. Here the table says `ID_WIDE` when the next state
depends on such a character; the search then decodes it, looks up whether it is part of a word (`rx_word_bits`, a bit for each codepoint
below 0x10000) and goes on in a side table that has a column for each answer. Only `rx.h` does this: `rx_hybrid` and `rx_table` go
one byte at a time and still report `RX_GAVE_UP`. Text in Cyrillic or Chinese went from 17-39 to 91-195 MB/s with patterns that match most words.
The price: `\berror\b` on ASCII text is about 9% slower than before.

## Differences from upstream

Everything the three crates' public APIs can do has a counterpart, but for the list below. Checked against
their lists of public functions, upstream's test suite, and the crates themselves (`tests\rust`): on 2026-12-24,
1.01 million answers to 119,286 cases, without a difference that is not in this list. (An earlier version was
asked 174,534 cases, with the same result.)

- C names and C style: options in structs, status codes, caches passed by hand. Text and bytes share one
  API; `RX_BYTES` makes the difference.
- Compiled tables have a format of their own, not interchangeable with upstream's.
- Working small DFAs out in full is off unless asked for (`RX_FULL_DFA`), as in the `regex` crate, where it takes
  the feature `perf-dfa-full`. `regex-automata` by itself does it by default. Here it was no faster than the lazy
  DFA, and took longer to compile.
- 64-bit little-endian systems with GCC or clang; upstream runs anywhere. The vectors (`src/rx_vec.h`) are SSE and AVX2 on x86-64 and NEON on ARM, and
  plain C elsewhere. All measurements here are from Windows on x86-64; the speed on ARM has not been measured.
- Unicode 18, where the released crates have 16.
- Size limits count this library's bytes, so patterns near a limit may compile in one and not in the other.
- The one-pass DFA also takes `\b{start}`, `\b{end}` and their half forms.
- `minlen` ignores branches that never match; upstream then says there is no minimum.
- A class that spans the surrogates has two ranges, one on each side; upstream has one.
- Two upstream bugs are not reproduced: with a letter as line terminator, its full DFAs get `\b{start}` and the
  like wrong, or panic; and its Pike VM's anchored search for a set also reports matches that start later.
- `RX_SHRINK` gets there in another way than upstream's `shrink`, so NFAs differ a little in size (`\w` reversed: 579
  states here, 568 there, 1488 without). Measured with large classes, it took 6 to 10 times less time.
- The switches of `rx_config.h` are not one to one the Cargo features. `perf-inline` and `perf-cache` have no
  counterpart: the first is up to the compiler flags, and caches are passed by hand. Messages have texts of their own.

## Many matches at once

When matches are short, most of the time of `rx_next` goes into starting and ending each search. `rx_next_batch` does not search one match
after the other: 64 bytes of text become masks that say which bytes belong to a set, and where matches start and end follows from a few
operations on those. `rx_describe(re).batch` (and the log) says which shape a pattern was found to have:

| shape | like | |
|---|---|---|
| `run` | `\w+`, `[^,]+`, `[a-z]{2,}`, `\w{5,30}` | one class, repeated, greedy; at least 1 to 64 times |
| `word` | `[a-z_]\w*`, `[A-Z][a-z]+` | an ASCII class, then any number of another, or at least so many (from 2 on only if the two have nothing in common) |
| `between` | `"[^"]*"`, `"\w+"`, `\{[^{}]*\}` | from one ASCII byte to another that may not be between them |
| `fixed` | `\d{4}-\d{2}-\d{2}`, `\w\d`, `a.c` | at most 32 characters, of at most 4 different classes |
| `pair` | `(\w+)=(\w+)` | two runs of the same class around one byte |
| `words` | `error`, `timeout\|failed`, `(?i)session`, `\berrors?\b`, `gr[ae]y` | at most 64 words of at most 32 bytes, all told; `\b` before and after |
| `phrase` | `error \w+`, `"name": "[^"]*"`, `id=(\d+)`, `error.*` | such words, `\b` before, then one class with `+` or `*`, greedy, then perhaps one ASCII byte that is not in it |
| `chain` | `error (\w+) (\w+)`, `\w+@\w+\.com`, `"id": \d+, "name": "[^"]*"`, `(?:GET\|POST) +\S+ [0-9]{3}`, `error.*timeout`, `"name".*?"url"`, `[a-z_]\w*\s*\(`, `(\w+)\s*=\s*([^;]+);` | up to 16 parts, each at most 64 words or a run of one class with any limits; it may begin with several runs that have nothing in common, but has some word |
| with `\b` | `\b\w+\b`, `\b[A-Z]\w*\b`, `\b\w{5,8}\b`, `\b(?:ERROR\|WARN)\b.*` | one of these, with `\b` around it in most cases (see below) |
| `none` | everything else | as fast as `rx_next` |

Groups may be anywhere in these, but with `words` only around all of it, and in the words of a `phrase` only if there is one word. Sets have no shape. Longer patterns that begin with a literal have none
either where the literal search is faster. Where masks cannot tell, as in `fixed` at a member that is not ASCII, the engines look at that part of the text, and at more and more if
it goes on like that: so `\w\d` on Cyrillic text is as fast as with `rx_next`, or up to 12% slower (`a.c`). A rare first letter, as in `x[a-z]+`, can also be slower than with `rx_next` (0.76 in one case).

Limits are cheap: a run of at least n is what is left of a mask after shifting it n - 1 times and keeping what is in all; so short runs need no branch. Only if there are characters
outside ASCII are they counted, for each match.

Batches of 256 against `find_iter` of the crate (which has no batches), MB/s on one core, medians of runs in turns as below:

| case | pattern | C | Rust | C / Rust | C / Rust, SSE only |
|---|---|---:|---:|---:|---:|
| batch, words ascii | `(?-u)[a-z]+` | 2096 | 113 | 18.9 | 13.5 |
| batch, \w+ | `\w+` | 1939 | 93 | 20.9 | 13.7 |
| batch, \w+ on unicode | `\w+` | 930 | 99 | 9.2 | 7.5 |
| batch, identifiers | `[A-Za-z_][A-Za-z0-9_]*` | 2313 | 131 | 17.5 | 11.1 |
| batch, quoted | `"[^"]*"` | 3404 | 278 | 12.2 | 6.8 |
| batch, strings | `'[^']*'` | 9032 | 511 | 17.5 | 7.4 |
| batch, braces | `\{[^{}]*\}` | 4638 | 355 | 13.0 | 4.7 |
| batch, dates | `\d{4}-\d{2}-\d{2}` | 6237 | 1044 | 6.0 | 2.1 |
| batch, hex | `[0-9a-f]{8}` | 14523 | 759 | 19.1 | 4.7 |
| batch, pairs, captures | `([a-z]+) ([a-z]+)` | 1412 | 97 | 14.7 | 10.2 |
| batch, key.value | `\w+\.\w+` | 12874 | 4335 | 3.0 | 1.0 |
| batch, \w{5,30} | `\w{5,30}` | 2391 | 171 | 13.9 | 9.1 |
| batch, \w{5,} unicode | `\w{5,30}` | 836 | 185 | 4.6 | 3.9 |
| batch, [a-z]{4,} | `[a-z]{4,}` | 3208 | 136 | 23.1 | 15.2 |
| batch, Capitals | `[A-Z][a-z]+` | 3655 | 354 | 10.2 | 5.8 |
| batch, quoted \w+ | `"\w+"` | 2320 | 710 | 3.3 | 2.0 |
| batch, \w\d | `\w\d` | 4401 | 286 | 15.7 | 7.6 |
| batch, connection | `connection` | 10678 | 7287 | 1.5 | 1.2 |
| batch, real word | `matches`, in real files | 13788 | 10278 | 1.3 | 1.0 |
| batch, 4 words | `timeout\|warning\|error\|failed` | 5062 | 1179 | 4.3 | 3.3 |
| batch, 3 bounded | `\b(?:timeout\|error\|in)\b` | 1676 | 532 | 3.2 | 2.8 |
| batch, (?i)session | `(?i)session` | 9860 | 1661 | 5.9 | 4.9 |
| batch, (?i) unicode | `(?i)session` | 9513 | 2549 | 3.7 | 2.5 |
| batch, \berror\b | `\berror\b` | 9537 | 3213 | 3.0 | 2.4 |
| batch, errors? | `errors?` | 8165 | 3379 | 2.4 | 1.7 |
| batch, [ab] | `[ab]` | 4143 | 2226 | 1.9 | 1.5 |
| batch, absent | `Sherlock Holmes` | 49345 | 40960 | 1.2 | 0.9 |
| phrase, error \w+ | `error \w+` | 7875 | 2458 | 3.2 | 2.9 |
| phrase, 3 words \w+ | `(?:error\|warning\|failed) \w+` | 3606 | 622 | 5.8 | 5.0 |
| phrase, (?i)error \w+ | `(?i)error \w+` | 8271 | 1527 | 5.4 | 4.8 |
| phrase, (?i)session \w+ | `(?i)session \w+` | 7680 | 1359 | 5.7 | 5.1 |
| phrase, error.* | `error.*` | 7387 | 990 | 7.5 | 6.1 |
| phrase, 2026-\d+ | `2026-\d+` | 6910 | 1374 | 5.0 | 4.4 |
| phrase, name | `"name": "[^"]*"` | 9186 | 2531 | 3.6 | 3.2 |
| phrase, id | `"id": \d+` | 11432 | 3847 | 3.0 | 2.5 |
| phrase, https | `https://[^"]*` | 10153 | 1961 | 5.2 | 4.4 |
| phrase, text | `"text": "[^"]*"` | 3307 | 562 | 5.9 | 5.2 |
| phrase, error \w+ on unicode | `error \w+` | 8271 | 3710 | 2.2 | 2.0 |
| phrase, error.* on unicode | `error.*` | 5165 | 1292 | 4.0 | 3.7 |
| phrase, name = \S+ | `name = \S+`, in real files | 13248 | 1439 | 9.2 | 7.1 |
| phrase, absent | `Sherlock \w+` | 51718 | 40682 | 1.3 | 0.9 |
| chain, error (\w+) (\w+), groups | `error (\w+) (\w+)` | 4804 | 1196 | 4.0 | 3.8 |
| chain, 3 words [a-z]{5,} | `(?:error\|warning\|failed) [a-z]{5,}` | 2435 | 769 | 3.2 | 3.0 |
| chain, id, name, groups | `"id": (\d+), "name": "([^"]*)"` | 6285 | 1158 | 5.4 | 4.7 |
| chain, url | `"url": "https://[^"]*", "tags"` | 8097 | 1776 | 4.6 | 3.7 |
| chain, email, groups | `(\w+)@(\w+)\.com` | 34183 | 14305 | 2.4 | 2.0 |
| chain, date \w+, groups | `(\d{4})-(\d{2})-(\d{2}) (\w+)` | 1480 | 454 | 3.3 | 2.8 |
| chain, call | `\w+\(\w+\)`, in real files | 9504 | 768 | 12.4 | 8.2 |
| chain, error on unicode, groups | `error (\w+) (\w+)` | 4688 | 1842 | 2.5 | 2.3 |
| chain, absent | `Sherlock \w+ [a-z]+` | 52825 | 37349 | 1.4 | 1.0 |
| gap, absent | `error.*kangaroo` | 43828 | 2015 | 21.1 | 13.8 |
| gap, name, url | `"name".*?"url": "https://[^"]*"` | 1546 | 288 | 5.9 | 5.0 |
| gap, name = .*word | `name = .*word`, in real files | 12424 | 2827 | 4.4 | 3.1 |
| gap, date .*timeout | `\d{4}-\d{2}-\d{2} .*timeout` | 970 | 301 | 3.2 | 2.5 |
| gap, (?i) | `(?i)error.*timeout` | 2740 | 1061 | 2.5 | 1.9 |
| gap, name, text | `"name": ".*?", "text"` | 2330 | 1232 | 2.0 | 1.3 |
| gap, error.*timeout | `error.*timeout` | 2637 | 1383 | 1.7 | 1.5 |
| gap, error.*?timeout | `error.*?timeout` | 2565 | 1624 | 1.6 | 1.2 |
| gap, 3 words | `error.*cache.*peer` | 2462 | 1878 | 1.2 | 0.9 |
| last, 2 \w+ absent | `(\w+) (\w+) kangaroo` | 41040 | 578 | 71.8 | 48.4 |
| last, \d+ \w+ error | `\d+ \w+ error` | 2525 | 559 | 4.5 | 3.1 |
| last, json url | `"\w+": "\w+", "url"` | 4434 | 1458 | 3.0 | 1.6 |
| last, date error | `\d{4}-\d{2}-\d{2} error` | 2826 | 1041 | 2.8 | 2.1 |
| last, 2 \w+ error | `(\w+) (\w+) error`, frequent | 1980 | 437 | 4.8 | 1.8 |
| last, date absent | `\d{4}-\d{2}-\d{2} kangaroo` | 40564 | 28669 | 1.5 | 1.0 |
| last, 3 \w+ error | `(\w+) (\w+) (\w+) error`, frequent | 1985 | 460 | 4.3 | 2.3 |
| last, call sizeof | `\w+\(\w+, sizeof`, in real files | 29392 | 28611 | 1.1 | 0.7 |
| masks, \w+ \d+ | `\w+ \d+`, absent | 5478 | 562 | 9.4 | 3.8 |
| masks, 2 \w+ and ( | `(\w+) (\w+)\(`, absent, in real files | 4115 | 565 | 7.5 | 3.3 |
| masks, 3 \w+ | `(\w+) (\w+) (\w+)` | 414 | 139 | 2.8 | 2.5 |
| masks, unicode | `(\w+) (\w+) error`, frequent | 811 | 500 | 1.7 | 1.2 |
| masks, json number | `"(\w+)": (\d+)` | 1017 | 1135 | 1.1 | 0.7 |
| bound, \b\w+\b | `\b\w+\b` | 1216 | 95 | 13.0 | 9.7 |
| bound, \b\w{5,8} | `\b\w{5,8}\b` | 1854 | 186 | 10.0 | 6.9 |
| bound, \b[A-Z] | `\b[A-Z]\w*\b`, in real files | 3683 | 99 | 40.2 | 19.0 |
| bound, hex | `\b0[xX][0-9a-fA-F]+\b`, in real files | 41040 | 24658 | 1.7 | 1.2 |
| bound, error.* | `\b(?:error\|failed)\b.*` | 3054 | 348 | 8.1 | 6.2 |
| bound, 2 spaces | ` {2,}`, in real files | 14826 | 9038 | 1.6 | 0.7 |
| call, [A-Za-z_] | `[A-Za-z_]\w*\s*\(`, in real files | 9239 | 4975 | 1.9 | 1.7 |
| call, 2 words | `(\w+)\s+(\w+)\s*\(`, in real files | 8987 | 3484 | 2.6 | 2.2 |
| call, x = | `\b(\w+)\s*=`, in real files | 933 | 500 | 1.8 | 1.9 |
| call, type x = ...; | `(\w+)\s+(\w+)\s*=\s*([^;\n]+);`, hardly any `;` | 42367 | 44573 | 1.0 | 0.8 |
| call, x = to \n | `(\w+)\s*=\s*([^;\n]+)`, in real files | 532 | 223 | 2.4 | 2.4 |
| call, in a log | `(\w+)\s*\(`, hardly any | 46142 | 43330 | 1.0 | 0.9 |
| call, word error | `\w+\s+error`, in real files, hardly any | 31799 | 26412 | 1.3 | 0.9 |
| list, 20 words | 20 frequent words | 1427 | 63 | 17.2 | 15.2 |
| list, 10 words | 10 frequent words | 1977 | 258 | 6.1 | 5.4 |
| list, \b 12 | `\b(?:12 words)\b` | 1402 | 113 | 10.0 | 9.3 |
| list, (?i) 12 | `(?i)` and 12 words | 1395 | 167 | 9.6 | 9.1 |
| list, 12 on unicode | 12 words | 2434 | 232 | 10.9 | 8.8 |
| list, 12 \w+ | `(?:12 words) \w+` | 939 | 120 | 7.6 | 6.2 |
| list, json fields | `"(?:id\|name\|...)": `, 10 names | 4282 | 634 | 6.3 | 4.9 |
| list, 49 names, 1 | 49 names that do not occur, and `timeout` | 5471 | 871 | 6.7 | 4.7 |
| list, C words | 15 words, in real files | 1300 | 612 | 2.3 | 2.0 |
| list, 50 absent | 50 names | 12505 | 9206 | 1.4 | 0.7 |
| list, codes, absent | `E1001\|E1002\|...`, 20 | 47340 | 47340 | 1.0 | 0.9 |
| list, 10 absent | 10 names | 12494 | 15558 | 0.8 | 0.4 |
| batch, email, no shape | `[a-z0-9.]+@[a-z0-9.]+\.[a-z]{2,4}` | 22502 | 22562 | 1.0 | 0.9 |

The rows `gap`, `last`, `masks`, `bound`, `call` and `list` were measured later than the others, on 2026-12-26, with the laptop running more slowly: compare ratios, not speeds. Until then the last column of `gap`, `last` and some of `list`
was wrong: it had the ratio to the version before.

So it is about 10 times as fast or more where matches are frequent and the pattern is simple, and not elsewhere: a pattern that is searched for by a rare byte or literal already
goes at a speed that is close to what memory and vectors allow, in Rust too.

`words` marks where a word can begin, by its three rarest bytes, or by the first three of each as Teddy does, and compares those places in full without leaving the
loop; that is what `rx_next` loses time with. `(?i)` lets `s` and `k` also be U+017F and U+212A: what could have one of those in it is left to the engines. Where the words
do not occur, it is no faster than before.

Up to 8 words have a bit each in those tables. More, up to 64, are dealt into 8 groups, each word to where it lets the least more through, and three tables of 64-bit masks by the first three bytes then tell
which words it can be: mostly one, or none. The lowest bit is the one to prefer. That too is a function of its own. If all begin with the same byte, that is searched for where there was none for a while. With more than 64,
or a nesting of more than 12 levels, there is no shape. Lists of 10 to 20 words that do not occur are where Rust is still ahead. Tried for those, and slower: 256 bytes at a time. When this was added, `error (\w+) (\w+)` and
`"id": \d+, "name": "[^"]*"` lost about 6%, the others nothing that can be told from noise.

`phrase` finds words in the same way and then looks for the end of the run, a vector at a time. The last run is remembered: what begins within it ends there too, so a text full
of `a<` takes `a<[^>]*>` no longer than with `rx_next`. Not such a phrase: `[a-z]{2,}` or anything lazy as the run, or more than one byte after it. It is a function
of its own (`noinline`): as a part of the one for the other shapes, it made `words` slower by a tenth.

`\b` at the start or the end of a pattern mostly says nothing that is not so anyway: `\w+` ends where a word ends, and the first one found begins where a word begins. Then it is left out, and matters only
where a search starts or stops within a word (`skip`, `tail`). Else it is looked at for each match that was found (`edges`), which is right only if there is no other way to match there; so not after a lazy
run or a gap, or before a run that can be empty. `\b\w{5,8}\b` is searched for as `\w{5,}`, and longer ones are dropped. That made such patterns 4 to 13 times as fast as before, and ` {2,}`, which now goes past blocks that
have only short runs, 3.8 times (it was slower than Rust). Rust is measured with `find_iter`, one thread, as everywhere here. Without a shape is still `\b[\w.-]+@`. After a byte that is not UTF-8, `\b` sees
the character before it, as in Rust, so a run can begin where `\b` does not hold (`word_bounds()` in `tests/features.c`).

Calls and assignments, `\w+\s*\(` or `(\w+)\s*=\s*([^;]+);`, are chains with several runs before the first word: from that the search goes back over each (`runs_start`), which needs one way for that too
(`one_way_back`). In `\s*[^;]+` the second run can have in it what the first has. The first takes all it can, and gives back a character only if nothing would be left for the second (`give_back`). `[a-z_]\w*\s*\(` is searched for as `\w+\s*\(`, and
begins at the first character in that run that can be the first. Measured with 21 such patterns on other texts than the table's: on C source 1.2 to 6.8 times as fast as before, and no faster where they hardly occur; on logs 0.9 to 1.6 times; 2.6 times as fast as Rust on average, before 1.4.
Where attempts keep failing and the pattern needs a second byte that is more than 4 KB away, as `;` in `(\w+)=(\w+);`, the search goes there (`far_off`, `before_other`); without that, such a pattern was 20 times slower on a text with many `=` and hardly any `;`.
Tests make that distance shorter with `rx_far_off`.

`chain` is for what has only one way to match: what follows a run must not be able to begin with a member of it, unless the run has a fixed length, or words follow that it can have in it too (a gap, see below). The search finds the first word as `words` does, goes back over a run before it, and follows the parts after it. If there is a rare byte in a later part, it
jumps from one of those to the next as long as that pays. What came after a run and did not match is not tried again from within the same run. Where many attempts fail close together the engines
take over for a while, so such a pattern is about as fast as with `rx_next`.

Before that, if 16 attempts fail within 16 KB, the longest word after the first is looked for instead (`seek`), as in `\d{4}-\d{2}-\d{2} error` or `(\w+) (\w+) error`. From where it is the search goes back over what has to
come before it (`behind`), at most 256 bytes, as the same text could otherwise be looked at for every such word, and goes on from there only if that can be a match. If the word is rare that is as fast as searching for the word;
if it is frequent, there is little to gain, and masks take over (see below). Not done from the start, as that made `\w+: \w+ timeout` 12 times slower: there `: ` is rare, and the word is not. `"id": \d+, "name": "[^"]*"` lost 6 to 8% with this, others at most 5%, which is mostly noise.

Where attempts are close together, as with `(\w+) (\w+) error` or `\w+ \d+` in plain text, `masked` finds all places where the first parts can end at once: up to 4 KB of text become one mask for each class or letter, all possible
starts go through them together, with a shift for a letter and an addition with carry for a run, and only from the ends that are left it goes back to where they begin. That is for single words, runs without
a limit and runs of a fixed length; what follows is checked as before. It begins after 16 attempts if they were closer together than the masks for that pattern cost (`worth`), and stops where there is little to find;
from one batch to the next that is remembered in the cache. Compared with before: 3.5 for `(\w+) (\w+) error`, 7.5 for `\w+ \d+` that does not occur, 1.4 for `(\w+) (\w+) (\w+)`, where nearly every attempt matches and
going back takes most of the time, 1.3 for JSON; `error (\w+) (\w+)` lost 5 to 7%. With SSE masks take longer, so it begins later: 1.7 to 3 for the first two, but `"(\w+)": (\d+)` runs at 0.7 to 0.9 of what it did. Tests set
`rx_masks_after` to 1, which means always (`by_masks()` in `tests/features.c`).

Where the engines take over, they have to start where the run before the first word begins, not where the last attempt failed (`resume`). At first they did not, and `[a-z]+ error` lost the beginning of a match such as
`errorerrorerror error` if the run was long (`long_starts()` in `tests/features.c`).

When `chain` was added, `phrase` lost about 3%.

In a gap, as in `error.*timeout`, the words after the run are looked for from its end backwards, or with `.*?` from its start on, until what follows them matches as well. For short gaps
the end and the words are found together, in the same 64 bytes. From where on all failed in a run is remembered, and so is where the run ends, so no text is looked at over and over: the time
grows with the length of the text, not its square (`long_gaps()` in `tests/features.c`). The longest words after a gap are searched for first, and the search goes back from there to where a match could
begin, as long as that pays. The run may need at most 12 characters and have no upper limit, and the words after it may not have `s` or `k` with `(?i)`. Slower than before: `"name": ".*?", "text"` (0.8), `\[.*\]` (0.9), and `error.*timeout\d` in a text full of
`error timeout ` without a digit (0.6, and 0.7 of Rust). The worst made-up cases, where something could match at nearly every byte and never does, run at about 10 MB/s.

While text without matches is skipped, U+017F and U+212A are looked for too if `(?i)` lets `s` or `k` be those. At first they were not, and `(?i)session` missed such matches after 512 bytes
without any. Looking for them costs those patterns 5 to 9%.

`fixed` moves the mask of each character to where the match ends, four at a time in an AVX2 register. For at most two classes with at most 8 characters
each there is code without inner loops (`rx_batch.fours`). Both together made dates 1.7 and hex 2.3 times as fast. With SSE, dates gained 8% and hex lost 9%. Tried for dates, and slower:
writing one or two matches without a branch on how many there are.

`rx_find_far` must stay out of GCC's sight (`noipa`): it ends with `vzeroupper`, and with `-fipa-ra` GCC 16.1 kept AVX registers across the call,
which gave wrong matches in builds with link-time optimization only.

Calls that were there before lose up to 2-4% on short matches in a program that also uses `rx_next_batch`, with link-time optimization. Two cases, `email` and
`real, literal`, lost 8-9%. When dates got faster in batches, `date, spans` and `date, captures` with `rx_next` lost 11-13%, though the functions they use were compiled to the same
size and only moved; with the next change they were back. `-falign-loops=32` also brought them back, but cost `quoted, captures` 12%, so it is not used. The table below is from before.

## Several cores

`rx_team_find` cuts a text into pieces of 32 to 256 KB. A thread that takes one searches it as if no match went across its start, which is a guess. Then it
waits until it is known where the search is after the piece before, and if that is past the start, it searches from there until both agree. So a
wrong guess costs time, never a match. What a guess cannot tell, such as whether a `<` is ever closed, is left until that is known, and what is then found out holds for all
pieces it goes across: a text full of `<` without an end takes no longer than with one thread.

It splits patterns with one of the shapes above, and those without empty matches whose matches are at most 4000 bytes long; also sets of those. `rx_describe(re).splits` says so.
Not split either is a `phrase` with a byte at its end where one word can be found within another, as in `(?:a|ab)[^b]*b`, nor a `chain` that has a run without a limit and can have a
line end in it, as `"id": \d+, "name": "[^"]*"` can, nor most patterns with a `\b` at the end, as `\b\w+\b`: a piece could stop within a word. Other chains are: `error (\w+) (\w+)` with 8 threads is about 5.8 times as fast as with one, and 17 times as fast as Rust with one.
The others, such as `[a-z.]+@[a-z.]+\.com`, are searched by the calling thread alone, as are texts below 64 KB. There are no groups: `rx_captures` from the start of a match on finds them.
Where a piece may begin within quotes, as with `"[^"]*"`, both cases are guessed, which costs half the speed. Each thread keeps the memory for the matches of a piece: 24 bytes each, at most 12 MB.
If there is none, the threads take turns.

MB/s on 64 MB of text (8 cores, 16 threads), medians of 5 rounds in turns; `build\c\cores.exe` measures it. The crate has no such call and runs on one core here; a Rust program could split its text by itself.

| pattern | Rust, 1 thread | 1 | 4 | 8 | 16 | 8, all into one array | 8 threads / Rust |
|---|---:|---:|---:|---:|---:|---:|---:|
| `\d{4}-\d{2}-\d{2}` | 1104 | 6272 | 22746 | 38498 | 48503 | 31484 | 34.9 |
| `\w+` | 110 | 2001 | 7610 | 12751 | 13984 | 5986 | 115.9 |
| `[A-Za-z_][A-Za-z0-9_]*` | 153 | 2352 | 8798 | 14688 | 18444 | 8877 | 96.0 |
| `"[^"]*"` | 421 | 3460 | 6785 | 12015 | 14625 | 11242 | 28.5 |
| `"\w+"` | 755 | 2272 | 9010 | 15023 | 23023 | 14596 | 19.9 |
| `\{[^{}]*\}` | 369 | 4546 | 18010 | 30236 | 40647 | 29937 | 81.9 |
| `[0-9a-f]{8}` | 768 | 10516 | 35858 | 53092 | 57599 | 53126 | 69.1 |
| `\w+\.\w+` | 4073 | 10282 | 33953 | 50740 | 56418 | 50209 | 12.5 |
| `connection` | 5716 | 8092 | 28678 | 47447 | 58780 | 42925 | 8.3 |
| `(?i)session` | 1561 | 7439 | 27492 | 44523 | 55102 | 40393 | 28.5 |
| `timeout\|warning\|error\|failed` | 1113 | 4175 | 15823 | 27049 | 37281 | 23803 | 24.3 |
| `\berror\b` | 2862 | 7177 | 26786 | 44790 | 55457 | 40684 | 15.6 |
| `error \w+` | 2091 | 6579 | 18797 | 33452 | 52585 | 32479 | 16.0 |
| `error.*` | 920 | 5860 | 18143 | 32136 | 51409 | 31040 | 34.9 |
| `"name": "[^"]*"` | 2185 | 7379 | 21362 | 37173 | 55683 | 35818 | 17.0 |

What limits it is the memory for the fast ones, and that 16 threads share 8 cores. Short texts gain little: at 64 KB 8 threads are about 1.2 times as fast as one and 16 no faster; at 256 KB 8 are about 3 times as fast.

## Tuning candidates (pipeline stage 2)

Nothing is tuned by hand, and `asm/` does not exist: see "Tried" below. Baseline, gcc 16.1 -O2 -march=x86-64-v2, 2026-12-25,
`bench.exe` on 4 MB of text: log-like, unless the name says otherwise. `quoted` and `braces` are on JSON, `real` on
the files of `tests\testdata`, and `lines` asks of every log line by itself whether it matches, or which of a set do
(finding the lines is not timed; it was until 2026-12-25, which made Rust look better there, as its `memchr` is faster than the C library's). Both programs look at where
each match starts: until later that day the Rust one only counted, for which its crate finds no more than the ends:

| case | C, MB/s | Rust, MB/s | C / Rust |
|---|---:|---:|---:|
| literal, absent | 48601 | 41000 | 1.23 |
| literal, common | 6308 | 6201 | 1.01 |
| scan, no match | 57773 | 58335 | 0.99 |
| words, ascii | 291 | 118 | 2.46 |
| words, unicode class | 230 | 99 | 2.33 |
| words, unicode text | 210 | 104 | 2.02 |
| lines, set of words | 550 | 284 | 1.96 |
| alternation | 1428 | 1030 | 1.40 |
| alternation, 40 | 1687 | 1263 | 1.33 |
| suffix | 711 | 629 | 1.13 |
| ignore case | 2725 | 1569 | 1.73 |
| email | 26068 | 23341 | 1.11 |
| email, pike vm | 39 | 33 | 1.19 |
| word boundary | 3708 | 2783 | 1.34 |
| date, spans | 1559 | 1096 | 1.44 |
| date, captures | 813 | 722 | 1.15 |
| quoted | 652 | 287 | 2.26 |
| quoted, captures | 3515 | 1479 | 2.39 |
| braces | 1804 | 365 | 4.91 |
| rest of line | 3323 | 932 | 3.57 |
| real, identifiers | 294 | 142 | 2.08 |
| real, strings | 4033 | 536 | 7.46 |
| real, comments | 6134 | 1207 | 5.03 |
| real, assignments | 581 | 494 | 1.18 |
| real, literal | 10977 | 9638 | 1.12 |
| lines, unanchored | 2742 | 1659 | 1.69 |
| lines, anchored | 4137 | 2751 | 1.51 |
| lines, literal | 5561 | 3777 | 1.44 |
| lines, set of 8 | 478 | 244 | 1.93 |
| lines, set, rare | 2751 | 992 | 2.78 |
| pairs, captures | 318 | 103 | 3.07 |
| fields, captures | 410 | 373 | 1.11 |

Rust is the regex crate 1.13.2 with its default features, rustc 1.101, `-C target-cpu=x86-64-v2`, LTO
(`tests/rust/bench`). MB/s are the best of 7 runs, the ratio is the median of runs in turns on one core. Both
use AVX2 for literals when they find it at run time. 

Compiling, in us, the best of 6000: `hello` 1.1 (Rust 2.6), `\d+` 7 (40), `(?i)session` 18 (114), `\w+` 27 (238),
`(\d{4})-(\d{2})-(\d{2})` 40 (260), `\p{L}+` 61 (211), `[\w.-]+@[\w.-]+` 89 (590). The part of `\w` that is not ASCII comes as
ready-made states (`word_tables.c`, 15 KB), and a Unicode class that a pattern has several times is built once and then copied.
Other large classes, such as `\p{L}`, are built from their ranges each time.

First search with a new cache, and memory in KB of the regex and of its cache after 4 MB of text (Rust in brackets): `hello` 0.35 us (0.24),
13 and 2 (3 and 0); `\d+` 1.5 us (7.7), 13 and 28 (11 and 13); `\w+` 2.1 us (31), 91 and 83 (60 and 48);
`[\w.-]+@[\w.-]+` 13 us (40), 236 and 188 (154 and 105); `(\d{4})-(\d{2})-(\d{2})` 4 us (12), 284 and 109 (267 and 53). Caches grow with
what the text asks for; before, they took 4 to 7 MB of address space at once. The price is that the table of the lazy DFA can move,
so searches look it up again after each new state; on very short matches that seems to cost up to 4%.

**Large sets and hard patterns** were compared with Rust too (10 to 3000 patterns; alternations; counted repeats). A row of the
Pike VM has the slots of one pattern, not of all: the cache of a set of 3000 went from 3-4 GB to 4 MB. Sets were at least 1.5
times as fast as in Rust, mostly 2 to 12. With `rx_next`, Rust is ahead on a plain alternation of 10 words (3610 MB/s, here 3086); with `rx_next_batch` it is not if they occur. 

**Patterns in groups.** A DFA for many patterns like `a.*b` needs a state for every combination of those that have begun. When it
gives up for that, `regex.c` deals the patterns into 8 or 16 groups with a lazy DFA each (`rx_dfa_part`: the same NFA, but only the
starts of some patterns, and only the byte classes those need), and splits groups that still give up, to 64 at most. `rx_which`
puts together what the groups find; `rx_find` and the rest take the leftmost match, and let each group look for starts no further than the best
so far. 100 such patterns went from 4 to about 125 MB/s, 1000 from 0.2 to about 50 (Rust 2.5 and 0.2), once the states are known; the first pass
over a text is slower. The DFA for all is tried again after 256 KB, then 512, and so on. Where even groups of one pattern need very many
states and cannot be split further, they clear their caches as often as it takes: still faster than the Pike VM, but only 0.4-0.6 MB/s. Only an anchored search for one pattern of the set goes to the Pike VM when the DFA for all gives up.
New states are cheaper to find since what each byte leads to from the starts of all patterns is worked out once (`know_starts`): that made the first pass up to 3.7 times as fast.

This laptop's clock changes: the same binary gives half or twice these numbers at other times. Only compare builds by
running them in turns.

1. **`rx_dfa_fwd` / `rx_dfa_rev` scan loops.** Each byte waits for the load before it, so what counts is that nothing else is in
   that chain. gcc added state and class before every load; `rx_follow` adds the class to the table's address instead, which
   needs no waiting (6 cycles a byte became 5: up to 1.17 times as fast, the full DFA up to 1.33). Little is left to win by hand.
   Runs of one match state do not wait for each lookup at all.
   Since then two things were added, also in C. States that at most three bytes lead out of (and perhaps all that are not
   ASCII), as in `"[^"]*"`, are left by a SIMD search, and no more once that turns out to win only a few bytes at a time.
   And `rx_dfa_hop` tries the places a match can start at, so that there is no need to go back for the start; it looks
   at 64 bytes in vain at most per search, then the two passes take over. It keeps account of what that wins and costs, and
   pauses when it does not pay: up to twice as fast on `(?i)` with 10 words, 1.2 times on `\w{5,30}\s`.
2. **Short texts**: `rx_is_match` has a scan of its own, `rx_dfa_has`, that keeps no positions.
   **Sets** skip to the literals that matches start with if every pattern has some, which pays when hits are rare; when they are
   frequent, most of the time goes into starting again after each.
3. **Skipping** looks at 16 bytes in place before it calls the search with wider vectors, so short skips pay too (`quoted`: 1.5
   times as fast). The same change to the table address made no difference to the one-pass DFA, and was dropped there.
4. **Captures**: `rx_onepass_hop` finds the match and its groups in one pass, when a prefilter leads to the start or it is
   near; otherwise the DFA goes first, which measured faster, probably as the groups can then be placed while the next match is already being looked for. Having the
   match entries in the rows of the one-pass table was tried and dropped: one more cache line for every state.

**Runs.** The end of a word is hard for the processor to guess. States that lead back to themselves on a set of ASCII bytes, as in `\w+`, get
that set as 16 bytes for `pshufb` (`rx_run_exits`), in the lazy DFA after 64 visits (`make_run`), in the one-pass DFA at once; then 16 bytes are looked at in one go.

**Tried: tuning by hand** (pipeline stage 2), 2026-12-25. As assembly files, and so without link-time optimization, `dfa`, `regex` and `prefilter`
lose up to 6-13% on some benchmarks; `captures` loses nothing. Its baseline showed calls of `memset` and `memcpy` for two or four slots, and a lookup per byte to
find that there are no assertions; both were fixed in the C (pairs 1.24, quoted captures 1.19 times as fast). What was left, a reload of the
table's address for each byte and a load done twice, was then taken out by hand: no difference in two runs of 9 rounds, so that was dropped.

Tried and dropped: a profile-guided build (up to 1.2 times as fast where matches are literals, nothing much elsewhere; a
shorter path for literals in C gave more) and `-O3` (up to 1.2 on some, a little slower on others; measured before
the changes above). An iterator that remembers hits of the last vector was not written: what it was for is mostly gained.

## Regenerating the generated files

```powershell
python tools\gen_unicode.py <checkout of rust-lang/regex>   # src/unicode_tables.c
$src = (Get-ChildItem src\*.c | Where-Object Name -notin 'nfa.c', 'word_tables.c').FullName       # after the first, or a change of nfa.c
gcc -O2 -march=x86-64-v2 -Isrc -DRX_NO_WORD_TABLES tools\gen_word.c @src -o build\gen_word.exe
.\build\gen_word.exe src\word_tables.c
python tools\gen_suite.py                                   # tests/suite_data.h, from tests/testdata
```

## License

MIT (`LICENSE`). Derived from rust-lang/regex, which is MIT or Apache-2.0: https://github.com/rust-lang/regex/blob/master/LICENSE-MIT. The tables in
`src/unicode_tables.c` are made from data of Unicode, Inc., see https://www.unicode.org/license.txt.

## Support

If this is useful to you: [buy me a coffee](https://buymeacoffee.com/wingosto).
