/* Public API: compilation, choice of engine, iteration, replacement. */
#include "rx_int.h"

struct rx_regex {
    rx_nfa   fwd, rev;
    bool     use_dfa;
    uint8_t  strategy;                  /* rx_strategy. RX_S_LITERAL: pf finds the matches themselves */
    bool     utf8_empty;                /* these are as in rx_front */
    bool     all, use_back;
    uint32_t npat, max_groups;
    size_t   nslots, static_groups;
    rx_pattern_info *pat;
    rx_prefilter pf, aux;               /* aux: for the strategy; or, if `all`, for rx_which */
    rx_nfa   before;                    /* RX_S_REVERSE_INNER: what precedes the literal, reversed */
    rx_onepass one;                     /* n 0: not one-pass, or no groups to find */
    rx_batch batch;                     /* kind 0: rx_next_batch has to go the ordinary way */
    bool     ahead;                     /* rx_next uses that too: see look_ahead() */
    size_t   reach;                     /* how long a match can be; 0: no limit below LONGEST, or it can be empty */
    size_t   dfa_budget;
    rx_table *tf, *tr;                  /* the full DFA, if it is small */
    rx_options opt;                     /* as given, with the defaults filled in */
    rx_ctx   ctx;                       /* owns all of the above, this struct included */
};

typedef struct { rx_dfa *d; uint32_t lo, hi; bool stays; } group;       /* the patterns lo to hi - 1. stays: see divide() */
/* Matches that rx_next has found before they were asked for; see look_ahead(). They are what comes next for the iterator that has the
 * same tag and stands at `at`; for any other they are nothing. */
typedef struct {
    rx_match *m;                        /* the block they are in, with the groups after the matches */
    rx_span  *g;
    size_t    i, n;                     /* the next one, and how many there are */
    size_t    spans;                    /* groups for each; 0: none were asked for */
    const uint8_t *hay;
    size_t    len, end, at;
    uint64_t  tag;
    size_t    room, cap, wait;          /* wait: after how many matches of an iterator to begin */
    size_t    used, wasted, to;         /* how many were asked for, and how much text was searched for others, since wait was last changed; where these end */
} rx_ahead;
struct rx_cache {
    rx_ahead ahead;
    uint8_t masks;                      /* see rx_batch_search */
    size_t near;                        /* rx_next_batch: how much the engines last did where masks could not tell */
    rx_dfa  *fwd, *rev, *set, *before;
    size_t   rest;                      /* bytes to search in groups before the DFA for all is tried again */
    rx_luck  luck;                      /* of rx_onepass_hop */
    size_t  *slots, slots_room;
    rx_pike *pike;
    rx_back *back;
    group   *groups;                    /* see split() */
    uint32_t ngroups, cap_groups;
    size_t   pause;                     /* what rest was last set to */
};

static const char *const batches[BATCH_COUNT] = {"none", "run", "word", "between", "fixed", "pair", "words", "phrase", "chain", "parts", "lines"};
static const char *const strategies[] = {"core", "literal", "reverse anchored", "reverse suffix", "reverse inner"};

enum { GROUP_MIN = 3, FEW_PATTERNS = 128, FEW_GROUPS = 8, FIRST_GROUPS = 16, MAX_GROUPS = 64,      /* measured, but for the maximum: that is for memory */
       RARE_END = 160, GROUP_SHARE = 2, GROUP_CLEARS = 2, GROUP_BYTES = 20, FIRST_PAUSE = 1 << 18 };

/* ---- compile context ------------------------------------------------------------------------ */

_Noreturn void rx_fail(rx_ctx *x, rx_status code, size_t start, size_t end)
{
    x->err.code = code;
    x->err.start = start;
    x->err.end = end;
    rx_longjmp(x->fail);
}
_Noreturn void rx_rethrow(rx_ctx *x) { rx_longjmp(x->fail); }

enum { BLOCK_HEAD = (sizeof(rx_block) + 15) & ~15u, MAX_BLOCK = 1 << 16 };

void *rx_alloc(rx_ctx *x, size_t n)
{
    rx_block *b = x->blocks;
    if (n > SIZE_MAX / 2) rx_fail(x, RX_E_NOMEM, 0, 0);
    n = (n + 7) & ~(size_t)7;
#ifdef RX_GUARD
    b = NULL;                           /* a block for each, so that guard.c sees every overrun */
#endif
    if (!b || b->cap - b->used < n) {
        size_t cap = b ? b->cap * 2 : 4096 - BLOCK_HEAD;
#ifdef RX_GUARD
        b = x->blocks;
        cap = n;
#endif
        /* what is large gets a block that fits, behind the one in use, so that little is left over */
        if (cap > MAX_BLOCK) cap = MAX_BLOCK;
        const bool own = n > cap / 4;
        if (own) cap = n;
        rx_block *nb = malloc(BLOCK_HEAD + cap);
        if (!nb) rx_fail(x, RX_E_NOMEM, 0, 0);
        if (own && b) { *nb = (rx_block){b->next, 0, cap}; b->next = nb; }
        else { *nb = (rx_block){b, 0, cap}; x->blocks = nb; }
        b = nb;
    }
    void *p = (char *)b + BLOCK_HEAD + b->used;
    b->used += n;
    return p;
}

void *rx_grow(rx_ctx *x, void *old, size_t n, size_t *cap, size_t elem)
{
    if (n > SIZE_MAX / 4 / elem) rx_fail(x, RX_E_NOMEM, 0, 0);
    *cap = n < 4 ? 8 : n * 2;
    void *p = rx_alloc(x, *cap * elem);
    if (n) memcpy(p, old, n * elem);
    return p;
}

void rx_ctx_free(rx_ctx *x)
{
    rx_block *b = x->blocks;
    x->blocks = NULL;
    while (b) { rx_block *next = b->next; free(b); b = next; }
}

void *rx_fit(void *old, size_t *cap, size_t n)
{
    if (old && n <= *cap) return old;
    free(old);
    old = malloc(n ? n : 1);
    *cap = old ? n : 0;
    return old;
}

size_t rx_blocks_size(const rx_block *b)
{
    size_t n = 0;
    for (; b; b = b->next) n += BLOCK_HEAD + b->cap;
    return n;
}

/* ---- compilation ---------------------------------------------------------------------------- */

/* Groups that survive into the program: (a){0} compiles to nothing, and like upstream we then do
 * not report it. */
static uint32_t max_group(const rx_hir *h)
{
    uint32_t m = 0;
    switch (h->kind) {
    case RX_H_CAP: m = max_group(h->u.sub); return h->min > m ? h->min : m;
    case RX_H_REP: return max_group(h->u.sub);
    case RX_H_CAT: case RX_H_ALT:
        for (uint32_t i = 0; i < h->n; i++) { uint32_t k = max_group(h->u.subs[i]); if (k > m) m = k; }
        return m;
    default: return 0;
    }
}

/* The set of bytes a match can start with, if there are at most three. */
static bool first_bytes(rx_ctx *x, const rx_nfa *nfa, rx_prefilter *p)
{
    uint32_t *stack = rx_alloc(x, ((size_t)nfa->nalts + nfa->n + 1) * sizeof *stack);
    uint32_t *mem = rx_alloc(x, 2 * (size_t)nfa->n * sizeof *mem);
    memset(mem, 0, 2 * (size_t)nfa->n * sizeof *mem);
    rx_sparse seen = {mem, mem + nfa->n, 0};
    bool set[256] = {false};
    size_t sp = 0;
    stack[sp++] = nfa->start;
    while (sp) {
        uint32_t sid = stack[--sp];
        if (!rx_sparse_add(&seen, sid)) continue;
        const rx_nstate *s = &nfa->st[sid];
        switch (s->kind) {
        case RX_N_RANGE: for (uint32_t b = s->lo; b <= s->hi; b++) set[b] = true; break;
        case RX_N_SPARSE:
            for (uint32_t k = 0; k < s->arg; k++)
                for (uint32_t b = nfa->trans[s->next + k].lo; b <= nfa->trans[s->next + k].hi; b++) set[b] = true;
            break;
        case RX_N_LOOK: case RX_N_CAP: stack[sp++] = s->next; break;
        case RX_N_BIN: stack[sp++] = s->next; stack[sp++] = s->arg; break;
        case RX_N_UNION: for (uint32_t k = 0; k < s->arg; k++) stack[sp++] = nfa->alts[s->next + k]; break;
        case RX_N_MATCH: return false;
        default: break;
        }
    }
    uint32_t n = 0;
    for (uint32_t b = 0; b < 256; b++) if (set[b]) { if (n == 3) return false; p->lit[n++] = (uint8_t)b; }
    if (!n) return false;
    for (uint32_t i = n; i < 3; i++) p->lit[i] = p->lit[0];
    p->n = (uint8_t)n;
    p->kind = PF_BYTES;
    return true;
}

/* The literals of an alternation of nothing else, when there are so many that no DFA could cope. */
static bool dictionary(rx_ctx *x, const rx_hir *h, rx_prefilter *pf)
{
    if (h->kind != RX_H_ALT || h->n < 3000) return false;
    rx_str *v = rx_alloc(x, h->n * sizeof *v);
    for (uint32_t i = 0; i < h->n; i++) {
        if (h->u.subs[i]->kind != RX_H_LIT) return false;
        v[i] = (rx_str){(const char *)h->u.subs[i]->u.bytes, h->u.subs[i]->n};
    }
    return rx_pf_build(x, v, h->n, pf);
}

/* Finds a prefilter; true if it is all there is to the regex. */
static bool choose_prefilter(rx_ctx *x, rx_hir *const *hirs, size_t n, const rx_hir_props *pr, rx_regex *re)
{
    if (!n || (pr->looks_prefix & 1u << RX_L_START)) { RX_DEBUG("no prefilter, as matches only start at the beginning of the text"); return false; }
    rx_seq *volatile s = rx_pf_prefixes((const rx_hir *const *)hirs, n, false);
    if (!s) rx_fail(x, RX_E_NOMEM, 0, 0);
    rx_jmp outer;
    memcpy(&outer, &x->fail, sizeof outer);
    if (rx_setjmp(x->fail)) { rx_seq_free(s); memcpy(&x->fail, &outer, sizeof outer); rx_rethrow(x); }
    const bool simple = n == 1 && !pr->groups && !pr->looks;
    if (s->finite) RX_DEBUG("every match starts with one of %zu literals", s->n); else RX_DEBUG("no useful literals that every match starts with");
    bool ok = rx_pf_of_seq(x, s, &re->pf), whole = ok && simple && rx_seq_is_exact(s);
    rx_seq_free(s);
    memcpy(&x->fail, &outer, sizeof outer);
    if (whole || (simple && !ok && dictionary(x, hirs[0], &re->pf))) { RX_DEBUG("the regex is nothing but a search for literals: no engine needed"); return true; }
    /* a slow one is only worth it if the DFA would be slower still, having too many states */
    if (ok && (re->pf.fast || re->pf.kind == PF_AC)) return false;
    rx_prefilter pf = {0};
    if (ok) RX_DEBUG("dropping that prefilter, as it is not fast");
    re->pf = first_bytes(x, &re->fwd, &pf) ? pf : (rx_prefilter){0};
    if (re->pf.kind) RX_DEBUG("prefilter: search for the %u bytes that matches start with", re->pf.n);
    return false;
}

/* For rx_which: the literals that matches of any pattern start with, if all have some. */
static void set_prefilter(rx_ctx *x, rx_hir *const *hirs, size_t n, const rx_hir_props *pr, rx_regex *re)
{
    if (!n || (pr->looks_prefix & 1u << RX_L_START)) return;
    for (size_t i = 0; i < n; i++) if (!hirs[i]->minlen) return;
    rx_seq *volatile s = rx_pf_prefixes((const rx_hir *const *)hirs, n, true);
    if (!s) rx_fail(x, RX_E_NOMEM, 0, 0);
    rx_jmp outer;
    memcpy(&outer, &x->fail, sizeof outer);
    if (rx_setjmp(x->fail)) { rx_seq_free(s); memcpy(&x->fail, &outer, sizeof outer); rx_rethrow(x); }
    if (!rx_pf_of_seq(x, s, &re->aux) || !re->aux.fast || !re->aux.min_len) re->aux = (rx_prefilter){0};
    rx_seq_free(s);
    memcpy(&x->fail, &outer, sizeof outer);
}

/* Collects the group names of an HIR that did not come from a pattern. */
static void collect_names(rx_ctx *x, const rx_hir *h, rx_pattern_info *p, rx_buf *text, size_t *cap)
{
    if (h->kind == RX_H_CAP && h->name.ptr) {
        if (p->nnames >= *cap) p->names = rx_grow(x, p->names, p->nnames, cap, sizeof *p->names);
        p->names[p->nnames++] = (rx_name){h->min, text->len, h->name.len};
        if (text->cap - text->len < h->name.len) {
            char *t = rx_alloc(x, text->cap = 2 * (text->cap + h->name.len));
            if (text->len) memcpy(t, text->ptr, text->len);
            text->ptr = t;
        }
        memcpy(text->ptr + text->len, h->name.ptr, h->name.len);
        text->len += h->name.len;
    }
    if (h->kind == RX_H_CAP || h->kind == RX_H_REP) collect_names(x, h->u.sub, p, text, cap);
    if (h->kind == RX_H_CAT || h->kind == RX_H_ALT) for (uint32_t i = 0; i < h->n; i++) collect_names(x, h->u.subs[i], p, text, cap);
}

void rx_frontend(rx_ctx *x, const rx_str *pats, const rx_hir *const *hirs, size_t n, const rx_options *opt, rx_front *f)
{
    *f = (rx_front){.nslots = 2 * n};
    f->hirs = rx_alloc(x, n * sizeof *f->hirs);
    f->pat = rx_alloc(x, n * sizeof *f->pat);
    f->slot_base = rx_alloc(x, n * sizeof *f->slot_base);
    f->ngroups = rx_alloc(x, n * sizeof *f->ngroups);
    for (size_t i = 0; i < n; i++) {
        rx_pattern_info *p = &f->pat[i];
        *p = (rx_pattern_info){0};
        x->err.pattern = (uint32_t)i;
        if (hirs) {
            rx_buf text = {0};
            size_t cap = 0;
            f->hirs[i] = (rx_hir *)(uintptr_t)hirs[i];      /* nothing past here writes to it */
            collect_names(x, hirs[i], p, &text, &cap);
            p->name_text = text.ptr;
        } else {
            rx_parsed ps = rx_parse(x, (const uint8_t *)pats[i].ptr, pats[i].len, opt, NULL);
            f->hirs[i] = ps.hir;
            p->names = ps.names;
            p->nnames = ps.nnames;
            p->len = pats[i].len;
        }
        p->text = rx_alloc(x, p->len + 1);
        p->text[p->len] = 0;
        if (p->len) memcpy(p->text, pats[i].ptr, p->len);
        if (!hirs) p->name_text = p->text;
        f->ngroups[i] = p->ngroups = opt->captures == RX_CAPS_ALL ? max_group(f->hirs[i]) + 1 : opt->captures == RX_CAPS_IMPLICIT;
        f->slot_base[i] = (uint32_t)f->nslots;
        if (p->ngroups) f->nslots += 2 * ((size_t)p->ngroups - 1);
        if (f->nslots > UINT32_MAX / 2) rx_fail(x, RX_E_TOO_BIG, 0, 0);
        if (p->ngroups > f->max_groups) f->max_groups = p->ngroups;
        f->has_empty = f->has_empty || f->hirs[i]->minlen == 0;
    }
    f->utf8_empty = f->has_empty && !(opt->flags & (RX_BYTES | RX_EMPTY_ANYWHERE));
    x->err.pattern = 0;
}

/* Whether searches need the lazy DFAs. */
static bool lazy_fwd(const rx_regex *re) { return re->use_dfa && !re->all && (!re->tf || re->strategy == RX_S_REVERSE_SUFFIX || re->strategy == RX_S_REVERSE_INNER); }

/* Works out small DFAs in full. That takes longer to compile, but they never have to stop to think. */
static void small_dfa(rx_regex *re, const rx_options *opt)
{
    if (!RX_WITH_FULL_DFA || !(opt->flags & (RX_FULL_DFA | RX_NO_HYBRID)) || (opt->flags & RX_NO_DFA) || re->all || !re->use_dfa) return;
    if (re->fwd.n > opt->full_dfa_states) { RX_DEBUG("no full DFA, as the NFA has %u states, more than %u", re->fwd.n, opt->full_dfa_states); return; }
    if (re->fwd.looks & LOOKS_WORD_U) { RX_DEBUG("no full DFA, as they cannot do Unicode word boundaries"); return; }
    const size_t limit = opt->full_dfa_limit;
    rx_table_options f = {.flags = re->npat > 1 ? RX_T_PER_PATTERN : 0, .size_limit = 8 * limit, .table_limit = limit, .prefilter = re->pf.kind ? &re->pf : NULL};
    rx_table_options r = {.flags = RX_T_ALL | RX_T_ANCHORED | (re->npat > 1 ? RX_T_PER_PATTERN : 0), .size_limit = 8 * limit, .table_limit = limit};
    if (rx_table_new(&re->fwd, &f, &re->tf)) { RX_DEBUG("no full DFA, as the forward one is too large"); return; }
    if (rx_table_new(&re->rev, &r, &re->tr)) { RX_DEBUG("no full DFA, as the reverse one is too large"); rx_table_free(re->tf); re->tf = NULL; }
}

/* The options as they are followed. */
static rx_options effective(const rx_options *given)
{
    rx_options o = given ? *given : (rx_options){0};
    if (!o.nest_limit) o.nest_limit = 250;
    if (!o.size_limit) o.size_limit = (size_t)10 << 20;
    if (!o.dfa_cache) o.dfa_cache = (size_t)2 << 20;
    if (!o.onepass_limit) o.onepass_limit = (size_t)1 << 20;
    if (!o.full_dfa_limit) o.full_dfa_limit = 40 << 10;
    if (!o.full_dfa_states) o.full_dfa_states = 30;
    if (!o.has_line_terminator) o.line_terminator = '\n';
    if (o.captures == RX_CAPS_NONE) o.captures = RX_CAPS_IMPLICIT;      /* a match is no use without its span */
    if (!RX_WITH_LAZY_DFA) o.flags |= RX_WITH_FULL_DFA ? RX_NO_HYBRID : RX_NO_DFA;
    if (!RX_WITH_FULL_DFA) o.flags &= ~(uint32_t)RX_FULL_DFA;
    if (!RX_WITH_ONEPASS) o.flags |= RX_NO_ONEPASS;
    if (!RX_WITH_BACKTRACK) o.flags |= RX_NO_BACKTRACK;
    if (!RX_WITH_PREFILTER) { o.flags |= RX_NO_PREFILTER; o.prefilter = NULL; }
    return o;
}

#if RX_BATCH
/* Whether the engines are faster than batches where there are matches: from the first word they go to what ends the gap after it at once if that begins
 * with a rare byte, as in <b>.*?</b>. */
static bool straight_to_end(const rx_batch *q)
{
    const rx_batch_chain *const c = q->chain;
    if (q->kind != BATCH_CHAIN || c->lead || c->n < 3 || !c->v[1].gap) return false;
    const rx_batch_words *const w = c->v[2].words;
    for (uint32_t i = 0; i < w->n; i++) if (w->v[i].low[0] || rx_byte_rank(w->v[i].text[0]) >= RARE_END) return false;
    return true;
}
#endif
static void plan_batch(rx_ctx *x, rx_hir *const *hirs, size_t n, const rx_options *opt, bool copy, rx_regex *re)
{
#if RX_BATCH
    if (n != 1 || re->all || (opt->flags & RX_PIKE_ONLY) == RX_PIKE_ONLY) return;
    const rx_prefilter *const pf = re->strategy >= RX_S_REVERSE_SUFFIX ? &re->aux : &re->pf;
    const bool rare = re->strategy == RX_S_REVERSE_ANCHORED || (pf->fast && (re->strategy == RX_S_LITERAL || (pf->nlits == 1 && pf->min_len > 1)));
    rx_batch_plan(x, hirs[0], re->max_groups, rare, pf->fast && re->strategy < RX_S_REVERSE_SUFFIX, copy, opt->line_terminator == '\n', &re->batch);
    re->ahead = re->batch.kind && !straight_to_end(&re->batch);
    if (re->batch.kind) RX_DEBUG("rx_next_batch can find many matches at once, as a \"%s\"", batches[re->batch.kind]);
#else
    (void)x; (void)hirs; (void)n; (void)opt; (void)copy; (void)re;
#endif
}

static void compile(rx_ctx *x, const rx_str *pats, const rx_hir *const *given, size_t n, const rx_options *opt, rx_regex *re)
{
    rx_front f;
    rx_frontend(x, pats, given, n, opt, &f);
    rx_hir *const *hirs = f.hirs;
    re->npat = (uint32_t)n;
    re->pat = f.pat;
    re->nslots = f.nslots;
    re->max_groups = f.max_groups;
    re->utf8_empty = f.utf8_empty;
    rx_hir_props *props = rx_alloc(x, n * sizeof *props);
    for (size_t i = 0; i < n; i++) props[i] = rx_hir_properties(hirs[i]);
    const rx_hir_props pr = rx_hir_props_union(props, n);
    re->static_groups = opt->captures ? 1 : pr.static_groups == RX_INF ? RX_NONE : pr.static_groups + (size_t)1;
    re->all = (opt->flags & RX_MATCH_ALL) != 0;
    for (size_t i = 0; i < n; i++) {
        enum { LONGEST = 4000 };
        if (!hirs[i]->minlen || hirs[i]->maxlen > LONGEST || re->all) { re->reach = 0; break; }
        if (hirs[i]->maxlen > re->reach) re->reach = hirs[i]->maxlen;
    }
    re->dfa_budget = opt->dfa_cache;
    re->use_back = !(opt->flags & RX_NO_BACKTRACK) && !re->all;
    rx_nfa_opts no = rx_nfa_options(opt, &f, false);
    rx_nfa_compile(x, hirs, n, &no, &re->fwd);
    if (re->max_groups > 1 && !re->all && !(opt->flags & RX_NO_ONEPASS)) {
        if (rx_onepass_build(x, &re->fwd, true, false, opt->onepass_limit, &re->one)) RX_DEBUG("one-pass DFA built: %u states", re->one.n);
        else RX_DEBUG("no one-pass DFA: the regex is not one-pass, or it would be too large");
    }

    const bool own = !(opt->flags & RX_NO_PREFILTER) && !opt->prefilter;
    if (re->all) { if (own) set_prefilter(x, hirs, n, &pr, re); }
    else if (opt->prefilter && !(pr.looks_prefix & 1u << RX_L_START)) { re->pf = *opt->prefilter; re->pf.owner = NULL; }
    else if (own && choose_prefilter(x, hirs, n, &pr, re)) { re->strategy = RX_S_LITERAL; plan_batch(x, hirs, n, opt, given != NULL, re); return; }
    if (!(opt->flags & RX_NO_DFA) && re->all) re->use_dfa = true;       /* only for rx_which */
    else if (!(opt->flags & RX_NO_DFA)) {
        /* The reversed program can be larger than the forward one. If it is too large, that only
         * costs the DFA, so catch the error here. */
        rx_jmp outer;
        memcpy(&outer, &x->fail, sizeof outer);
        if (!rx_setjmp(x->fail)) {
            no.reverse = true;
            rx_nfa_compile(x, hirs, n, &no, &re->rev);
            re->use_dfa = true;
            rx_hir *prefix = NULL;
            rx_strategy s = rx_choose(x, hirs, n, &pr, own, re->pf.fast, &re->aux, &prefix);
            if (s == RX_S_REVERSE_INNER) rx_nfa_compile(x, &prefix, 1, &no, &re->before);
            re->strategy = (uint8_t)s;
        }
        memcpy(&x->fail, &outer, sizeof outer);
        if (x->err.code == RX_E_NOMEM) rx_rethrow(x);
        if (x->err.code) RX_DEBUG("doing without DFAs, as the reverse NFA failed to compile: %s", rx_strerror(x->err.code));
        x->err = (rx_error){0};
    }
    plan_batch(x, hirs, n, opt, given != NULL, re);
}

static rx_status compile_any(const rx_str *pats, const rx_hir *const *hirs, size_t n, const rx_options *opt, rx_regex **out, rx_error *err)
{
    rx_ctx x;
    memset(&x, 0, sizeof x);
    rx_regex *volatile re = NULL;
    *out = NULL;
    RX_DEBUG("compiling a regex of %zu patterns", n);
    if (rx_setjmp(x.fail)) {
        rx_ctx_free(&x);
        RX_DEBUG("failed: %s", rx_strerror(x.err.code));
        if (err) *err = x.err;
        return x.err.code;
    }
    if (n >= UINT32_MAX / 4) rx_fail(&x, RX_E_TOO_BIG, 0, 0);
    re = rx_alloc(&x, sizeof *re);
    memset(re, 0, sizeof *re);
    for (size_t i = 0; pats && i < n; i++) RX_DEBUG("pattern %zu: %.*s", i, (int)(pats[i].len > 1000 ? 1000 : pats[i].len), pats[i].ptr);
    const rx_options o = re->opt = effective(opt);
    compile(&x, pats, hirs, n, &o, re);
    small_dfa(re, &o);
    if (o.flags & RX_NO_HYBRID) {
        if (re->strategy != RX_S_LITERAL && re->strategy != RX_S_REVERSE_ANCHORED) re->strategy = RX_S_CORE;
        if (!re->tf) { re->use_dfa = false; if (re->strategy != RX_S_LITERAL) re->strategy = RX_S_CORE; }
    }
    RX_DEBUG("using the %s strategy, prefilter: %s, DFA: %s", strategies[re->strategy], rx_describe(re).prefilter,
             !re->use_dfa ? "none" : re->tf ? "full" : "lazy");
    re->ctx.blocks = x.blocks;
    *out = re;
    if (err) *err = (rx_error){0};
    return RX_OK;
}

rx_status rx_compile_set(const rx_str *pats, size_t n, const rx_options *opt, rx_regex **out, rx_error *err) { return compile_any(pats, NULL, n, opt, out, err); }
rx_status rx_compile_hir(const rx_hir *const *hirs, size_t n, const rx_options *opt, rx_regex **out, rx_error *err) { return compile_any(NULL, hirs, n, opt, out, err); }

rx_status rx_compile(const char *pattern, size_t len, const rx_options *opt, rx_regex **out, rx_error *err)
{
    return rx_compile_set(&(rx_str){pattern, len}, 1, opt, out, err);
}

void rx_free(rx_regex *re)
{
    if (!re) return;
    rx_table_free(re->tf);
    rx_table_free(re->tr);
    rx_ctx x;
    x.blocks = re->ctx.blocks;          /* re lives in one of these */
    rx_ctx_free(&x);
}

/* Gives a cache the lazy DFA it needs, or takes it away; false if that fails. */
static bool fit_dfa(rx_dfa **d, bool want, const rx_nfa *nfa, size_t budget, bool all, bool tag_start)
{
    if (want) *d = rx_dfa_new(*d, nfa, budget, all, tag_start, NULL, true);
    else { rx_dfa_free(*d); *d = NULL; }
    return !want || *d;
}

static void drop_groups(rx_cache *c)
{
    for (uint32_t i = 0; i < c->ngroups; i++) rx_dfa_free(c->groups[i].d);
    free(c->groups);
    c->groups = NULL;
    c->ngroups = c->cap_groups = 0;
    c->rest = c->pause = 0;
}

bool rx_cache_reset(rx_cache *c, const rx_regex *re)
{
    const size_t budget = re->dfa_budget;
    const bool dfa = lazy_fwd(re);
    drop_groups(c);
    c->pike = rx_pike_new(c->pike, &re->fwd, re->nslots);
    c->slots = rx_fit(c->slots, &c->slots_room, (re->nslots + 1) * sizeof *c->slots);
    if (re->use_back) c->back = rx_back_new(c->back, 0);
    else { rx_back_free(c->back); c->back = NULL; }
    c->luck = (rx_luck){0};
    c->near = 0;
    c->masks = 0;
    c->ahead.i = c->ahead.n = c->ahead.wait = c->ahead.used = c->ahead.wasted = 0;
    bool ok = c->pike && c->slots && (!re->use_back || c->back);
    ok &= fit_dfa(&c->set, re->use_dfa && re->all, &re->fwd, budget, true, re->aux.kind != PF_NONE);
    ok &= fit_dfa(&c->fwd, dfa, &re->fwd, budget, false, re->pf.kind != PF_NONE);
    ok &= fit_dfa(&c->rev, dfa, &re->rev, budget, true, false);
    ok &= fit_dfa(&c->before, re->strategy == RX_S_REVERSE_INNER, &re->before, budget, true, false);
    /* one that groups can stand in for need not be given a second chance */
    rx_dfa *const whole = c->set ? c->set : c->fwd;
    if (ok && whole && re->npat >= GROUP_MIN) rx_dfa_patience(whole, 1, 0);
    return ok;
}

rx_cache *rx_cache_new(const rx_regex *re)
{
    rx_cache *c = calloc(1, sizeof *c);
    if (c && !rx_cache_reset(c, re)) { rx_cache_free(c); return NULL; }
    if (c) RX_DEBUG("cache made: %zu bytes", rx_cache_memory(re, c));
    return c;
}

void rx_cache_free(rx_cache *c)
{
    if (!c) return;
    drop_groups(c);
    rx_pike_free(c->pike);
    rx_back_free(c->back);
    rx_dfa_free(c->set);
    rx_dfa_free(c->fwd);
    rx_dfa_free(c->rev);
    rx_dfa_free(c->before);
    free(c->slots);
    free(c->ahead.m);
    free(c);
}

size_t rx_cache_memory(const rx_regex *re, const rx_cache *c)
{
    const rx_dfa *const d[] = {c->fwd, c->rev, c->set, c->before};
    size_t n = sizeof *c + c->slots_room + c->ahead.room + rx_pike_memory(c->pike) + (c->back ? rx_back_memory(c->back) : 0);
    (void)re;                           /* a cache that has been used for others can be larger than this one needs */
    for (size_t i = 0; i < sizeof d / sizeof *d; i++) if (d[i]) n += rx_dfa_memory(d[i]);
    n += c->cap_groups * sizeof *c->groups;
    for (uint32_t i = 0; i < c->ngroups; i++) n += rx_dfa_memory(c->groups[i].d);
    return n;
}

/* ---- searching ------------------------------------------------------------------------------ */

/* What the caller needs to know: whether there is a match (and where it ends), where it is, or all of its groups. */
typedef enum { WANT_BOOL, WANT_SPAN, WANT_GROUPS } want;

/* The engines that need no DFA: the fastest that can do it. */
static bool search_nfa(const rx_regex *re, rx_cache *c, const rx_input *in, uint32_t start, rx_match *m, want w)
{
    size_t nslots = w == WANT_BOOL ? 0 : w == WANT_SPAN ? 2 * (size_t)re->npat : re->nslots;
    int r = RX_GAVE_UP;
    RX_TRACE("searching %zu..%zu with the %s", in->start, in->end, re->use_back && !in->earliest ? "backtracker" : "Pike VM");
    if (re->use_back && !in->earliest) r = rx_back_search(c->back, &re->fwd, in, start, &re->pf, c->slots, nslots, &m->end, &m->pattern);
    if (r == RX_GAVE_UP && re->use_back && !in->earliest) RX_TRACE("the backtracker gave up, as the text is too long for it; going on with the Pike VM");
    if (r == RX_GAVE_UP) r = rx_pike_search(c->pike, &re->fwd, in, start, re->all, &re->pf, c->slots, nslots, &m->end, &m->pattern);
    if (r == RX_NOMATCH) return false;
    m->start = w == WANT_BOOL ? m->end : c->slots[2 * (size_t)m->pattern];
    return true;
}

/* The two halves of a search with a DFA: the full one if there is one. */
static int dfa_fwd(const rx_regex *re, rx_cache *c, const rx_input *in, rx_match *m)
{
    RX_TRACE("searching %zu..%zu with the %s DFA", in->start, in->end, re->tf ? "full" : "lazy");
    if (!re->tf) return rx_dfa_fwd(c->fwd, in, &re->pf, &m->end, &m->pattern);
    rx_half h;
    int r = rx_table_find_end(re->tf, in, &h);
    if (r == RX_MATCH) { m->end = h.at; m->pattern = h.pattern; }
    return r;
}
/* From m->end. A copy of the input with another end would cost more than a short search. */
static int dfa_rev(const rx_regex *re, rx_cache *c, const rx_input *in, uint32_t pattern, rx_match *m)
{
    uint32_t p;
    if (!re->tr) return rx_dfa_rev(c->rev, in, m->end, pattern, RX_NONE, &m->start, pattern == RX_INF ? &m->pattern : &p);
    rx_half h;
    rx_input back = *in;
    back.end = m->end;
    int r = rx_table_rev(re->tr, &back, pattern == RX_INF ? 0 : pattern + 1, false, &h);
    if (r == RX_MATCH) { m->start = h.at; m->pattern = h.pattern; }
    return r;
}

/* ---- large sets ----------------------------------------------------------------------------- */

/* A DFA for many patterns such as `a.*b` can need a state for every combination of those that have begun. When it gives up for
 * that, the patterns are dealt into groups with a DFA each, and groups that give up are split again. That takes a
 * pass over the text for every group, but each is far faster than the Pike VM. */
static bool cache_was_full(const rx_dfa *d) { size_t at; return rx_dfa_why(d, &at) == RX_WHY_CACHE; }

static rx_dfa *new_group(const rx_regex *re, const rx_cache *c, uint32_t lo, uint32_t hi)
{
    rx_dfa *d = rx_dfa_part(c->set ? c->set : c->fwd, re->dfa_budget / GROUP_SHARE, lo, hi);
    if (d) rx_dfa_patience(d, GROUP_CLEARS, GROUP_BYTES);
    return d;
}
/* Makes the first groups, or two out of group g. False: that cannot be done. */
static RX_COLD bool split(const rx_regex *re, rx_cache *c, uint32_t g)
{
    const uint32_t first = re->npat <= FEW_PATTERNS ? FEW_GROUPS : FIRST_GROUPS, more = c->ngroups ? 1 : re->npat < first ? re->npat : first;
    if (c->ngroups && (c->ngroups == MAX_GROUPS || c->groups[g].hi - c->groups[g].lo < 2)) return false;
    if (c->ngroups + more > c->cap_groups) {
        const uint32_t cap = 2 * (c->ngroups + more);
        group *const p = realloc(c->groups, cap * sizeof *p);
        if (!p) return false;
        c->groups = p;
        c->cap_groups = cap;
    }
    if (c->ngroups) {
        const group old = c->groups[g];
        const uint32_t mid = old.lo + (old.hi - old.lo) / 2;
        rx_dfa *const a = new_group(re, c, old.lo, mid), *const b = a ? new_group(re, c, mid, old.hi) : NULL;
        if (!b) { rx_dfa_free(a); return false; }
        rx_dfa_free(old.d);
        memmove(&c->groups[g + 2], &c->groups[g + 1], (c->ngroups - g - 1) * sizeof *c->groups);
        c->groups[g] = (group){a, old.lo, mid, false};
        c->groups[g + 1] = (group){b, mid, old.hi, false};
        c->ngroups++;
    } else {
        for (uint32_t i = 0; i < more; i++) {
            const uint32_t lo = (uint32_t)((uint64_t)re->npat * i / more), hi = (uint32_t)((uint64_t)re->npat * (i + 1) / more);
            rx_dfa *const d = new_group(re, c, lo, hi);
            if (!d) { drop_groups(c); return false; }
            c->groups[c->ngroups++] = (group){d, lo, hi, false};
        }
    }
    RX_DEBUG("the DFA of a set has too many states: now %u groups of patterns", c->ngroups);
    return true;
}
/* Group g gave up. True: try again there, with g and perhaps the one after it standing in for it. A group that cannot be split is from
 * then on to clear its cache as often as it takes: it is small, and what else there is goes through all patterns for every byte. */
static RX_COLD bool divide(const rx_regex *re, rx_cache *c, uint32_t g)
{
    group *const q = &c->groups[g];
    if (!cache_was_full(q->d) || q->stays) return false;        /* or there is no memory */
    if (c->ngroups < MAX_GROUPS && q->hi - q->lo > 1) return split(re, c, g);
    rx_dfa_patience(q->d, UINT32_MAX, 0);
    return q->stays = true;
}
/* Whether to go on with groups, now that the DFA for all has given up. That one is tried again, but less and less often. */
static RX_COLD bool turn_to_groups(const rx_regex *re, rx_cache *c, const rx_dfa *whole)
{
    if (re->npat < GROUP_MIN || !cache_was_full(whole) || (!c->ngroups && !split(re, c, 0))) return false;
    c->pause = c->pause ? c->pause + (c->pause < SIZE_MAX / 2 ? c->pause : 0) : FIRST_PAUSE;
    c->rest = c->pause;
    return true;
}
static inline void searched(rx_cache *c, size_t n) { c->rest = c->rest > n + 1 ? c->rest - n - 1 : 0; }

/* For the tests. */
size_t rx_cache_groups(const rx_cache *c) { return c->ngroups; }

static __attribute__((noinline)) int which_grouped(const rx_regex *re, rx_cache *c, const rx_input *in, uint8_t *matched, size_t *count)
{
    size_t n = 0, k;
    memset(matched, 0, re->npat);
    for (uint32_t g = 0; g < c->ngroups;) {
        if (rx_dfa_part_which(c->groups[g].d, in, &re->aux, matched, &k) != DFA_GAVE_UP) { n += k; g++; continue; }
        const uint32_t lo = c->groups[g].lo, hi = c->groups[g].hi;
        if (!divide(re, c, g)) { searched(c, in->end - in->start); return RX_GAVE_UP; }
        memset(matched + lo, 0, hi - lo);
    }
    *count = n;
    searched(c, in->end - in->start);
    return n > 0;
}

/* The leftmost match of all groups, and of those that start there the one of the first pattern. Groups look at one stretch of the
 * text after the other for where matches start, and at no more than they need to beat the best so far. A stretch reaches at least as
 * far as the one before had to look, so no group sees any of the text more than twice, whatever the patterns. */
enum { STRETCH = 256 };
static __attribute__((noinline)) int search_grouped(const rx_regex *re, rx_cache *c, const rx_input *in, rx_match *m, want w)
{
    const bool plain = !in->anchored && re->fwd.start != re->fwd.start_unanchored, any = w == WANT_BOOL && in->earliest;
    rx_input part = *in;
    uint32_t p = 0;
    size_t seen = in->start;
    for (size_t len = STRETCH;; len *= 4) {
        size_t limit = !plain || in->end - part.start <= len ? in->end : part.start + len;
        if (limit < seen) limit = seen;
        const size_t next = limit;
        bool found = false;
        for (uint32_t g = 0; g < c->ngroups;) {
            size_t end = 0, start = part.start;
            const int r = rx_dfa_fwd_until(c->groups[g].d, &part, limit, &end, &p);
            if (r == DFA_GAVE_UP) {
                if (!divide(re, c, g)) { searched(c, in->end - in->start); return RX_GAVE_UP; }
                continue;
            }
            g++;
            if (r == DFA_NOMATCH) { if (end > seen) seen = end; continue; }
            if (any) { *m = (rx_match){end, end, p}; searched(c, end - in->start); return RX_MATCH; }
            uint32_t same;
            if (plain && rx_dfa_rev(c->rev, &part, end, p, RX_NONE, &start, &same) != DFA_MATCH) { searched(c, in->end - in->start); return RX_GAVE_UP; }
            if (found && start >= m->start) continue;
            *m = (rx_match){start, end, p};
            found = true;
            if (start == part.start) break;
            limit = start - 1;
        }
        if (found || next == in->end) { searched(c, (found ? m->end : in->end) - in->start); return found; }
        part.start = next + 1;
    }
}

/* With in->earliest, what matters is which match ends first. If several do there, it is the one that starts first; and then the one of
 * the first pattern. The stretches are all from the start here, but as each is much longer than the last that adds little. */
static __attribute__((noinline)) int shortest_grouped(const rx_regex *re, rx_cache *c, const rx_input *in, rx_match *m, want w)
{
    static const rx_prefilter none = {0};
    const bool plain = !in->anchored && re->fwd.start != re->fwd.start_unanchored;
    rx_input part = *in;
    for (size_t len = STRETCH;; len *= 4) {
        const size_t limit = in->end - in->start <= len ? in->end : in->start + len;
        bool found = false;
        part.end = limit;
        for (uint32_t g = 0; g < c->ngroups;) {
            size_t end = 0, start = in->start;
            uint32_t p = 0, same;
            const int r = rx_dfa_fwd(c->groups[g].d, &part, &none, &end, &p);
            if (r == DFA_GAVE_UP) {
                if (!divide(re, c, g)) goto gave_up;
                continue;
            }
            g++;
            if (r == DFA_NOMATCH) continue;
            if (plain && rx_dfa_rev(c->rev, &part, end, p, RX_NONE, &start, &same) != DFA_MATCH) goto gave_up;
            if (found && end == m->end && start >= m->start) continue;
            *m = (rx_match){start, end, p};
            found = true;
            part.end = end;
        }
        if (found || limit == in->end) {
            searched(c, limit - in->start);
            if (found && w == WANT_BOOL) m->start = m->end;
            return found;
        }
    }
gave_up:
    searched(c, in->end - in->start);
    return RX_GAVE_UP;
}
/* And all the patterns that match there. */
static __attribute__((noinline)) int which_shortest(const rx_regex *re, rx_cache *c, const rx_input *in, uint8_t *matched, size_t *count)
{
    rx_input part = *in;
    memset(matched, 0, re->npat);
    for (size_t len = STRETCH;; len *= 4) {
        const size_t limit = in->end - in->start <= len ? in->end : in->start + len;
        size_t n = 0, k, end;
        part.end = limit;
        for (uint32_t g = 0; g < c->ngroups;) {
            const group *const q = &c->groups[g];
            if (rx_dfa_part_which(q->d, &part, &re->aux, matched, &k) == DFA_GAVE_UP) {
                if (!divide(re, c, g)) { searched(c, in->end - in->start); return RX_GAVE_UP; }       /* it has marked nothing yet */
                continue;
            }
            g++;
            if (!k) continue;
            rx_dfa_why(q->d, &end);
            if (end < part.end) { memset(matched, 0, q->lo); n = 0; }
            part.end = end;
            n += k;
        }
        if (n || limit == in->end) { searched(c, limit - in->start); *count = n; return n > 0; }
    }
}

/* ---- the ways to search --------------------------------------------------------------------- */

/* The ways of strategy.c. RX_GAVE_UP: do it the ordinary way. */
static int search_reverse(const rx_regex *re, rx_cache *c, const rx_input *in, rx_match *m, want w)
{
    static const rx_prefilter none = {0};
    rx_input part = *in;
    RX_TRACE("searching %zu..%zu by the %s strategy", in->start, in->end, strategies[re->strategy]);
    if (re->strategy == RX_S_REVERSE_ANCHORED) {
        m->end = in->end;
        return dfa_rev(re, c, &part, RX_INF, m);
    }
    const bool inner = re->strategy == RX_S_REVERSE_INNER;
    size_t from = in->start, floor = 0, seen = 0;       /* seen: how far scans forward have looked */
    rx_span lit;
    for (; rx_prefilter_find(&re->aux, in->hay, from, in->end, &lit); from = lit.start + 1, floor = lit.end) {
        /* Looking at the same text again and again would take quadratic time. */
        if (lit.start < seen) { RX_TRACE("literal at %zu, but have been past that already: another way, as this one would be quadratic", lit.start); return RX_GAVE_UP; }
        int r = rx_dfa_rev(inner ? c->before : c->rev, in, inner ? lit.start : lit.end, RX_INF, floor, &m->start, &m->pattern);
        if (r == DFA_GAVE_UP) return r;
        if (r == DFA_NOMATCH) continue;
        if (!inner && w == WANT_BOOL && in->earliest) { m->end = lit.end; return RX_MATCH; }
        part.start = m->start;
        part.anchored = true;
        r = rx_dfa_fwd(c->fwd, &part, &none, &m->end, &m->pattern);
        if (r != DFA_NOMATCH) return r;
        if (!inner) return RX_GAVE_UP;                  /* cannot be */
        seen = m->end;
    }
    return RX_NOMATCH;
}

/* Not for one pattern alone. */
static inline bool groups_can(const rx_input *in) { return !(in->anchored && in->only_pattern); }

static bool search_once(const rx_regex *re, rx_cache *c, const rx_input *in, rx_match *m, want w)
{
    rx_input rest;                      /* `in` may come to point to it, until the end */
    /* the shortest match can be a literal other than the preferred one */
    if (re->strategy == RX_S_LITERAL && (!in->earliest || w == WANT_BOOL)) {
        rx_span s;
        if (!(in->anchored ? rx_prefilter_prefix : rx_prefilter_find)(&re->pf, in->hay, in->start, in->end, &s)) return false;
        *m = (rx_match){s.start, s.end, 0};
        c->slots[0] = m->start;
        c->slots[1] = m->end;
        return true;
    }
    if (re->use_dfa && !re->all) {
        int r = RX_GAVE_UP;
        if (re->strategy != RX_S_CORE && !in->anchored && (!in->earliest || w == WANT_BOOL)) r = search_reverse(re, c, in, m, w);
        if (r == RX_NOMATCH) return false;
        if (r == RX_MATCH && w == WANT_BOOL) { m->start = m->end; return true; }
        if (r == RX_GAVE_UP) {
            if (re->strategy != RX_S_CORE && !in->anchored) RX_TRACE("that did not work out; searching the ordinary way");
            const bool plain = !in->anchored && re->fwd.start != re->fwd.start_unanchored;
            if (RX_UNLIKELY(c->rest) && groups_can(in)) {
            grouped:
                r = (in->earliest ? shortest_grouped : search_grouped)(re, c, in, m, w);
                if (r == RX_NOMATCH) return false;
                if (r == RX_MATCH && w == WANT_BOOL) { m->start = m->end; return true; }
                goto placed;
            }
            if (plain && w != WANT_BOOL && !in->earliest && !re->tf) {
                r = rx_dfa_hop(c->fwd, in, &re->pf, &m->start, &m->end, &m->pattern);
                if (r == DFA_NOMATCH) return false;
                if (r == DFA_MATCH) goto placed;
                if (m->start != in->start) { rest = *in; rest.start = m->start; in = &rest; }
            }
            r = dfa_fwd(re, c, in, m);
            if (r == DFA_NOMATCH) return false;
            if (r == DFA_MATCH) {
                if (w == WANT_BOOL) { m->start = m->end; return true; }
                if (!plain) m->start = in->start;
                else r = dfa_rev(re, c, in, m->pattern, m);
            } else if (!re->tf && groups_can(in) && turn_to_groups(re, c, c->fwd)) goto grouped;
        }
    placed:
        if (r == DFA_MATCH) {
            if (w == WANT_SPAN) return true;
            if (re->max_groups == 1) {
                c->slots[2 * (size_t)m->pattern] = m->start;
                c->slots[2 * (size_t)m->pattern + 1] = m->end;
                return true;
            }
            /* The span is known; another engine only has to redo that part to place the groups. */
            rx_input span = *in;
            span.start = m->start;
            span.end = m->end;
            span.anchored = true;
            span.earliest = false;
            RX_TRACE("match at %zu..%zu; finding its groups with the %s", m->start, m->end, re->one.n ? "one-pass DFA" : "other engines");
            if (re->one.n) return rx_onepass_search(&re->one, &re->fwd, &span, re->one.pat_start[m->pattern], c->slots, &m->end, &m->pattern);
            return search_nfa(re, c, &span, re->fwd.pat_start[m->pattern], m, w);
        }
    }
    if (re->use_dfa && !re->all) RX_TRACE("the DFA gave up");
    return search_nfa(re, c, in, in->anchored && in->only_pattern ? rx_nfa_start_for(&re->fwd, in) : RX_INF, m, w);
}

static bool search(const rx_regex *re, rx_cache *c, const rx_input *in, rx_match *m, want w)
{
    if (in->start > in->end || in->end > in->len || (in->anchored && in->only_pattern > re->npat)) return false;
    if (re->strategy == RX_S_LITERAL && w == WANT_SPAN && !in->anchored && !in->earliest) {     /* as search_once() would, but at once */
        rx_span s;
        if (!rx_prefilter_find(&re->pf, in->hay, in->start, in->end, &s)) return false;
        *m = (rx_match){s.start, s.end, 0};
        return true;
    }
    if (!search_once(re, c, in, m, w)) return false;
    if (RX_LIKELY(!re->utf8_empty)) return true;
    /* An empty match inside a codepoint does not count: look for the next one. Only an empty match
     * can end there, so checking the end is enough. */
    rx_input next = *in;
    while (m->end < in->len && (in->hay[m->end] & 0xC0) == 0x80) {
        if (in->anchored || ++next.start > next.end || !search_once(re, c, &next, m, w)) return false;
    }
    return true;
}

rx_input rx_input_of(const void *hay, size_t len) { return (rx_input){.hay = hay, .len = len, .end = len}; }
rx_iter rx_iter_of(const void *hay, size_t len) { return (rx_iter){rx_input_of(hay, len), RX_NONE, 0}; }

/* For when the first attempt of rx_is_match was not made, or not enough: r is what came of it. */
static __attribute__((noinline)) bool has_otherwise(const rx_regex *re, rx_cache *c, const void *hay, size_t len, int r)
{
    rx_input in = rx_input_of(hay, len);
    rx_match m;
    in.earliest = true;
    if (!re->all && !re->utf8_empty && (r == DFA_GAVE_UP ? turn_to_groups(re, c, c->fwd) : c->rest > 0)) {
        r = search_grouped(re, c, &in, &m, WANT_BOOL);
        if (r != RX_GAVE_UP) return r;
    }
    if (r == DFA_GAVE_UP) {
        RX_TRACE("the DFA gave up");
        return search_nfa(re, c, &in, RX_INF, &m, WANT_BOOL);
    }
    return search(re, c, &in, &m, WANT_BOOL);
}

bool rx_is_match(const rx_regex *re, rx_cache *c, const void *hay, size_t len)
{
    if (re->strategy == RX_S_LITERAL) return rx_pf_start(&re->pf, hay, 0, len) != RX_NONE;
    int r = DFA_UNSURE;
    if (c->fwd && !c->rest && !re->tf && re->strategy == RX_S_CORE && !re->utf8_empty) {
        RX_TRACE("searching 0..%zu with the lazy DFA", len);
        r = rx_dfa_has(c->fwd, hay, len, &re->pf);
        if (r >= 0) return r;
    }
    return has_otherwise(re, c, hay, len, r);
}

bool rx_shortest_match(const rx_regex *re, rx_cache *c, const rx_input *in, size_t *end)
{
    rx_input first = *in;
    rx_match m;
    first.earliest = true;
    if (!search(re, c, &first, &m, WANT_BOOL)) return false;
    *end = m.end;
    return true;
}

bool rx_find_half(const rx_regex *re, rx_cache *c, const rx_input *in, rx_half *h)
{
    rx_match m;
    if (!search(re, c, in, &m, WANT_BOOL)) return false;
    *h = (rx_half){m.end, m.pattern};
    return true;
}

bool rx_find(const rx_regex *re, rx_cache *c, const rx_input *in, rx_match *m) { return search(re, c, in, m, WANT_SPAN); }

void rx_fill_groups(const rx_nfa *nfa, uint32_t pattern, const size_t *slots, rx_span *groups, size_t n)
{
    const size_t have = nfa->ngroups[pattern];
    const size_t *s = slots + 2 * (size_t)pattern;
    for (size_t g = 0; g < n; g++) {
        const size_t a = g < have ? s[0] : RX_NONE, b = g < have ? s[1] : RX_NONE;
        /* a group can be open but unfinished on the winning path, as in (a|(b)*c); that is no match */
        const bool whole = a != RX_NONE && b != RX_NONE;
        groups[g] = (rx_span){whole ? a : RX_NONE, whole ? b : RX_NONE};
        s = slots + nfa->slot_base[pattern] + 2 * g;
    }
}

/* The match and its groups in one pass, if starts are not too hard to find. DFA_UNSURE: do it the ordinary way, from m->start
 * on. Not part of search_once(), as that has to stay small for the sake of short matches. */
static __attribute__((noinline)) int at_once(const rx_regex *re, rx_cache *c, const rx_input *in, rx_match *m)
{
    const uint32_t start = re->one.pat_start[0];
    if (in->start > in->end || in->end > in->len || (in->anchored && in->only_pattern > re->npat)) return DFA_NOMATCH;
    RX_TRACE("searching %zu..%zu with the one-pass DFA", in->start, in->end);
    if (!in->anchored && re->fwd.start != re->fwd.start_unanchored)
        return rx_onepass_hop(&re->one, &re->fwd, in, start, &re->pf, &c->luck, c->slots, &m->start, &m->end, &m->pattern);
    m->start = in->start;
    return rx_onepass_search(&re->one, &re->fwd, in, start, c->slots, &m->end, &m->pattern) ? DFA_MATCH : DFA_NOMATCH;
}

bool rx_captures(const rx_regex *re, rx_cache *c, const rx_input *in, rx_match *m, rx_span *groups, size_t n)
{
    rx_input rest;
    if (c->luck.rest) c->luck.rest--;
    else if (re->one.n && re->npat == 1 && re->strategy == RX_S_CORE && !in->earliest && !re->utf8_empty) {
        const int r = at_once(re, c, in, m);
        if (r == DFA_NOMATCH) return false;
        if (r == DFA_MATCH) { rx_fill_groups(&re->fwd, m->pattern, c->slots, groups, n); return true; }
        rest = *in;
        rest.start = m->start;
        in = &rest;
    }
    if (!search(re, c, in, m, WANT_GROUPS)) return false;
    rx_fill_groups(&re->fwd, m->pattern, c->slots, groups, n);
    return true;
}

size_t rx_which(const rx_regex *re, rx_cache *c, const rx_input *in, uint8_t *matched)
{
    size_t count;
    memset(matched, 0, re->npat);
    if (in->start > in->end || in->end > in->len || (in->anchored && in->only_pattern > re->npat)) return 0;
    if (c->set) {
        if (RX_UNLIKELY(c->rest) && groups_can(in)) goto grouped;
        if (rx_dfa_which(c->set, in, &re->aux, matched, &count) != DFA_GAVE_UP) return count;
        if (!groups_can(in) || !turn_to_groups(re, c, c->set)) goto pike;
    grouped:
        if ((in->earliest ? which_shortest : which_grouped)(re, c, in, matched, &count) != RX_GAVE_UP) return count;
    }
pike:
    return rx_pike_which(c->pike, &re->fwd, in, re->all, re->utf8_empty, matched, re->npat);
}

/* Always inline: with rx_next_batch as another caller GCC stops doing that by itself, which costs matches of a few bytes 5%. */
static inline __attribute__((always_inline)) bool advance(const rx_regex *re, rx_cache *c, rx_iter *it, rx_match *m, rx_span *groups, size_t n)
{
#define FIND() (groups ? rx_captures(re, c, &it->in, m, groups, n) : rx_find(re, c, &it->in, m))
    if (!FIND()) return false;
    /* an empty match right where the last match ended is not a new one: step over it */
    if (m->start == m->end && m->end == it->last_end) {
        it->in.start++;
        if (!FIND()) return false;
    }
#undef FIND
    it->in.start = it->last_end = m->end;
    return true;
}

#if RX_BATCH
/* rx_next for patterns with a shape: after a few matches it finds the next ones with rx_next_batch and hands them out one by one.
 * The iterator always stands where the last match it gave out ended, so whatever is done with it or the cache, what was found ahead can be
 * dropped. As these patterns have no empty matches, where it stands tells which match is next.
 * Work that nobody asks for has limits: at most four times as many matches as were asked for, and about AHEAD_TEXT of text; and if
 * it keeps being for nothing, as when a caller only takes the first ten from each text, it is begun later and later. A match that is there already
 * saves about as much time as it takes to search WORTH bytes. */
enum { AHEAD_FIRST = 16, AHEAD_MOST = 256, AHEAD_TEXT = 1 << 16, AHEAD_SPANS = 64, AHEAD_BYTES = 1 << 15, WORTH = 64, WAIT_LEAST = 8, WAIT_MOST = 1024, OWN_TAGS = 1 << 24 };
uint32_t rx_ahead_after = WAIT_LEAST;

/* One that no other iterator has. Those below OWN_TAGS are not tags: an iterator counts its matches with them. */
static uint64_t new_tag(uint64_t last)
{
    static uint64_t taken;
    if (last && (last + 1) % OWN_TAGS) return last + 1;         /* each cache takes many at once, so threads do not wait for each other */
    return __atomic_add_fetch(&taken, 1, __ATOMIC_RELAXED) * OWN_TAGS;
}
static inline __attribute__((always_inline)) bool is_next(const rx_ahead *a, const rx_iter *it)
{
    const rx_input *const in = &it->in;
    return ((a->tag ^ it->ahead) | (a->at ^ in->start) | (a->end ^ in->end) | (a->len ^ in->len) | (uintptr_t)(in->hay != a->hay) | in->anchored | in->earliest) == 0;
}
static inline __attribute__((always_inline)) void hand_out(rx_ahead *a, rx_iter *it, rx_match *m, rx_span *groups, size_t n)
{
    const size_t i = a->i++;
    *m = a->m[i];
    if (groups) for (size_t g = 0; g < n; g++) groups[g] = a->g[i * a->spans + g];
    it->in.start = it->last_end = a->at = m->end;
}
/* One match. BATCH_PARTS and BATCH_LINES have next to nothing to prepare, so even for one it is faster than the engines. */
static bool only_next(const rx_regex *re, rx_cache *c, rx_iter *it, rx_match *m, rx_span *groups, size_t n)
{
    return re->batch.kind >= BATCH_PARTS ? rx_next_batch(re, c, it, m, 1, groups, n) != 0 : advance(re, c, it, m, groups, n);
}
static __attribute__((noinline)) bool look_ahead(const rx_regex *re, rx_cache *c, rx_iter *it, rx_match *m, rx_span *groups, size_t n)
{
    rx_ahead *const a = &c->ahead;
    const rx_input *const in = &it->in;
    const size_t from = in->start;
    if (in->anchored || in->earliest || from > in->end || in->end > in->len || (groups && n > AHEAD_SPANS)) return advance(re, c, it, m, groups, n);
    size_t cap = a->cap;
    if (it->ahead < OWN_TAGS || a->i < a->n || !is_next(a, it)) {
        if (it->ahead >= OWN_TAGS) it->ahead = 0;               /* another iterator has been here, or something else was done with this one */
        if (!a->wait) a->wait = rx_ahead_after;
        if (++it->ahead < a->wait) return only_next(re, c, it, m, groups, n);
        if (it->ahead == a->wait) {                             /* this shows how far apart they are */
            if (!only_next(re, c, it, m, groups, n)) return false;
            a->cap = AHEAD_TEXT / (m->end - from);
            return true;
        }
        if (a->n) { a->used += a->i; a->wasted += a->to - a->at; }
        if (a->wasted > a->used * WORTH) { if (a->wait < WAIT_MOST) a->wait *= 2; a->used = a->wasted = 0; }
        else if (a->used > 4 * AHEAD_MOST) { if (a->wasted < a->used * WORTH / 8 && a->wait > rx_ahead_after) a->wait /= 2; a->used = a->wasted = 0; }
        cap = a->cap < 1 ? 1 : a->cap < AHEAD_FIRST ? a->cap : AHEAD_FIRST;
        a->tag = it->ahead = new_tag(a->tag);
    } else a->used += a->n;
    a->i = a->n = 0;
    const size_t spans = groups ? n : 0, each = sizeof *a->m + spans * sizeof *a->g;
    if (cap > AHEAD_BYTES / each) cap = AHEAD_BYTES / each;
    a->m = rx_fit(a->m, &a->room, cap * each);
    if (!a->m) { it->ahead = 0; return advance(re, c, it, m, groups, n); }
    a->g = (rx_span *)(void *)(a->m + cap);
    a->spans = spans;
    rx_iter far = *it;
    a->n = rx_next_batch(re, c, &far, a->m, cap, groups ? a->g : NULL, n);
    a->hay = in->hay;
    a->len = in->len;
    a->end = in->end;
    a->at = from;
    a->to = far.in.start;
    if (!a->n) return false;
    const size_t fit = AHEAD_TEXT / ((far.in.start - from) / a->n + 1), more = 4 * cap < AHEAD_MOST ? 4 * cap : AHEAD_MOST;
    a->cap = fit < 1 ? 1 : fit < more ? fit : more;
    hand_out(a, it, m, groups, n);
    return true;
}
#endif
#if RX_BATCH
/* Of their own, so that patterns without a shape do not pay for the registers these need. */
static __attribute__((noinline)) bool next_ahead(const rx_regex *re, rx_cache *c, rx_iter *it, rx_match *m)
{
    rx_ahead *const a = &c->ahead;
    if (RX_LIKELY(a->i < a->n && is_next(a, it))) { hand_out(a, it, m, NULL, 0); return true; }
    return look_ahead(re, c, it, m, NULL, 0);
}
static __attribute__((noinline)) bool next_groups_ahead(const rx_regex *re, rx_cache *c, rx_iter *it, rx_match *m, rx_span *groups, size_t n)
{
    rx_ahead *const a = &c->ahead;
    if (RX_LIKELY(a->i < a->n && is_next(a, it) && n <= a->spans)) { hand_out(a, it, m, groups, n); return true; }
    return look_ahead(re, c, it, m, groups, n);
}
#endif
static inline __attribute__((always_inline)) bool step(const rx_regex *re, rx_cache *c, rx_iter *it, rx_match *m, rx_span *groups, size_t n)
{
#if RX_BATCH
    if (re->ahead) return groups ? next_groups_ahead(re, c, it, m, groups, n) : next_ahead(re, c, it, m);
#endif
    return advance(re, c, it, m, groups, n);
}
bool rx_next(const rx_regex *re, rx_cache *c, rx_iter *it, rx_match *m) { return step(re, c, it, m, NULL, 0); }
bool rx_next_half(const rx_regex *re, rx_cache *c, rx_iter *it, rx_half *h)
{
    if (!rx_find_half(re, c, &it->in, h)) return false;
    if (h->at == it->last_end) {            /* ends where the last one did, so it is empty */
        it->in.start++;
        if (!rx_find_half(re, c, &it->in, h)) return false;
    }
    it->in.start = it->last_end = h->at;
    return true;
}
bool rx_next_captures(const rx_regex *re, rx_cache *c, rx_iter *it, rx_match *m, rx_span *groups, size_t n)
{
    rx_span none;
    return step(re, c, it, m, groups ? groups : &none, groups ? n : 0);
}

/* rx_next_batch for what cannot be done any faster. */
static __attribute__((noinline)) size_t one_by_one(const rx_regex *re, rx_cache *c, rx_iter *it, rx_match *m, size_t cap, rx_span *groups, size_t n)
{
    size_t k = 0;
    if (groups) while (k < cap && rx_next_captures(re, c, it, &m[k], groups + k * n, n)) k++;
    else while (k < cap && rx_next(re, c, it, &m[k])) k++;
    return k;
}
size_t rx_next_batch(const rx_regex *re, rx_cache *c, rx_iter *it, rx_match *m, size_t cap, rx_span *groups, size_t n)
{
#if RX_BATCH
    const rx_input *const in = &it->in;
    if (re->batch.kind && !in->anchored && !in->earliest && in->start <= in->end && in->end <= in->len && cap) {
        enum { NEAR = 256, FAR = 1 << 14 };     /* where masks cannot tell, the engines do so much; more and more if it goes on like that */
        for (rx_input part = *in;;) {
            size_t unsure;
            size_t k = rx_batch_search(&re->batch, &part, m, cap, groups, n, &unsure, &c->masks);
            const bool chain = re->batch.kind == BATCH_CHAIN || re->batch.kind == BATCH_LINES;
            if ((!k || chain) && unsure != RX_NONE) {
                const size_t most = chain ? (size_t)FAR << 4 : FAR;
                c->near = unsure - part.start >= (chain ? FAR : 64) || !c->near ? NEAR : c->near < most ? 2 * c->near : most;
                if (chain) part.start = unsure;
                const size_t to = in->end - unsure > c->near ? unsure + c->near : in->end;
                const bool endless = re->batch.kind >= BATCH_PHRASE;            /* then what is found is right, wherever it is */
                part.end = !endless && in->end - to > BATCH_REACH ? to + BATCH_REACH : in->end;
                RX_TRACE("cannot tell by looking at many bytes at once: another way for %zu..%zu", part.start, part.end);
                while (k < cap && (groups ? rx_captures(re, c, &part, &m[k], groups + k * n, n) : rx_find(re, c, &part, &m[k]))) {
                    if (m[k].start >= to && part.end < in->end) break;          /* what is past part.end could make it another one */
                    part.start = m[k++].end;
                    if (m[k - 1].start >= to) break;
                }
                if (!k && !endless && to < in->end) { part.start = to; part.end = in->end; continue; }
            }
            if (k) it->in.start = it->last_end = m[k - 1].end;
            return k;
        }
    }
#endif
    return one_by_one(re, c, it, m, cap, groups, n);
}

rx_split rx_splitn_of(const void *hay, size_t len, size_t n) { return (rx_split){rx_iter_of(hay, len), 0, n}; }
rx_split rx_split_of(const void *hay, size_t len) { return rx_splitn_of(hay, len, SIZE_MAX); }

bool rx_next_piece(const rx_regex *re, rx_cache *c, rx_split *s, rx_span *piece)
{
    rx_match m;
    if (!s->limit) return false;
    if (s->limit != SIZE_MAX) s->limit--;       /* SIZE_MAX: no limit */
    if (s->limit && rx_next(re, c, &s->it, &m)) {
        *piece = (rx_span){s->last, m.start};
        s->last = m.end;
        return true;
    }
    *piece = (rx_span){s->last, s->it.in.len};  /* what is left, possibly nothing, is a piece too */
    s->limit = 0;
    return true;
}

/* ---- introspection -------------------------------------------------------------------------- */

rx_options rx_get_options(const rx_regex *re) { return re->opt; }

const rx_batch *rx_batch_of(const rx_regex *re) { return &re->batch; }
size_t rx_reach(const rx_regex *re)
{
    /* what a look-around looks at comes on top. For a run: the shortest there can be, and it is only a match if it is as long */
    if ((re->batch.after || re->batch.tail) && re->batch.kind != BATCH_FIXED && (re->batch.kind != BATCH_CHAIN || re->batch.chain->open)) return 0;     /* where a run is cut off there is no match at all */
    if (re->batch.whole || re->batch.kind >= BATCH_PARTS) return re->reach ? re->reach + 16 : 0;
    if (re->batch.kind == BATCH_RUN || re->batch.kind == BATCH_WORD) return 4 * (size_t)re->batch.min + 16;
    /* the search takes a run that ends where it may not look for one without its end, and could then find another word in the one before it */
    if (re->batch.kind == BATCH_PHRASE && re->batch.close != 0xFF && re->batch.words->nested) return 0;
    /* one without a limit has to end with the line at the latest: see spans() in team.c */
    if (re->batch.kind == BATCH_CHAIN && re->batch.chain->open && !re->batch.chain->lines) return 0;
    if (re->batch.kind == BATCH_CHAIN && !re->batch.chain->open) return re->reach ? re->reach + 16 : 0;
    return re->batch.kind ? BATCH_ITEMS * 4 + 16 : re->reach ? re->reach + 16 : 0;
}

rx_info rx_describe(const rx_regex *re)
{
    const rx_prefilter *pf = re->strategy >= RX_S_REVERSE_SUFFIX ? &re->aux : &re->pf;
    return (rx_info){strategies[re->strategy], rx_prefilter_describe(pf).name, pf->fast || re->strategy == RX_S_REVERSE_ANCHORED,
                     rx_blocks_size(re->ctx.blocks) + (re->tf ? rx_table_describe(re->tf).memory + rx_table_describe(re->tr).memory : 0), re->tf != NULL, batches[re->batch.kind], rx_reach(re) != 0};
}

size_t rx_pattern_count(const rx_regex *re) { return re->npat; }
rx_str rx_pattern(const rx_regex *re, size_t p) { return p < re->npat ? (rx_str){re->pat[p].text, re->pat[p].len} : (rx_str){NULL, 0}; }
size_t rx_group_count(const rx_regex *re, size_t p) { return p < re->npat ? re->pat[p].ngroups : 0; }

size_t rx_static_group_count(const rx_regex *re) { return re->static_groups; }

rx_str rx_info_name(const rx_pattern_info *p, size_t g)
{
    for (size_t i = 0; g < p->ngroups && i < p->nnames; i++)
        if (p->names[i].group == g) return (rx_str){p->name_text + p->names[i].off, p->names[i].len};
    return (rx_str){NULL, 0};
}
size_t rx_info_index(const rx_pattern_info *p, const char *name, size_t len)
{
    for (size_t i = 0; i < p->nnames; i++) {
        const rx_name *nm = &p->names[i];
        if (nm->len == len && nm->group < p->ngroups && !memcmp(p->name_text + nm->off, name, len)) return nm->group;
    }
    return RX_NONE;
}
rx_str rx_group_name(const rx_regex *re, size_t p, size_t g) { return p < re->npat ? rx_info_name(&re->pat[p], g) : (rx_str){NULL, 0}; }
size_t rx_group_index(const rx_regex *re, size_t p, const char *name, size_t len) { return p < re->npat ? rx_info_index(&re->pat[p], name, len) : RX_NONE; }

const char *rx_strerror(rx_status code)
{
    static const char *const msg[RX_E_COUNT] = {
        [RX_OK] = "no error",
        [RX_E_NOMEM] = "out of memory",
        [RX_E_TOO_BIG] = "compiled regex exceeds the size limit",
        [RX_E_PATTERN_UTF8] = "pattern is not valid UTF-8",
        [RX_E_CLASS_ESCAPE_INVALID] = "invalid escape sequence found in character class",
        [RX_E_CLASS_RANGE_INVALID] = "invalid character class range, the start must be <= the end",
        [RX_E_CLASS_RANGE_LITERAL] = "invalid range boundary, must be a literal",
        [RX_E_CLASS_UNCLOSED] = "unclosed character class",
        [RX_E_DECIMAL_INVALID] = "decimal literal invalid",
        [RX_E_ESCAPE_HEX_EMPTY] = "hexadecimal literal empty",
        [RX_E_ESCAPE_HEX_INVALID] = "hexadecimal literal is not a Unicode scalar value",
        [RX_E_ESCAPE_HEX_DIGIT] = "invalid hexadecimal digit",
        [RX_E_ESCAPE_EOF] = "incomplete escape sequence, reached end of pattern prematurely",
        [RX_E_ESCAPE_UNRECOGNIZED] = "unrecognized escape sequence",
        [RX_E_FLAG_DANGLING_NEGATION] = "dangling flag negation operator",
        [RX_E_FLAG_DUPLICATE] = "duplicate flag",
        [RX_E_FLAG_REPEATED_NEGATION] = "flag negation operator repeated",
        [RX_E_FLAG_EOF] = "expected flag but got end of regex",
        [RX_E_FLAG_UNRECOGNIZED] = "unrecognized flag",
        [RX_E_GROUP_NAME_DUPLICATE] = "duplicate capture group name",
        [RX_E_GROUP_NAME_EMPTY] = "empty capture group name",
        [RX_E_GROUP_NAME_INVALID] = "invalid capture group character",
        [RX_E_GROUP_NAME_EOF] = "unclosed capture group name",
        [RX_E_GROUP_UNCLOSED] = "unclosed group",
        [RX_E_GROUP_UNOPENED] = "unopened group",
        [RX_E_NEST_LIMIT] = "exceeded the maximum number of nested parentheses/brackets",
        [RX_E_REP_COUNT_INVALID] = "invalid repetition count range, the start must be <= the end",
        [RX_E_REP_COUNT_EMPTY] = "repetition quantifier expects a valid decimal",
        [RX_E_REP_COUNT_UNCLOSED] = "unclosed counted repetition",
        [RX_E_REP_MISSING] = "repetition operator missing expression",
        [RX_E_WORD_UNCLOSED] = "special word boundary assertion is either unclosed or contains an invalid character",
        [RX_E_WORD_UNRECOGNIZED] = "unrecognized special word boundary assertion, valid choices are: start, end, start-half or end-half",
        [RX_E_WORD_EOF] = "found either the beginning of a special word boundary or a bounded repetition on a \\b with an opening brace, but no closing brace",
        [RX_E_UNICODE_CLASS_INVALID] = "invalid Unicode character class",
        [RX_E_BACKREFERENCE] = "backreferences are not supported",
        [RX_E_LOOKAROUND] = "look-around, including look-ahead and look-behind, is not supported",
        [RX_E_UNICODE_NOT_ALLOWED] = "Unicode not allowed here",
        [RX_E_INVALID_UTF8] = "pattern can match invalid UTF-8",
        [RX_E_LINE_TERMINATOR] = "invalid line terminator, must be ASCII",
        [RX_E_PROPERTY_NOT_FOUND] = "Unicode property not found",
        [RX_E_PROPERTY_VALUE_NOT_FOUND] = "Unicode property value not found",
        [RX_E_DFA_WORD] = "a DFA cannot handle Unicode word boundaries, except by giving up on non-ASCII text",
        [RX_E_NOT_ONEPASS] = "pattern is not one-pass",
        [RX_E_BAD_TABLE] = "not a valid compiled table",
        [RX_E_BAD_NFA] = "malformed NFA",
        [RX_E_PERL_UNAVAILABLE] = "Unicode-aware Perl class not found (this build is without RX_WITH_UNICODE_PERL)",
        [RX_E_CASE_UNAVAILABLE] = "Unicode-aware case insensitivity matching is not available (this build is without RX_WITH_UNICODE_CASE)",
        [RX_E_WORD_UNAVAILABLE] = "Unicode word boundaries are not available (this build is without RX_WITH_UNICODE_WORD_BOUNDARY)",
        [RX_E_NOT_BUILT] = "that engine is not part of this build",
    };
    return (unsigned)code < RX_E_COUNT && msg[code] ? msg[code] : "unknown error";
}

/* ---- replacement ---------------------------------------------------------------------------- */

bool rx_buf_put(rx_buf *b, const void *s, size_t n)
{
    if (b->cap - b->len < n) {
        if (n > SIZE_MAX / 2 - b->len) return false;
        size_t cap = b->cap ? b->cap : 64;
        while (cap - b->len < n) cap *= 2;
        char *p = realloc(b->ptr, cap);
        if (!p) return false;
        b->ptr = p;
        b->cap = cap;
    }
    if (n) memcpy(b->ptr + b->len, s, n);
    b->len += n;
    return true;
}

bool rx_escape(const char *text, size_t len, rx_buf *out)
{
    static const char meta[] = "\\.+*?()|[]{}^$#&-~";
    for (size_t i = 0; i < len; i++) {
        if (text[i] && strchr(meta, text[i]) && !rx_buf_put(out, "\\", 1)) return false;
        if (!rx_buf_put(out, text + i, 1)) return false;
    }
    return true;
}

static bool is_ref_char(char ch) { return ch == '_' || (ch >= '0' && ch <= '9') || ((ch | 32) >= 'a' && (ch | 32) <= 'z'); }

/* Inlined into both of its callers, so that replacing does not go through pointers.
 * A reference made of digits is an index, anything else a name; one that names no group is empty. */
static inline __attribute__((always_inline)) bool interpolate(const char *with, size_t n, size_t (*index)(void *, const char *, size_t),
                                                              bool (*put)(void *, size_t, rx_buf *), void *user, rx_buf *out)
{
    for (size_t i = 0; i < n;) {
        const char *d = memchr(with + i, '$', n - i);
        size_t lit = d ? (size_t)(d - with) : n;
        if (!rx_buf_put(out, with + i, lit - i)) return false;
        if (lit == n) break;
        i = lit + 1;
        size_t s = i, e = i, next = i;
        if (i < n && with[i] == '$') { if (!rx_buf_put(out, "$", 1)) return false; i++; continue; }
        if (i < n && with[i] == '{') {
            const char *z = memchr(with + i, '}', n - i);
            if (z) { s = i + 1; e = (size_t)(z - with); next = e + 1; }
        } else {
            while (e < n && is_ref_char(with[e])) e++;
            next = e;
        }
        if (next == i) { if (!rx_buf_put(out, "$", 1)) return false; continue; }     /* just a dollar */
        size_t v = 0, k = s;
        for (; k < e && with[k] >= '0' && with[k] <= '9'; k++) if (v < SIZE_MAX / 16) v = v * 10 + (size_t)(with[k] - '0');
        if (k < e || s == e) v = index(user, with + s, e - s);
        if (v != RX_NONE && !put(user, v, out)) return false;
        i = next;
    }
    return true;
}
bool rx_interpolate(const char *with, size_t n, size_t (*index)(void *user, const char *name, size_t len),
                    bool (*put)(void *user, size_t group, rx_buf *out), void *user, rx_buf *out) { return interpolate(with, n, index, put, user, out); }

typedef struct { const rx_regex *re; const uint8_t *hay; const rx_match *m; const rx_span *groups; } expansion;
static size_t expand_index(void *user, const char *name, size_t len) { const expansion *x = user; return rx_group_index(x->re, x->m->pattern, name, len); }
static bool expand_put(void *user, size_t g, rx_buf *out)
{
    const expansion *x = user;
    if (g >= x->re->pat[x->m->pattern].ngroups || x->groups[g].start == RX_NONE) return true;
    return rx_buf_put(out, x->hay + x->groups[g].start, x->groups[g].end - x->groups[g].start);
}
static bool expand_into(const rx_regex *re, const char *with, size_t n, const uint8_t *hay, const rx_match *m,
                        const rx_span *groups, rx_buf *out)
{
    expansion x = {re, hay, m, groups};
    return interpolate(with, n, expand_index, expand_put, &x, out);
}

bool rx_expand(const rx_regex *re, const void *hay, const rx_match *m, const rx_span *groups,
               const char *with, size_t with_len, rx_buf *out)
{
    return m->pattern < re->npat && expand_into(re, with, with_len, hay, m, groups, out);
}

/* The one replacement loop. fn is called through a pointer, but once per match, next to a search. */
static bool replace_loop(const rx_regex *re, rx_cache *c, const void *hay, size_t len, size_t limit,
                         rx_replacer fn, void *user, const char *with, size_t with_len, rx_buf *out)
{
    const uint8_t *h = hay;
    rx_iter it = rx_iter_of(hay, len);
    rx_match m;
    size_t last = 0;
    rx_span *groups = fn ? malloc((re->max_groups + (size_t)1) * sizeof *groups) : NULL;
    bool ok = !fn || groups;
    for (size_t n = 0; ok && (!limit || n < limit) && step(re, c, &it, &m, groups, re->max_groups); n++) {
        ok = rx_buf_put(out, h + last, m.start - last)
          && (fn ? fn(user, h, &m, groups, re->pat[m.pattern].ngroups, out) : rx_buf_put(out, with, with_len));
        last = m.end;
    }
    free(groups);
    return ok && rx_buf_put(out, h + last, len - last);
}

typedef struct { const rx_regex *re; const char *with; size_t len; } template;
static bool expand_template(void *user, const uint8_t *hay, const rx_match *m, const rx_span *groups, size_t n, rx_buf *out)
{
    const template *t = user;
    (void)n;
    return expand_into(t->re, t->with, t->len, hay, m, groups, out);
}

bool rx_replace(const rx_regex *re, rx_cache *c, const void *hay, size_t len, size_t limit,
                const char *with, size_t with_len, bool expand, rx_buf *out)
{
    template t = {re, with, with_len};
    if (expand && with_len && memchr(with, '$', with_len)) return replace_loop(re, c, hay, len, limit, expand_template, &t, NULL, 0, out);
    return replace_loop(re, c, hay, len, limit, NULL, NULL, with, with_len, out);
}

bool rx_replace_with(const rx_regex *re, rx_cache *c, const void *hay, size_t len, size_t limit,
                     rx_replacer fn, void *user, rx_buf *out)
{
    return replace_loop(re, c, hay, len, limit, fn, user, NULL, 0, out);
}
