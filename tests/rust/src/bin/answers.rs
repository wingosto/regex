//! Answers every case of a file made by cases.py, in the format of ../answers.c.
use regex_automata::{dfa::{dense, onepass, Automaton, OverlappingState}, meta, nfa::thompson, util::look::LookMatcher, Anchored, Input, MatchKind, PatternSet};
use regex_syntax::{ast, hir::{self, literal::{ExtractKind, Extractor, Seq}, Hir, HirKind, LookSet}};
use std::fmt::Write as _;
use std::io::Write as _;

const ICASE: u32 = 1; const MULTI: u32 = 2; const DOTALL: u32 = 4; const SWAP: u32 = 8; const EXT: u32 = 16; const CRLF: u32 = 32;
const NOUNI: u32 = 64; const BYTES: u32 = 128; const OCTAL: u32 = 512; const EMPTY_MIN: u32 = 1024;

thread_local! { static WHY: std::cell::Cell<String> = const { std::cell::Cell::new(String::new()) }; }

fn unhex(s: &str) -> Vec<u8> { if s == "-" { return vec![]; } (0..s.len() / 2).map(|i| u8::from_str_radix(&s[2 * i..2 * i + 2], 16).unwrap()).collect() }
fn hex(b: &[u8]) -> String { b.iter().map(|x| format!("{:02x}", x)).collect() }
fn fnv(it: impl Iterator<Item = (u32, u32)>) -> (usize, u64) {
    let (mut n, mut h) = (0, 0xcbf29ce484222325u64);
    for (a, b) in it { n += 1; for x in [a, b] { h = (h ^ x as u64).wrapping_mul(0x100000001b3); } }
    (n, h)
}
fn dump(h: &Hir, o: &mut String) {
    match h.kind() {
        HirKind::Empty => o.push('e'),
        HirKind::Literal(l) => { let _ = write!(o, "l{}", hex(&l.0)); }
        HirKind::Class(hir::Class::Unicode(c)) => { let (n, f) = fnv(c.ranges().iter().map(|r| (r.start() as u32, r.end() as u32))); let _ = write!(o, "cu{}:{:x}", n, f); }
        HirKind::Class(hir::Class::Bytes(c)) => { let (n, f) = fnv(c.ranges().iter().map(|r| (r.start() as u32, r.end() as u32))); let _ = write!(o, "cb{}:{:x}", n, f); }
        HirKind::Look(l) => { let _ = write!(o, "k{:x}", l.as_char() as u32); }
        HirKind::Repetition(r) => { let _ = write!(o, "r{},{},{}(", r.min, r.max.map_or("inf".into(), |m| m.to_string()), r.greedy as u8); dump(&r.sub, o); o.push(')'); }
        HirKind::Capture(c) => { let _ = write!(o, "g{}:{}(", c.index, c.name.as_deref().unwrap_or("")); dump(&c.sub, o); o.push(')'); }
        HirKind::Concat(v) => { o.push_str("C("); for x in v { dump(x, o); o.push(' '); } o.push(')'); }
        HirKind::Alternation(v) => { o.push_str("A("); for x in v { dump(x, o); o.push(' '); } o.push(')'); }
    }
}
fn looks(s: LookSet) -> String { let mut v: Vec<u32> = s.iter().map(|l| l.as_char() as u32).collect(); v.sort(); v.iter().map(|x| format!("{:x},", x)).collect() }
fn opt(x: Option<usize>) -> String { x.map_or("none".into(), |x| x.to_string()) }
fn seq(s: &Seq) -> String { match s.literals() { None => "inf".into(), Some(v) => v.iter().map(|l| format!("{}{} ", hex(l.as_bytes()), if l.is_exact() { "E" } else { "I" })).collect() } }

fn answer(id: usize, line: &str, out: &mut Vec<u8>) {
    {
        macro_rules! put { ($tag:expr, $($a:tt)*) => {{ write!(out, "{}\t{}\t", id, $tag).unwrap(); writeln!(out, $($a)*).unwrap(); }} }
        let f: Vec<&str> = line.split(' ').collect();
        if f[0] == "esc" { let t = String::from_utf8(unhex(f[1])).unwrap(); put!("escape", "{}", hex(regex::escape(&t).as_bytes())); return; }
        if f[0] == "dbg" {
            let t = unhex(f[1]);
            put!("debug", "{}", hex(format!("{:?}", regex_automata::util::escape::DebugHaystack(&t)).as_bytes()));
            if let Some(&b) = t.first() { put!("debugbyte", "{}", hex(format!("{:?}", regex_automata::util::escape::DebugByte(b)).as_bytes())); }
            return;
        }
        let flags = u32::from_str_radix(f[0], 16).unwrap();
        let term = u8::from_str_radix(f[1], 16).unwrap();
        let on = |b| flags & b != 0;
        let bytes = on(BYTES);
        let pats: Vec<String> = f[2].split(',').map(|p| String::from_utf8(unhex(p)).unwrap()).collect();
        let mut hirs = vec![];
        for (k, p) in pats.iter().enumerate() {
            let a = ast::parse::ParserBuilder::new().octal(on(OCTAL)).ignore_whitespace(on(EXT)).empty_min_range(on(EMPTY_MIN)).build().parse(p);
            let a = match a { Ok(a) => a, Err(e) => { put!(format!("error{}", k), "{}", hex(regex_syntax::Error::from(e).to_string().as_bytes())); continue; } };
            put!(format!("ast{}", k), "{}", hex(a.to_string().as_bytes()));
            let h = hir::translate::TranslatorBuilder::new().case_insensitive(on(ICASE)).multi_line(on(MULTI)).dot_matches_new_line(on(DOTALL)).swap_greed(on(SWAP))
                .crlf(on(CRLF)).unicode(!on(NOUNI)).utf8(!bytes).line_terminator(term).build().translate(p, &a);
            let h = match h { Ok(h) => h, Err(e) => { put!(format!("error{}", k), "{}", hex(regex_syntax::Error::from(e).to_string().as_bytes())); continue; } };
            let mut s = String::new();
            dump(&h, &mut s);
            put!(format!("hir{}", k), "{}", s);
            let q = h.properties();
            put!(format!("props{}", k), "min {} max {} looks {} {} {} {} {} utf8 {} groups {} static {} lit {} {}", opt(q.minimum_len()), opt(q.maximum_len()), looks(q.look_set()),
                looks(q.look_set_prefix()), looks(q.look_set_suffix()), looks(q.look_set_prefix_any()), looks(q.look_set_suffix_any()), q.is_utf8() as u8, q.explicit_captures_len(),
                opt(q.static_explicit_captures_len()), q.is_literal() as u8, q.is_alternation_literal() as u8);
            for (kind, name) in [(ExtractKind::Prefix, "prefixes"), (ExtractKind::Suffix, "suffixes")] {
                let suffix = kind.is_suffix();
                let mut l = Extractor::new().kind(kind).extract(&h);
                put!(format!("{}{}", name, k), "{}", seq(&l));
                if suffix { l.optimize_for_suffix_by_preference() } else { l.optimize_for_prefix_by_preference() }
                put!(format!("{}opt{}", name, k), "{}", seq(&l));
            }
            hirs.push(h);
        }
        if hirs.len() < pats.len() { return; }
        let cfg = || meta::Config::new().utf8_empty(!bytes).line_terminator(term).nfa_size_limit(Some(1 << 20))
            .dfa(!regex_syntax::is_word_byte(term));     // upstream bug: full DFAs then get \b{start} and the like wrong
        let re = match meta::Builder::new().configure(cfg()).build_many_from_hir(&hirs) { Ok(r) => r, Err(_) => { put!("build", "failed"); return; } };
        put!("build", "ok");
        put!("static", "{}", opt(re.static_captures_len()));
        let all = meta::Builder::new().configure(cfg().match_kind(MatchKind::All)).build_many_from_hir(&hirs).ok();
        let mut look = LookMatcher::new();
        look.set_line_terminator(term);
        let nfa = thompson::Compiler::new().configure(thompson::Config::new().utf8(!bytes).nfa_size_limit(Some(1 << 20)).look_matcher(look)).build_many_from_hir(&hirs).ok();
        let one = nfa.as_ref().and_then(|n| onepass::Builder::new().configure(onepass::Config::new().size_limit(Some(16 << 20))).build_from_nfa(n.clone()).ok());
        put!("onepass", "{}", one.is_some() as u8);
        let dfa = nfa.as_ref().filter(|_| !regex_syntax::is_word_byte(term)).and_then(|n| dense::Builder::new().configure(dense::Config::new().match_kind(MatchKind::All).unicode_word_boundary(true)
            .dfa_size_limit(Some(1 << 20)).determinize_size_limit(Some(1 << 20))).build_from_nfa(n).ok());
        put!("dfa", "{}", if dfa.is_some() { "ok" } else { "failed" });
        let with = unhex(f[4]);
        for (j, h) in f[3].split(',').enumerate() {
            let v: Vec<&str> = h.split(':').collect();
            let hay = unhex(v[0]);
            let (s, e, anch) = (v[1].parse::<usize>().unwrap(), v[2].parse::<usize>().unwrap(), v[3] == "1");
            let input = Input::new(&hay).span(s..e).anchored(if anch { Anchored::Yes } else { Anchored::No });
            put!(format!("is_match{}", j), "{}", re.is_match(input.clone()) as u8);
            let mut o = String::new();
            for m in re.find_iter(input.clone()) { let _ = write!(o, "{}:{}-{} ", m.pattern().as_usize(), m.start(), m.end()); }
            put!(format!("find{}", j), "{}", o);
            o.clear();
            for c in re.captures_iter(input.clone()) {
                let _ = write!(o, "{}:", c.pattern().unwrap().as_usize());
                for g in c.iter() { match g { Some(g) => { let _ = write!(o, "{}-{},", g.start, g.end); } None => o.push_str("x,") } }
                o.push(' ');
            }
            put!(format!("captures{}", j), "{}", o);
            if let Some(all) = &all {
                let mut set = PatternSet::new(all.pattern_len());
                all.which_overlapping_matches(&input, &mut set);
                put!(format!("which{}", j), "{}", (0..pats.len()).map(|p| if set.contains(regex_automata::PatternID::must(p)) { '1' } else { '0' }).collect::<String>());
            }
            if anch {     // what it should be: upstream's Pike VM does not stay at the start here
                put!(format!("whichtrue{}", j), "{}", hirs.iter().map(|h| if meta::Builder::new().configure(cfg()).build_from_hir(h).unwrap().is_match(input.clone()) { '1' } else { '0' }).collect::<String>());
            }
            if let Some(d) = &dfa {
                let mut st = OverlappingState::start();
                o.clear();
                loop {
                    match d.try_search_overlapping_fwd(&input, &mut st) {
                        Err(_) => { o.push_str("quit"); break; }
                        Ok(()) => match st.get_match() { None => break, Some(m) => { let _ = write!(o, "{}:{} ", m.pattern().as_usize(), m.offset()); } },
                    }
                }
                put!(format!("overlap{}", j), "{}", o);
            }
            if s != 0 || e != hay.len() || anch { continue; }
            put!(format!("split{}", j), "{}", re.split(&hay).map(|p| format!("{}-{} ", p.start, p.end)).collect::<String>());
            put!(format!("splitn{}", j), "{}", re.splitn(&hay, 2).map(|p| format!("{}-{} ", p.start, p.end)).collect::<String>());
            if pats.len() == 1 && term == b'\n' && !on(EMPTY_MIN) {
                macro_rules! build { ($b:ty) => { <$b>::new(&pats[0]).case_insensitive(on(ICASE)).multi_line(on(MULTI)).dot_matches_new_line(on(DOTALL)).swap_greed(on(SWAP))
                    .crlf(on(CRLF)).unicode(!on(NOUNI)).octal(on(OCTAL)).ignore_whitespace(on(EXT)).build().unwrap() } }
                let r = if bytes { build!(regex::bytes::RegexBuilder).replace_all(&hay, &with[..]).into_owned() }
                    else { build!(regex::RegexBuilder).replace_all(std::str::from_utf8(&hay).unwrap(), std::str::from_utf8(&with).unwrap()).into_owned().into_bytes() };
                put!(format!("replace{}", j), "{}", hex(&r));
            }
        }
    }
}

fn main() {
    if std::env::args().nth(1).unwrap() == "unicode" { let v = char::UNICODE_VERSION; println!("{}.{}", v.0, v.1); return; }
    let text = std::fs::read_to_string(std::env::args().nth(1).unwrap()).unwrap();
    std::panic::set_hook(Box::new(|i| WHY.with(|w| w.set(i.to_string().replace('\n', " ")))));
    let mut out = std::io::BufWriter::with_capacity(1 << 20, std::io::stdout().lock());
    for (id, line) in text.lines().enumerate() {
        let mut buf = Vec::new();
        // a panic is an answer too
        let r = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| answer(id, line, &mut buf)));
        out.write_all(&buf).unwrap();
        if r.is_err() { writeln!(out, "\n{}\tpanic\t{}", id, WHY.with(|w| w.take())).unwrap(); }
    }
}