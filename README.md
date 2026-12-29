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

`rx_next` finds matches ahead by itself where that is faster, so the text must stay as it is until the last one. Faster still is to ask for many at once:

```c
rx_match m[256];
for (size_t k; (k = rx_next_batch(re, c, &it, m, 256, NULL, 0)); ) for (size_t i = 0; i < k; i++) use(m[i].start, m[i].end);
```

It gives what `rx_next` gives, for every pattern; instead of `NULL, 0` it can fill in groups too. It is made for
patterns of a few simple shapes: see "Many matches at once". 0 means that there are no more matches; fewer than 256 does not. Ask for at least 64 at a time.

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

How fast it is, also compared with the Rust crate: [BENCH.md](BENCH.md).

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
one byte at a time and still report `RX_GAVE_UP`.

**Patterns in groups.** A DFA for many patterns like `a.*b` needs a state for every combination of those that have begun. When it
gives up for that, `regex.c` deals the patterns into 8 or 16 groups with a lazy DFA each (`rx_dfa_part`: the same NFA, but only the
starts of some patterns, and only the byte classes those need), and splits groups that still give up, to 64 at most. `rx_which`
puts together what the groups find; `rx_find` and the rest take the leftmost match, and let each group look for starts no further than the best
so far. The DFA for all is tried again after 256 KB, then 512, and so on. Only an anchored search for one pattern of the set goes to the Pike VM when the DFA for all gives up.

**Runs.** The end of a word is hard for the processor to guess. States that lead back to themselves on a set of ASCII bytes, as in `\w+`, get
that set as 16 bytes for `pshufb` (`rx_run_exits`), in the lazy DFA after 64 visits (`make_run`), in the one-pass DFA at once; then 16 bytes are looked at in one go.

## Differences from upstream

Everything the three crates' public APIs can do has a counterpart, but for the list below. Checked against
their lists of public functions, upstream's test suite, and the crates themselves (`tests\rust`): on 2026-12-24,
1.01 million answers to 119,286 cases, without a difference that is not in this list. (An earlier version was
asked 174,534 cases, with the same result.)

- C names and C style: options in structs, status codes, caches passed by hand. Text and bytes share one
  API; `RX_BYTES` makes the difference.
- Compiled tables have a format of their own, not interchangeable with upstream's.
- Working small DFAs out in full is off unless asked for (`RX_FULL_DFA`), as in the `regex` crate, where it takes
  the feature `perf-dfa-full`. `regex-automata` by itself does it by default.
- 64-bit little-endian systems with GCC or clang; upstream runs anywhere. The vectors (`src/rx_vec.h`) are SSE and AVX2 on x86-64 and NEON on ARM, and
  plain C elsewhere.
- Unicode 18, where the released crates have 16.
- Size limits count this library's bytes, so patterns near a limit may compile in one and not in the other.
- The one-pass DFA also takes `\b{start}`, `\b{end}` and their half forms.
- `minlen` ignores branches that never match; upstream then says there is no minimum.
- A class that spans the surrogates has two ranges, one on each side; upstream has one.
- Two upstream bugs are not reproduced: with a letter as line terminator, its full DFAs get `\b{start}` and the
  like wrong, or panic; and its Pike VM's anchored search for a set also reports matches that start later.
- `RX_SHRINK` gets there in another way than upstream's `shrink`, so NFAs differ a little in size (`\w` reversed: 579
  states here, 568 there, 1488 without).
- The switches of `rx_config.h` are not one to one the Cargo features. `perf-inline` and `perf-cache` have no
  counterpart: the first is up to the compiler flags, and caches are passed by hand. Messages have texts of their own.

## Many matches at once

When matches are short, most of the time of going from one to the next goes into starting and ending each search. `rx_next_batch` does not search one match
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
| `parts` | `\d+(?:\.\d+)?`, `\d{1,2}:\d{2}(?::\d{2})?`, `\$\d+(?:\.\d{2})?`, `\d{1,3}(?:,\d{3})+` | up to 40 runs, of which some in a row can be missing (`?`) or repeated (`*`, `+`), if the next character always tells which way to go |
| `lines` | `(?m)^\S+`, `(?m)^(\S+) \S+ "([^"]*)"`, `(?m)\s+$`, `(?m)^.*error.*$`, `.*error.*`, `(?m)^\s*#\s*\w+` | steps as in `parts` after `^`, with or without `$`; one run before `$`; whole lines with one of some words in them |
| with `\b` | `\b\w+\b`, `\b[A-Z]\w*\b`, `\b\w{5,8}\b`, `\b(?:ERROR\|WARN)\b.*` | one of these, with `\b` around it in most cases (see below) |
| `none` | everything else | one search after the other |

Groups may be anywhere in these, but with `words` only around all of it, and in the words of a `phrase` only if there is one word. Sets have no shape. Longer patterns that begin with a literal have none
either where the literal search is faster, and `parts` and most of `lines` leave all patterns with a rare literal to the engines. Where masks cannot tell, as in `fixed` at a member that is not ASCII, the engines look at that part of the text, and at more and more if
it goes on like that.

Limits are cheap: a run of at least n is what is left of a mask after shifting it n - 1 times and keeping what is in all; so short runs need no branch. Only if there are characters
outside ASCII are they counted, for each match.

`rx_next`, `rx_next_captures` and replacing use this too (`look_ahead` in `regex.c`). The first few matches of an iterator are searched for one by one. Then the cache gets
16 at once, then 64, then 256, but no more than about 64 KB of text have, and hands them out. The iterator itself always stands behind the last match it gave out: it can be copied, moved
or dropped at any time, and so can the cache be used for something else. What was found ahead belongs to one iterator, by a number no other has, and to the place where that stands; if either is not
so, it is thrown away. A caller that takes the first few matches of each text and goes on to the next would make that work for nothing. So the cache weighs what was used against
how much text was searched in vain, and waits for up to 1024 matches if that does not pay, fewer again if it does. Patterns like `<b>.*?</b>`, whose end has a rare byte, are left to the engines (`straight_to_end`), and so are
anchored searches and those for the earliest end.

Where a byte that has to be there is rare, a vector search for it is faster than masks. `run`, `between` and `fixed` go over to that after some blocks without a match; after a long way to the last one, at once.

`words` marks where a word can begin, by its three rarest bytes, or by the first three of each as Teddy does, and compares those places in full without leaving the
loop; that is what single searches lose time with. `(?i)` lets `s` and `k` also be U+017F and U+212A: what could have one of those in it is left to the engines.

Up to 8 words have a bit each in those tables. More, up to 64, are dealt into 8 groups, each word to where it lets the least more through, and three tables of 64-bit masks by the first three bytes then tell
which words it can be: mostly one, or none. The lowest bit is the one to prefer. That too is a function of its own. If all begin with the same byte, that is searched for where there was none for a while. With more than 64,
or a nesting of more than 12 levels, there is no shape.

`phrase` finds words in the same way and then looks for the end of the run, a vector at a time. The last run is remembered: what begins within it ends there too, so a text full
of `a<` takes `a<[^>]*>` no longer than one search after the other. Not such a phrase: `[a-z]{2,}` or anything lazy as the run, or more than one byte after it. It is a function
of its own (`noinline`), as it made `words` slower as a part of the one for the other shapes.

`parts` looks for a key that every match has: the rarest single byte that is never missing, as the `:` of a time, or else the start of the first run. From there it goes back over the steps before it and on over those
after it, character by character. If many keys turn out to be no match, a second place at a fixed distance is compared along with it, as long as that at least halves them; and where there is no key for a while, it is searched for alone. This is right without ever going back on a
choice only because the planner (`plan_parts`) makes sure of it: what can come after a run or a group, or be there instead, has nothing in common with it, and seen from the key backwards the same is true of what comes before. A byte like the key may also be part of what comes before it; then
a match with a later key can begin earlier, and is looked for (`look`). Runs without a limit that have the key in them have to be followed by nothing that must be there, so that the time stays proportional to the text. As there is hardly anything to prepare, `rx_next`
uses this from the first match on, and `lines` too. Groups inside of what is repeated and `\b` are not done.

`lines` starts from what lines have: a line end, and next to it a byte that a match can begin or end with, which one comparison of two neighbouring vectors tells. From there it follows the same steps as `parts`, so the planner
(`plan_lines`) has to make sure of the same; `$` counts as a step that only a line end can match. If the pattern begins with an optional part, as `^(?:static )?\w+`, for which the next character does not tell whether it is there, both ways are tried in order.
`^\s*#` can begin many lines before the `#`, so that is what is looked for, and the first line start before it. `.*error.*` is looked for by the word. Where nothing matches for a while, the rarest byte that every match has is searched for,
and the lines without it are passed over (`next_line_with`). A step such as `[^"]*` can go on over many lines, and fail, again from every one of them. So attempts look at no more than 64 KB, and if too much of that is for nothing the engines take over for a while, which keeps the
time proportional to the text. Only `\n` counts as a line end here: with `(?R)` or another line terminator there is no shape.

`\b` at the start or the end of a pattern mostly says nothing that is not so anyway: `\w+` ends where a word ends, and the first one found begins where a word begins. Then it is left out, and matters only
where a search starts or stops within a word (`skip`, `tail`). Else it is looked at for each match that was found (`edges`), which is right only if there is no other way to match there; so not after a lazy
run or a gap, or before a run that can be empty. `\b\w{5,8}\b` is searched for as `\w{5,}`, and longer ones are dropped. Without a shape is still `\b[\w.-]+@`. After a byte that is not UTF-8, `\b` sees
the character before it, as in Rust, so a run can begin where `\b` does not hold (`word_bounds()` in `tests/features.c`).

Calls and assignments, `\w+\s*\(` or `(\w+)\s*=\s*([^;]+);`, are chains with several runs before the first word: from that the search goes back over each (`runs_start`), which needs one way for that too
(`one_way_back`). In `\s*[^;]+` the second run can have in it what the first has. The first takes all it can, and gives back a character only if nothing would be left for the second (`give_back`). `[a-z_]\w*\s*\(` is searched for as `\w+\s*\(`, and
begins at the first character in that run that can be the first.
Where attempts keep failing and the pattern needs a second byte that is more than 4 KB away, as `;` in `(\w+)=(\w+);`, the search goes there (`far_off`, `before_other`).
Tests make that distance shorter with `rx_far_off`.

`chain` is for what has only one way to match: what follows a run must not be able to begin with a member of it, unless the run has a fixed length, or words follow that it can have in it too (a gap, see below). The search finds the first word as `words` does, goes back over a run before it, and follows the parts after it. If there is a rare byte in a later part, it
jumps from one of those to the next as long as that pays. What came after a run and did not match is not tried again from within the same run. Where many attempts fail close together the engines
take over for a while.

Before that, if 16 attempts fail within 16 KB, the longest word after the first is looked for instead (`seek`), as in `\d{4}-\d{2}-\d{2} error` or `(\w+) (\w+) error`. From where it is the search goes back over what has to
come before it (`behind`), at most 256 bytes, as the same text could otherwise be looked at for every such word, and goes on from there only if that can be a match. If the word is rare that is as fast as searching for the word;
if it is frequent, there is little to gain, and masks take over (see below). Not done from the start because of patterns like `\w+: \w+ timeout`, where `: ` is rare and the word is not.

Where attempts are close together, as with `(\w+) (\w+) error` or `\w+ \d+` in plain text, `masked` finds all places where the first parts can end at once: up to 4 KB of text become one mask for each class or letter, all possible
starts go through them together, with a shift for a letter and an addition with carry for a run, and only from the ends that are left it goes back to where they begin. That is for single words, runs without
a limit and runs of a fixed length; what follows is checked as before. It begins after 16 attempts if they were closer together than the masks for that pattern cost (`worth`), and stops where there is little to find;
from one batch to the next that is remembered in the cache. Tests set
`rx_masks_after` to 1, which means always (`by_masks()` in `tests/features.c`).

Where the engines take over, they have to start where the run before the first word begins, not where the last attempt failed (`resume`). At first they did not, and `[a-z]+ error` lost the beginning of a match such as
`errorerrorerror error` if the run was long (`long_starts()` in `tests/features.c`).

In a gap, as in `error.*timeout`, the words after the run are looked for from its end backwards, or with `.*?` from its start on, until what follows them matches as well. For short gaps
the end and the words are found together, in the same 64 bytes. From where on all failed in a run is remembered, and so is where the run ends, so no text is looked at over and over: the time
grows with the length of the text, not its square (`long_gaps()` in `tests/features.c`). The longest words after a gap are searched for first, and the search goes back from there to where a match could
begin, as long as that pays. The run may need at most 12 characters and have no upper limit, and the words after it may not have `s` or `k` with `(?i)`.

While text without matches is skipped, U+017F and U+212A are looked for too if `(?i)` lets `s` or `k` be those. At first they were not, and `(?i)session` missed such matches after 512 bytes
without any.

`fixed` moves the mask of each character to where the match ends, four at a time in an AVX2 register. For at most two classes with at most 8 characters
each there is code without inner loops (`rx_batch.fours`).

`rx_find_far` must stay out of GCC's sight (`noipa`): it ends with `vzeroupper`, and with `-fipa-ra` GCC 16.1 kept AVX registers across the call,
which gave wrong matches in builds with link-time optimization only.

## Several cores

`rx_team_find` cuts a text into pieces of 32 to 256 KB. A thread that takes one searches it as if no match went across its start, which is a guess. Then it
waits until it is known where the search is after the piece before, and if that is past the start, it searches from there until both agree. So a
wrong guess costs time, never a match. What a guess cannot tell, such as whether a `<` is ever closed, is left until that is known, and what is then found out holds for all
pieces it goes across: a text full of `<` without an end takes no longer than with one thread.

It splits patterns with one of the shapes above, and those without empty matches whose matches are at most 4000 bytes long; also sets of those. `rx_describe(re).splits` says so.
Not split either is a `phrase` with a byte at its end where one word can be found within another, as in `(?:a|ab)[^b]*b`, nor a `chain` that has a run without a limit and can have a
line end in it, as `"id": \d+, "name": "[^"]*"` can, nor most patterns with a `\b` at the end, as `\b\w+\b`: a piece could stop within a word. Other chains are.
The others, such as `[a-z.]+@[a-z.]+\.com`, are searched by the calling thread alone, as are texts below 64 KB. There are no groups: `rx_captures` from the start of a match on finds them.
Where a piece may begin within quotes, as with `"[^"]*"`, both cases are guessed, which costs half the speed. Each thread keeps the memory for the matches of a piece: 24 bytes each, at most 12 MB.
If there is none, the threads take turns.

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
