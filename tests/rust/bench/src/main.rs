//! The cases of ../../bench.c with the regex crate, with the same arguments and output. The text is what
//! `answers_c --text prefix` wrote; the prefix goes in RXBENCH_TEXT.
use regex_automata::nfa::thompson::pikevm::PikeVM;
use std::time::Instant;

/// Counts matches, and looks at where they start: `count()` on the iterator itself only finds their ends, which is less work.
fn starts(it: impl Iterator<Item = usize>) -> usize {
    let (mut n, mut x) = (0, 0);
    for s in it { n += 1; x ^= s; }
    std::hint::black_box(x);
    n
}

fn main() {
    let a: Vec<String> = std::env::args().collect();
    let only = if a.len() > 1 && a[1] != "-" { a[1].as_str() } else { "" };
    let budget: f64 = a.get(2).map_or(400.0, |x| x.parse().unwrap());
    let prefix = std::env::var("RXBENCH_TEXT").expect("RXBENCH_TEXT: what was given to answers --text");
    let text = ["ascii", "unicode", "json", "real"].map(|x| std::fs::read_to_string(format!("{}.{}", prefix, x)).unwrap());
    let email = r"[a-z0-9.]+@[a-z0-9.]+\.[a-z]{2,4}";
    let date = r"(\d{4})-(\d{2})-(\d{2})";
    let cases = [("literal, absent", "Sherlock Holmes", 0), ("literal, common", "connection", 0), ("scan, no match", "[a-z]+[0-9]Q", 0), ("words, ascii", "(?-u)[a-z]+", 0),
        ("words, unicode class", r"\w+", 0), ("words, unicode text", r"\w+", 1), ("alternation", "timeout|warning|error|failed", 0),
        ("alternation, 40", "alpha|bravo|charlie|delta|echo|foxtrot|golf|hotel|india|juliett|kilo|lima|mike|november|oscar|papa|quebec|romeo|sierra|tango|uniform|victor|whiskey|xray|yankee|zulu|zero|three|four|five|six|seven|eight|nine|hundred|thousand|decimal|stop|break|say", 0),
        ("suffix", "[a-z]+ [a-z]+ing", 0), ("line end", r"[a-z]+\s*$", 0), ("ignore case", "(?i)session", 0), ("email", email, 0), ("word boundary", r"\berror\b", 0),
        ("date, spans", date, 0), ("date, captures", date, 2), ("email, pike vm", email, 3),
        ("quoted", "\"[^\"]*\"", 20),
        ("quoted, captures", "\"name\": \"([^\"]*)\"", 22),
        ("braces", "\\{[^{}]*\\}", 20),
        ("rest of line", "error.*", 0),
        ("real, identifiers", "[A-Za-z_][A-Za-z0-9_]*", 30),
        ("real, strings", "'[^']*'", 30),
        ("real, comments", "(?m)^#.*$", 30),
        ("real, assignments", "\\w+\\s+=\\s+\\[", 30),
        ("real, literal", "matches", 30),
        ("lines, unanchored", "error.*cache", 4),
        ("lines, anchored", "^2026-0[1-6]", 4),
        ("lines, literal", "timeout", 4),
        ("lines, set of 8", "error.*cache\ntime(out)?\n\\d+-0[1-6]\nuser|peer\n[a-z]+@example\nclosed by\n(retry|warning) \\w+\nzzz", 5),
        ("lines, set of words", "error.*cache\ntimeout\nretry \\w+\nclosed by\nwarning\nfailed (after|from)", 5),
        ("lines, set, rare", "kiwi\nzebra \\d+\n(mango|papaya) [a-z]+\ngrape(fruit)?", 5),
        ("pairs, captures", "([a-z]+) ([a-z]+)", 2),
        ("fields, captures", "([a-z]+)=([^ ]*)|(\\d+)-(\\d+)", 2),
        ("batch, words ascii", "(?-u)[a-z]+", 0),
        ("batch, \\w+", "\\w+", 0),
        ("batch, \\w+ on unicode", "\\w+", 10),
        ("batch, identifiers", "[A-Za-z_][A-Za-z0-9_]*", 30),
        ("batch, quoted", "\"[^\"]*\"", 20),
        ("batch, strings", "'[^']*'", 30),
        ("batch, braces", "\\{[^{}]*\\}", 20),
        ("batch, dates", "\\d{4}-\\d{2}-\\d{2}", 0),
        ("batch, hex", "[0-9a-f]{8}", 30),
        ("batch, pairs, captures", "([a-z]+) ([a-z]+)", 2),
        ("batch, key.value", "\\w+\\.\\w+", 30),
        ("batch, \\w{5,30}", "\\w{5,30}", 0),
        ("batch, \\w{5,} unicode", "\\w{5,30}", 10),
        ("batch, [a-z]{4,}", "[a-z]{4,}", 0),
        ("batch, Capitals", "[A-Z][a-z]+", 20),
        ("batch, quoted \\w+", "\"\\w+\"", 20),
        ("batch, \\w\\d", "\\w\\d", 0),
        ("batch, connection", "connection", 0),
        ("batch, absent", "Sherlock Holmes", 0),
        ("batch, real word", "matches", 30),
        ("batch, 4 words", "timeout|warning|error|failed", 0),
        ("batch, 4 absent", "Sherlock|Holmes|Watson|Adler", 0),
        ("batch, 3 bounded", "\\b(?:timeout|error|in)\\b", 0),
        ("batch, (?i)session", "(?i)session", 0),
        ("batch, (?i) unicode", "(?i)session", 10),
        ("batch, \\berror\\b", "\\berror\\b", 0),
        ("batch, errors?", "errors?", 0),
        ("batch, [ab]", "[ab]", 0),
        ("phrase, error \\w+", "error \\w+", 0),
        ("phrase, 3 words \\w+", "(?:error|warning|failed) \\w+", 0),
        ("phrase, (?i)error \\w+", "(?i)error \\w+", 0),
        ("phrase, (?i)session \\w+", "(?i)session \\w+", 0),
        ("phrase, error.*", "error.*", 0),
        ("phrase, 2026-\\d+", "2026-\\d+", 0),
        ("phrase, name: [^]*", "\"name\": \"[^\"]*\"", 20),
        ("phrase, id: \\d+", "\"id\": \\d+", 20),
        ("phrase, https://[^]*", "https://[^\"]*", 20),
        ("phrase, text: [^]*", "\"text\": \"[^\"]*\"", 20),
        ("phrase, error \\w+  ua", "error \\w+", 10),
        ("phrase, error.*  ua", "error.*", 10),
        ("phrase, name = \\S+", "name = \\S+", 30),
        ("phrase, Sherlock \\w+", "Sherlock \\w+", 0),
        ("chain, error (\\w+) (\\w+)", "error (\\w+) (\\w+)", 0),
        ("chain, \\w+@\\w+\\.com", "\\w+@\\w+\\.com", 0),
        ("chain, 3 words [a-z]{5,}", "(?:error|warning|failed) [a-z]{5,}", 0),
        ("chain, date \\w+", "\\d{4}-\\d{2}-\\d{2} \\w+", 0),
        ("chain, \\w+ \\w+ \\w+ error", "\\w+ \\w+ \\w+ error", 0),
        ("chain, id, name", "\"id\": \\d+, \"name\": \"[^\"]*\"", 20),
        ("chain, url", "\"url\": \"https://[^\"]*\", \"tags\"", 20),
        ("chain, \\w+\\(\\w+\\)", "\\w+\\(\\w+\\)", 30),
        ("chain, absent", "Sherlock \\w+ [a-z]+", 0),
        ("gap, error.*timeout", "error.*timeout", 0),
        ("gap, error.*?timeout", "error.*?timeout", 0),
        ("gap, error.*absent", "error.*kangaroo", 0),
        ("gap, date .*timeout", "\\d{4}-\\d{2}-\\d{2} .*timeout", 0),
        ("gap, name, url", "\"name\".*?\"url\": \"https://[^\"]*\"", 20),
        ("gap, name, text", "\"name\": \".*?\", \"text\"", 20),
        ("gap, name = .*word", "name = .*word", 30),
        ("last, date error", "\\d{4}-\\d{2}-\\d{2} error", 0),
        ("last, date absent", "\\d{4}-\\d{2}-\\d{2} kangaroo", 0),
        ("last, 2 \\w+ error", "(\\w+) (\\w+) error", 0),
        ("last, 2 \\w+ absent", "(\\w+) (\\w+) kangaroo", 0),
        ("last, \\d+ \\w+ error", "\\d+ \\w+ error", 0),
        ("last, json url", "\"\\w+\": \"\\w+\", \"url\"", 20),
        ("last, call sizeof", "\\w+\\(\\w+, sizeof", 30),
        ("masks, \\w+ \\d+", "\\w+ \\d+", 0),
        ("masks, 2 \\w+ and (", "(\\w+) (\\w+)\\(", 30),
        ("masks, 3 \\w+", "(\\w+) (\\w+) (\\w+)", 0),
        ("masks, json number", "\"(\\w+)\": (\\d+)", 20),
        ("masks, unicode", "(\\w+) (\\w+) error", 10),
        ("bound, \\b\\w+\\b", "\\b\\w+\\b", 0),
        ("bound, \\b\\w{5,8}", "\\b\\w{5,8}\\b", 0),
        ("bound, \\b[A-Z]", "\\b[A-Z]\\w*\\b", 30),
        ("bound, hex", "\\b0[xX][0-9a-fA-F]+\\b", 30),
        ("bound, error.*", "\\b(?:error|failed)\\b.*", 0),
        ("bound, 2 spaces", " {2,}", 30),
        ("list, 10 words", "server|connection|cache|timeout|key|session|and|from|status|with", 0),
        ("call, [A-Za-z_]", "[A-Za-z_]\\w*\\s*\\(", 30),
        ("call, 2 words", "(\\w+)\\s+(\\w+)\\s*\\(", 30),
        ("call, x =", "\\b(\\w+)\\s*=", 30),
        ("call, type x = ...;", "(\\w+)\\s+(\\w+)\\s*=\\s*([^;\\n]+);", 30),
        ("call, x = to \\n", "(\\w+)\\s*=\\s*([^;\\n]+)", 30),
        ("call, in a log", "(\\w+)\\s*\\(", 0),
        ("call, word error", "\\w+\\s+error", 30),
        ("list, 20 words", "server|connection|cache|timeout|key|session|and|from|status|with|after|failed|error|closed|miss|warning|request|retry|the|peer", 0),
        ("list, 10 absent", "Alice|Bob|Charlie|David|Emma|Frank|Grace|Henry|Isabella|Jack", 0),
        ("list, 50 absent", "Alice|Bob|Charlie|David|Emma|Frank|Grace|Henry|Isabella|Jack|Katherine|Liam|Mia|Noah|Olivia|Peter|Quentin|Rachel|Samuel|Thomas|Ursula|Victor|William|Xavier|Yvonne|Zachary|Andrew|Benjamin|Christopher|Daniel|Edward|Fiona|George|Hannah|Ivan|Julia|Kevin|Laura|Michael|Natalie|Oscar|Patricia|Robert|Sophia|Theodore|Vincent|Walter|Abigail|Brandon|Caroline", 0),
        ("list, 49 names, 1", "Alice|Bob|Charlie|David|Emma|Frank|Grace|Henry|Isabella|Jack|Katherine|Liam|Mia|Noah|Olivia|Peter|Quentin|Rachel|Samuel|Thomas|Ursula|Victor|William|Xavier|Yvonne|Zachary|Andrew|Benjamin|Christopher|Daniel|Edward|Fiona|George|Hannah|Ivan|Julia|Kevin|Laura|Michael|Natalie|Oscar|Patricia|Robert|Sophia|Theodore|Vincent|Walter|Abigail|Brandon|timeout", 0),
        ("list, codes, absent", "E1001|E1002|E1007|E1013|E1021|E1034|E1055|E1089|E1144|E1233|E1377|E1610|E1987|E2584|E3181|E4765|E5546|E6765|E7711|E8894", 0),
        ("list, (?i) 12", "(?i)server|connection|cache|timeout|key|session|and|from|status|with|after|failed", 0),
        ("list, \\b 12", "\\b(?:server|connection|cache|timeout|key|session|and|from|status|with|after|failed)\\b", 0),
        ("list, 12 \\w+", "(?:server|connection|cache|timeout|key|session|and|from|status|with|after|failed) \\w+", 0),
        ("list, 12 on unicode", "server|connection|cache|timeout|key|session|and|from|status|with|after|failed", 10),
        ("list, json fields", "\"(?:id|name|text|url|tags|user|host|path|code|time)\": ", 20),
        ("list, C words", "if|else|for|while|return|struct|static|const|void|int|char|switch|case|break|name|regex", 30),
        ("batch, email, no shape", "[a-z0-9.]+@[a-z0-9.]+\\.[a-z]{2,4}", 0),
    ];     // the tens: which text
    println!("{:<22} {:>10} {:>10} {:>12}", "case", "matches", "MB/s", "compile us");
    for (name, pat, kind) in cases {
        if !name.contains(only) { continue; }
        let hay = &text[if kind == 1 { 1 } else { kind / 10 }][..];
        let kind = kind % 10;
        let hay = if kind == 3 { &hay[..(4 << 20) / 16] } else { hay };
        let (mut tc, mut best, mut n) = (f64::MAX, f64::MAX, 0);
        for _ in 0..20 { let t = Instant::now(); if kind == 5 { drop(regex::RegexSet::new(pat.split('\n')).unwrap()) } else { drop(regex::Regex::new(pat).unwrap()) }; tc = tc.min(t.elapsed().as_secs_f64()); }
        let re = regex::Regex::new(if kind == 5 { "" } else { pat }).unwrap();
        let set = regex::RegexSet::new(pat.split('\n')).unwrap();
        let vm = PikeVM::new(if kind == 3 { pat } else { "" }).unwrap();
        let mut cache = vm.create_cache();
        let mut locs = re.capture_locations();
        let mut line: Vec<&str> = if kind >= 4 { hay.split('\n').collect() } else { vec![] };       // beforehand, as in bench.c
        line.pop();
        let (begin, mut k) = (Instant::now(), 0);
        while k < 3 || begin.elapsed().as_secs_f64() * 1e3 < budget {
            k += 1;
            let t = Instant::now();
            n = match kind {
                2 => { let (mut c, mut at) = (0, 0); while let Some(m) = re.captures_read_at(&mut locs, hay, at) { c += 1; at = m.end(); } c }     // without allocating, as in C
                3 => starts(vm.find_iter(&mut cache, hay).map(|m| m.start())),
                4 => line.iter().map(|l| re.is_match(l) as usize).sum(),
                5 => line.iter().map(|l| set.matches(l).iter().count()).sum(),
                _ => starts(re.find_iter(hay).map(|m| m.start())),
            };
            best = best.min(t.elapsed().as_secs_f64());
        }
        println!("{:<22} {:>10} {:>10.0} {:>12.0}", name, n, hay.len() as f64 / 1e6 / best, tc * 1e6);
    }
}