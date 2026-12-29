# Benchmarks

All of these are of 2026-12-24 to 29, on one laptop: Intel i7-11850H (8 cores, 16 threads), Windows 11, gcc 16.1 `-O2 -march=x86-64-v2` with link-time
optimization. Rust is the `regex` crate 1.13.2 with its default features, rustc 1.101, `-C target-cpu=x86-64-v2`, LTO (`tests/rust/bench`). Both use AVX2 when they find it at run time.
Nothing has been measured on Linux, macOS or ARM.

**In short**, against Rust, both on one core:

- 61 everyday patterns, one match after the other as Rust does it (`rx_next`): 3.7 times as fast on average (geometric mean), 7 of them 10 times or more, 1 clearly slower.
- The same in batches (`rx_next_batch`), which the crate does not have: 4.0 times, 12 of them 10 times or more.
- 10 times and more is for simple patterns with frequent matches, such as `\w+`. Where a rare byte or literal leads to the matches, both are about as fast as memory and vectors allow.
- `rx_team_find` splits one large text among threads. It is compared only with our own single thread: 3.5 to 6.7 times as fast with 8 threads. A Rust program could split its text too; that has not been measured.

**How to read them.** This laptop's clock changes: the same program gives half or twice these numbers at other times. So the two are run in turns and the ratio is the median of
those pairs, which can differ a little from the quotient of the two speeds beside it. Compare ratios, not speeds, and take 10% for noise. Both programs look at where each match starts.

## Measuring it yourself

```powershell
.\build.ps1
.\build\c\bench.exe [part of a case's name, - for all] [milliseconds per measurement]
.\build\c\cores.exe FILES [ms] [KB]       # rx_team_find with 1 to 16 threads; FILES: see tests\cores.c
```

With CMake they are `build/cmake/bench` and `build/cmake/cores`. Run them from the project's directory, as `real` reads `tests/testdata`. The Rust side is in `tests/rust/bench`.

## Everyday patterns

61 patterns as people write them, on 4 MB each of an access log, prose with an application's log, JSON, and C source, all generated. MB/s,
medians of 12 runs in random order; both find the same number of matches. `shape` is what `rx_next_batch` takes the pattern for (see the README); `none`: it is searched for one match after the other.

| pattern | text | shape | C, batches | C, `rx_next` | Rust | batches / Rust | `rx_next` / Rust |
|---|---|---|---:|---:|---:|---:|---:|
| `(?m)^.*ERROR.*$` | prose and app log | lines | 24024 | 23772 | 679 | 34.1 | 33.8 |
| `\b[A-Z]\w*\b` | prose and app log | word | 2846 | 2634 | 118 | 23.8 | 22.1 |
| `(?m)\s+$` | prose and app log | lines | 14125 | 12811 | 703 | 19.3 | 18.0 |
| `/\*[^*]*\*+(?:[^/*][^*]*\*+)*/` | C source | none | 10090 | 9908 | 615 | 16.0 | 15.8 |
| `[A-Za-z_]\w*` | C source | word | 1912 | 1153 | 122 | 15.4 | 9.3 |
| `<[^>]+>` | prose and app log | between | 8398 | 7254 | 546 | 15.1 | 12.9 |
| `(?m)^\S+` | access log | lines | 8087 | 7120 | 536 | 14.7 | 12.9 |
| `\s+` | prose and app log | run | 2025 | 1172 | 151 | 13.3 | 7.7 |
| `(?s)/\*.*?\*/` | C source | chain | 8135 | 9936 | 615 | 13.1 | 16.2 |
| `\b\w+\b` | prose and app log | run | 1018 | 638 | 88 | 11.5 | 7.3 |
| `\b\w{5,8}\b` | prose and app log | run | 1777 | 1493 | 158 | 11.0 | 9.2 |
| `(?m)^(?:static )?\w+ \*?(\w+)\(` | C source | lines | 8244 | 7806 | 785 | 10.3 | 9.8 |
| `\b(?:ERROR\|WARN)\b.*` | prose and app log | phrase | 13902 | 13370 | 1515 | 9.2 | 8.7 |
| `\[(\w+)-(\d+)\] ([\w.]+): (.*)` | prose and app log | chain | 10496 | 9706 | 1260 | 8.1 | 7.5 |
| `<(\w+)[^>]*>.*?</\w+>` | prose and app log | none | 4524 | 4600 | 564 | 7.7 | 7.8 |
| `\b(\w+)\s*=\s*([^;]+);` | C source | chain | 2114 | 2073 | 279 | 7.6 | 7.3 |
| `[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}` | prose and app log | chain | 4743 | 4528 | 584 | 7.5 | 7.2 |
| `(?m)^(\S+) \S+ (\S+) \[([^\]]+)\] "([^"]*)" (\d{3}) (\d+)` | access log | lines | 2366 | 2250 | 325 | 6.8 | 6.6 |
| `\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}(?:\.\d+)?Z?` | prose and app log | parts | 7770 | 7446 | 1168 | 6.3 | 6.1 |
| `"(?:GET\|POST\|PUT\|DELETE) [^ "]+` | access log | phrase | 5890 | 5447 | 929 | 6.1 | 5.5 |
| `\b0[xX][0-9a-fA-F]+\b` | C source | phrase | 28779 | 26323 | 5578 | 5.1 | 4.7 |
| `href="([^"]*)"` | prose and app log | phrase | 12748 | 11612 | 2602 | 4.7 | 4.4 |
| `\d+(?:\.\d+)?` | prose and app log | parts | 1098 | 915 | 238 | 4.6 | 3.8 |
| `\b(?:true\|false\|null)\b` | JSON | words | 8037 | 7068 | 1811 | 4.4 | 3.8 |
| `->\w+` | C source | phrase | 8528 | 6842 | 1945 | 4.4 | 3.5 |
| `[^.!?\s][^.!?]*[.!?]` | prose and app log | none | 762 | 788 | 176 | 4.3 | 4.5 |
| `https?://[^\s"]+` | prose and app log | phrase | 5694 | 5398 | 1294 | 4.2 | 4.0 |
| `(?:\+\d{1,2} )?\(?\d{3}\)?[ -]?\d{3}-\d{4}` | prose and app log | parts | 2907 | 2914 | 656 | 4.2 | 4.1 |
| `\d{2}/\w{3}/\d{4}:\d{2}:\d{2}:\d{2}` | access log | fixed | 3878 | 3636 | 924 | 4.1 | 3.9 |
| `"(\w+)":\s*"([^"]*)"` | JSON | chain | 1532 | 1437 | 402 | 3.8 | 3.5 |
| `-?\d+(?:\.\d+)?(?:[eE][+-]?\d+)?` | JSON | parts | 1470 | 1272 | 377 | 3.8 | 3.3 |
| `\d{1,2}/\d{1,2}/\d{4}` | prose and app log | chain | 3491 | 3367 | 962 | 3.4 | 3.3 |
| `-?\d+(?:\.\d+)?%?` | prose and app log | parts | 775 | 692 | 234 | 3.3 | 2.9 |
| `\b(?:if\|for\|while\|switch)\s*\(` | C source | phrase | 5443 | 5284 | 1747 | 3.1 | 3.0 |
| `v?\d+\.\d+\.\d+` | prose and app log | parts | 3344 | 3350 | 1102 | 3.0 | 3.0 |
| `\.(?:png\|html\|js)\b` | access log | words | 8020 | 7254 | 2800 | 2.8 | 2.6 |
| `\b[\w.-]+@[\w.-]+\.\w{2,4}\b` | prose and app log | none | 3960 | 3994 | 1392 | 2.8 | 2.8 |
| `"(\w+)":\s*(?:"[^"]*"\|[^,}\]]+)` | JSON | none | 712 | 725 | 256 | 2.7 | 2.8 |
| `@[\w.-]+` | prose and app log | word | 7082 | 6617 | 2581 | 2.6 | 2.5 |
| `(\w+)=(\S+)` | prose and app log | chain | 4748 | 4463 | 1785 | 2.6 | 2.5 |
| `[?&]\w+=[^&\s"]*` | access log | chain | 3740 | 3440 | 1574 | 2.3 | 2.1 |
| `(https?)://([^/\s]+)(/[^\s?"]*)?(\?[^\s"]*)?` | prose and app log | none | 3009 | 3026 | 1262 | 2.3 | 2.3 |
| `#include\s*[<"]([^>"]+)[>"]` | C source | chain | 42545 | 40473 | 18876 | 2.2 | 2.2 |
| `\b[A-Za-z_]\w*\s*\(` | C source | chain | 1872 | 1812 | 864 | 2.2 | 2.1 |
| `"(?:[^"\\]\|\\.)*"` | JSON | none | 532 | 551 | 252 | 2.1 | 2.2 |
| `(?i)\b(?:mr\|mrs\|ms)\. [a-z]+` | prose and app log | phrase | 7581 | 6949 | 3972 | 1.9 | 1.8 |
| `\b(?:\d{1,3}\.){3}\d{1,3}\b` | access log | chain | 1068 | 1047 | 563 | 1.8 | 1.8 |
| `" [45]\d\d ` | access log | fixed | 4630 | 4329 | 2459 | 1.8 | 1.7 |
| `#\w+` | prose and app log | word | 6937 | 6574 | 3827 | 1.7 | 1.7 |
| `\$\d+(?:\.\d{2})?` | prose and app log | parts | 14037 | 12774 | 7848 | 1.7 | 1.6 |
| `(?m)^\s*#\s*\w+` | C source | lines | 28996 | 26658 | 17705 | 1.6 | 1.5 |
| `\d{1,2}:\d{2}(?::\d{2})?` | prose and app log | parts | 5238 | 4891 | 3110 | 1.6 | 1.5 |
| `\d{1,3}(?:,\d{3})+` | prose and app log | parts | 12980 | 11977 | 8984 | 1.4 | 1.3 |
| `\d{1,3}\.\d{1,3}\.\d{1,3}\.\d{1,3}` | access log | chain | 1145 | 1089 | 810 | 1.4 | 1.3 |
| `[a-zA-Z0-9._%+-]+@[a-zA-Z0-9.-]+\.[a-zA-Z]{2,}` | prose and app log | chain | 5049 | 4946 | 3646 | 1.3 | 1.3 |
| `#[0-9a-fA-F]{6}\b` | prose and app log | fixed | 7078 | 7014 | 5302 | 1.3 | 1.3 |
| ` {2,}` | prose and app log | run | 13177 | 12570 | 10974 | 1.2 | 1.2 |
| `"(\w+) ([^ "]+) HTTP/[\d.]+" (\d{3}) (\d+)` | access log | chain | 890 | 872 | 766 | 1.1 | 1.1 |
| `(?:(?:25[0-5]\|2[0-4]\d\|1?\d?\d)\.){3}(?:25[0-5]\|2[0-4]\d\|1?\d?\d)` | access log | none | 648 | 651 | 538 | 1.1 | 1.1 |
| `//.*` | C source | phrase | 41167 | 41720 | 39682 | 1.0 | 1.0 |
| `TODO\|FIXME\|XXX` | C source | words | 15232 | 15650 | 19738 | 0.8 | 0.8 |

The 53 with a shape are 4.0 times as fast as Rust on average in batches and 3.7 times with `rx_next`, the 8 without 3.5 times. Those have quoted text with escapes,
alternatives that are not words, or a rare literal before optional parts. The one that is clearly slower looks for three words that do not occur; `//.*` is about even.

Earlier averages: with `rx_next` 1.9 before it found matches ahead by itself, and 2.8 before optional and repeated parts had a shape (`parts`), and 3.1 before `^` and `$` had one (`lines`); in batches 2.5 before patterns with `\b`, calls and assignments had shapes, 3.0 before `parts`, and 3.4 before `lines`.

**Where `lines` gains and where it loses**, `rx_next` against this library before, 23 patterns that get this shape on each of the four texts. `\s+$`, `\w+$` and the like: 10 to 41 times as fast. Whole lines with a word in them, `^.*and.*$` or `.*the.*`: 4 to 23 times.
`^\S+`, `^\w+`, `^[A-Z]\w+`: 2 to 9 times. Slower: `^ +\w+ = [^;]+;` at 0.4 on two texts without a match (about 24 GB/s, where a search for the bare literal had 50 to 60) and 4 to 18 times as fast on the other two; `^[^,\n]*,` and `[;{]$` at 0.7 on prose, and 1 to 4 times on
the other three. `^\s*#\s*\w+` is at 0.9 to 1.2, as both ways search for the `#`.

**Where `parts` gains and where it loses**, `rx_next` against this library before, 20 patterns that get this shape on each of the four texts: numbers, versions, times and names with `-`, `_` or `.` in them 1.1 to 6 times as fast where they occur, prices as fast as before; up to 23 times
where the text has many digits but no match. `\[\d+(?:, ?\d+)*\]` is slower where there are brackets but no match: 0.6 on the access log, 0.8 on the other two (8 to 23 GB/s), and 1.4 times as fast on C source. `[A-Z]+(?:_[A-Z]+)+` is at 0.85 to 0.9
on two texts without a match, and 2.9 on C source. Searching for the bare byte sooner, and looking at the next byte before anything else, made neither better.

## One search after the other

`bench.exe` on 4 MB of text: log-like, unless the name says otherwise. `quoted` and `braces` are on JSON, `real` on the files of `tests/testdata`, and `lines` asks of every log line by
itself whether it matches, or which of a set do; finding the lines is not timed. MB/s are the best of 6 runs, the ratios medians of the pairs. The last column is against
this library before `rx_next` found matches ahead.

| case | C, MB/s | Rust, MB/s | C / Rust | C / before |
|---|---:|---:|---:|---:|
| literal, absent | 47717 | 38199 | 1.26 | 0.98 |
| literal, common | 8736 | 7334 | 1.14 | 1.37 |
| scan, no match | 57299 | 60437 | 0.94 | 0.95 |
| words, ascii | 1207 | 132 | 8.12 | 3.69 |
| words, unicode class | 1021 | 111 | 8.59 | 4.39 |
| words, unicode text | 694 | 116 | 5.53 | 3.25 |
| alternation | 3611 | 1133 | 2.95 | 2.67 |
| alternation, 40 | 1694 | 1363 | 1.22 | 1.04 |
| suffix | 637 | 647 | 0.97 | 0.94 |
| ignore case | 7997 | 1672 | 4.71 | 3.34 |
| email | 26513 | 27758 | 0.94 | 1.10 |
| word boundary | 7926 | 2994 | 2.61 | 2.19 |
| date, spans | 5287 | 1512 | 3.63 | 3.54 |
| date, captures | 3735 | 784 | 4.30 | 4.39 |
| email, pike vm | 42 | 38 | 1.01 | 1.04 |
| quoted | 2791 | 311 | 8.09 | 4.30 |
| quoted, captures | 6868 | 1602 | 3.96 | 2.04 |
| braces | 5206 | 379 | 12.79 | 2.94 |
| rest of line | 6215 | 996 | 5.61 | 1.82 |
| real, identifiers | 1445 | 157 | 8.30 | 4.89 |
| real, strings | 8700 | 564 | 14.54 | 2.18 |
| real, comments | 6553 | 1267 | 4.88 | 1.06 |
| real, assignments | 1928 | 528 | 3.43 | 3.47 |
| real, literal | 11872 | 10258 | 1.08 | 1.16 |
| lines, unanchored | 2929 | 1836 | 1.45 | 1.05 |
| lines, anchored | 4349 | 3044 | 1.39 | 1.02 |
| lines, literal | 5862 | 4265 | 1.26 | 1.05 |
| lines, set of 8 | 482 | 265 | 1.66 | 1.01 |
| lines, set of words | 586 | 299 | 1.73 | 1.03 |
| lines, set, rare | 2976 | 1043 | 2.54 | 1.05 |
| pairs, captures | 1085 | 111 | 8.71 | 3.29 |
| fields, captures | 432 | 399 | 1.00 | 1.00 |

**What finding ahead costs a caller that stops early.** Ten patterns, on texts of 4 MB, taking only the first matches from each of many places. After 1 to 12 matches: mostly 0.9 to 1.05 of the speed before, at worst 0.72
(`\b[A-Za-z_]\w*\s*\(`, the first one only) and 0.80 (`#\w+`). After 50: 0.84 to 2.3. After 200: 0.82 to 3.8. Line by line: 0.91 to 2.3. All matches with groups: 0.92 to 6.8, dates 4.3. The one
pattern among them that does not use it (`\d+(?:\.\d+)?`) showed 0.97 to 1.05, so that much is noise.

## Many matches at once

Batches of 256 with `rx_next_batch` against `find_iter` of the crate, which has no batches; MB/s on one core:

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

The rows `gap`, `last`, `masks`, `bound`, `call` and `list` were measured later than the others, with the laptop running more slowly.

What the shapes brought, against the version before each:

- **`fixed`**: code without inner loops for up to two classes, and four masks at a time in an AVX2 register: dates 1.7 and hex 2.3 times as fast; with SSE, dates gained 8% and hex lost 9%. `\w\d` on Cyrillic text is as fast as with `rx_next`,
  or up to 12% slower (`a.c`). A rare first letter, as in `x[a-z]+`, was slower than with `rx_next` in one case (0.76).
- **`words`**: no faster than before where the words do not occur. Lists of 10 to 20 words that do not occur are where Rust is still ahead. U+017F and U+212A, which `(?i)` lets `s` and `k` be, cost those patterns 5 to 9%.
- **`chain`**: `phrase` lost about 3% when it was added, and `error (\w+) (\w+)` and `"id": \d+, "name": "[^"]*"` about 6% with the word lists.
- **Gaps**: slower than before are `"name": ".*?", "text"` (0.8), `\[.*\]` (0.9), and `error.*timeout\d` in a text full of `error timeout ` without a digit (0.6, and 0.7 of Rust). The worst made-up cases, where something could match at
  nearly every byte and never does, run at about 10 MB/s.
- **The longest word first**: about 70 times Rust if a last word does not occur. Looking for it from the start made `\w+: \w+ timeout` 12 times slower, so it begins after 16 failed attempts. `"id": \d+, "name": "[^"]*"` lost 6 to 8%.
- **Bit masks for chains**: 3.5 times for `(\w+) (\w+) error`, 7.5 for `\w+ \d+` that does not occur, 1.4 for `(\w+) (\w+) (\w+)`, 1.3 for JSON; `error (\w+) (\w+)` lost 5 to 7%. With SSE 1.7 to 3 for the first two, but
  `"(\w+)": (\d+)` runs at 0.7 to 0.9 of what it did.
- **`\b`**: 4 to 13 times, and ` {2,}` 3.8 times, which had been slower than Rust. Looking at `\b` for each match in a function that was inlined cost chains 5 to 8%, so it is not.
- **Calls and assignments**: with 21 such patterns on other texts than the table's, 2.6 times as fast as Rust on average, before 1.4; on C source 1.2 to 6.8 times as fast as before, on logs 0.9 to 1.6. Without the jump to a second byte that a match
  needs, a text with many `=` and hardly any `;` was 20 times slower.

Batches of fewer than 64 are slower than larger ones. In a program that also uses `rx_next_batch`, calls that were there before lose up to 2-4% on short matches, with link-time optimization; `email` and `real, literal` lost 8-9%. When dates got
faster in batches, `date, spans` and `date, captures` with `rx_next` lost 11-13%, though their functions were compiled to the same size and only moved; with the next change they were back. `-falign-loops=32` also brought
them back, but cost `quoted, captures` 12%, so it is not used.

Tried, and slower: 256 bytes at a time for lists of absent words; writing one or two dates without a branch on how many there are.

## Several cores

MB/s of `rx_team_find` on 64 MB of text by number of threads, medians of 5 rounds in turns. The last column compares 8 threads with our own one:

| pattern | 1 | 4 | 8 | 16 | 8, all into one array | 8 threads / 1 |
|---|---:|---:|---:|---:|---:|---:|
| `\d{4}-\d{2}-\d{2}` | 6272 | 22746 | 38498 | 48503 | 31484 | 6.1 |
| `\w+` | 2001 | 7610 | 12751 | 13984 | 5986 | 6.4 |
| `[A-Za-z_][A-Za-z0-9_]*` | 2352 | 8798 | 14688 | 18444 | 8877 | 6.2 |
| `"[^"]*"` | 3460 | 6785 | 12015 | 14625 | 11242 | 3.5 |
| `"\w+"` | 2272 | 9010 | 15023 | 23023 | 14596 | 6.6 |
| `\{[^{}]*\}` | 4546 | 18010 | 30236 | 40647 | 29937 | 6.7 |
| `[0-9a-f]{8}` | 10516 | 35858 | 53092 | 57599 | 53126 | 5.0 |
| `\w+\.\w+` | 10282 | 33953 | 50740 | 56418 | 50209 | 4.9 |
| `connection` | 8092 | 28678 | 47447 | 58780 | 42925 | 5.9 |
| `(?i)session` | 7439 | 27492 | 44523 | 55102 | 40393 | 6.0 |
| `timeout\|warning\|error\|failed` | 4175 | 15823 | 27049 | 37281 | 23803 | 6.5 |
| `\berror\b` | 7177 | 26786 | 44790 | 55457 | 40684 | 6.2 |
| `error \w+` | 6579 | 18797 | 33452 | 52585 | 32479 | 5.1 |
| `error.*` | 5860 | 18143 | 32136 | 51409 | 31040 | 5.5 |
| `"name": "[^"]*"` | 7379 | 21362 | 37173 | 55683 | 35818 | 5.0 |

What limits it is the memory for the fast ones, and that 16 threads share 8 cores. Short texts gain little: at 64 KB 8 threads are about 1.2 times as fast as one and 16 no faster; at 256 KB 8 are about 3 times as fast.
`error (\w+) (\w+)` with 8 threads is about 5.8 times as fast as with one.

## Compiling, first search and memory

Compiling, in us, the best of 6000: `hello` 1.1 (Rust 2.6), `\d+` 7 (40), `(?i)session` 18 (114), `\w+` 27 (238),
`(\d{4})-(\d{2})-(\d{2})` 40 (260), `\p{L}+` 61 (211), `[\w.-]+@[\w.-]+` 89 (590). The part of `\w` that is not ASCII comes as
ready-made states (`word_tables.c`, 15 KB), and a Unicode class that a pattern has several times is built once and then copied.
Other large classes, such as `\p{L}`, are built from their ranges each time.

First search with a new cache, and memory in KB of the regex and of its cache after 4 MB of text (Rust in brackets): `hello` 0.35 us (0.24),
13 and 2 (3 and 0); `\d+` 1.5 us (7.7), 13 and 28 (11 and 13); `\w+` 2.1 us (31), 91 and 83 (60 and 48);
`[\w.-]+@[\w.-]+` 13 us (40), 236 and 188 (154 and 105); `(\d{4})-(\d{2})-(\d{2})` 4 us (12), 284 and 109 (267 and 53). Caches grow with
what the text asks for; before, they took 4 to 7 MB of address space at once. The price is that the table of the lazy DFA can move,
so searches look it up again after each new state; on very short matches that seems to cost up to 4%.

Working small DFAs out in full (`RX_FULL_DFA`) was no faster than the lazy DFA, and took longer to compile. `RX_SHRINK` took 6 to 10 times less time than upstream's `shrink`, measured with large classes.

## Large sets and hard patterns

10 to 3000 patterns, alternations, and counted repeats were compared too. Sets were at least 1.5 times as fast as in Rust, mostly 2 to 12. The cache of a set of 3000 went from 3-4 GB to 4 MB when a row of the Pike VM got the slots of one
pattern only. Searching one match after the other, Rust is ahead on a plain alternation of 10 words (3610 MB/s, here 3086, before `rx_next` found matches ahead); in batches it is not if they occur.

100 patterns like `a.*b` went from 4 to about 125 MB/s when they were split into groups with a DFA each, 1000 from 0.2 to about 50 (Rust 2.5 and 0.2), once the states are known; the first pass over a text is slower, and
became up to 3.7 times as fast by working out once what each byte leads to from all starts. Where even groups of one pattern need very many states, it is 0.4-0.6 MB/s, still faster than the Pike VM.

Unicode `\b` next to characters that are not ASCII: text in Cyrillic or Chinese went from 17-39 to 91-195 MB/s with patterns that match most words. The price: `\berror\b` on ASCII text is about 9% slower.

## What made the engines faster

1. **`rx_dfa_fwd` / `rx_dfa_rev` scan loops.** Each byte waits for the load before it, so what counts is that nothing else is in
   that chain. gcc added state and class before every load; `rx_follow` adds the class to the table's address instead, which
   needs no waiting (6 cycles a byte became 5: up to 1.17 times as fast, the full DFA up to 1.33). Little is left to win by hand.
   Runs of one match state do not wait for each lookup at all.
   Since then two things were added, also in C. States that at most three bytes lead out of (and perhaps all that are not
   ASCII), as in `"[^"]*"`, are left by a SIMD search, and no more once that turns out to win only a few bytes at a time.
   That used to be for good: after 1000 searches in short texts with one cache, `[^.!?\s][^.!?]*[.!?]` ran at 360 MB/s in a long one
   instead of 840. Now such states get another chance in long texts, each time after twice as much text, and it stays at 840.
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

## Tried and dropped

**Tuning by hand** (pipeline stage 2), 2026-12-25. As assembly files, and so without link-time optimization, `dfa`, `regex` and `prefilter`
lose up to 6-13% on some benchmarks; `captures` loses nothing. Its baseline showed calls of `memset` and `memcpy` for two or four slots, and a lookup per byte to
find that there are no assertions; both were fixed in the C (pairs 1.24, quoted captures 1.19 times as fast). What was left, a reload of the
table's address for each byte and a load done twice, was then taken out by hand: no difference in two runs of 9 rounds, so that was dropped.

**Compiler options**: a profile-guided build (up to 1.2 times as fast where matches are literals, nothing much elsewhere; a
shorter path for literals in C gave more) and `-O3` (up to 1.2 on some, a little slower on others; measured before
the changes above). An iterator that remembers hits of the last vector was not written: what it was for is mostly gained.

## After the port to Linux and macOS

The vector code went behind a layer for several processors. On Windows gcc makes the same instructions of it as before in all but two files, where a few differ. All rows of `bench.exe` against the version before, in turns:
1.01 on average, with the old program against a copy of itself at 0.98; so no difference.
