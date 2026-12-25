/* The public face of the NFA, the lazy DFA and the capture engines (rx_automata.h). */
#include "rx_int.h"

/* ---- NFA ------------------------------------------------------------------------------------ */

static rx_status make_nfa(const rx_str *pats, const rx_hir *const *hirs, size_t n, const rx_options *given, bool reverse,
                          rx_nfa **out, rx_error *err)
{
    static const rx_options defaults = {0};
    const rx_options *const opt = given ? given : &defaults;
    rx_ctx x;
    memset(&x, 0, sizeof x);
    *out = NULL;
    if (rx_setjmp(x.fail)) {
        rx_ctx_free(&x);
        if (err) *err = x.err;
        return x.err.code;
    }
    if (n >= UINT32_MAX / 4) rx_fail(&x, RX_E_TOO_BIG, 0, 0);
    rx_nfa *nfa = rx_alloc(&x, sizeof *nfa);
    rx_front f;
    rx_frontend(&x, pats, hirs, n, opt, &f);
    rx_nfa_opts o = rx_nfa_options(opt, &f, reverse);
    rx_nfa_compile(&x, f.hirs, n, &o, nfa);
    nfa->pat = f.pat;
    nfa->owner = x.blocks;
    *out = nfa;
    if (err) *err = (rx_error){0};
    return RX_OK;
}

rx_status rx_nfa_new(const rx_str *pats, size_t n, const rx_options *opt, bool reverse, rx_nfa **out, rx_error *err) { return make_nfa(pats, NULL, n, opt, reverse, out, err); }
rx_status rx_nfa_from_hir(const rx_hir *const *hirs, size_t n, const rx_options *opt, bool reverse, rx_nfa **out, rx_error *err) { return make_nfa(NULL, hirs, n, opt, reverse, out, err); }

void rx_nfa_free(rx_nfa *nfa)
{
    if (!nfa) return;
    rx_ctx x;
    x.blocks = nfa->owner;
    rx_ctx_free(&x);
}

size_t rx_nfa_state_count(const rx_nfa *nfa) { return nfa->n; }
uint32_t rx_nfa_start(const rx_nfa *nfa, bool anchored) { return anchored ? nfa->start : nfa->start_unanchored; }
uint32_t rx_nfa_pattern_start(const rx_nfa *nfa, uint32_t p) { return p < nfa->npat ? nfa->pat_start[p] : RX_INF; }
size_t rx_nfa_pattern_count(const rx_nfa *nfa) { return nfa->npat; }
size_t rx_nfa_group_count(const rx_nfa *nfa, uint32_t p) { return p < nfa->npat ? nfa->ngroups[p] : 0; }
uint32_t rx_nfa_looks(const rx_nfa *nfa) { return nfa->looks; }
const uint8_t *rx_nfa_classes(const rx_nfa *nfa, size_t *n) { *n = nfa->nclasses; return nfa->cls; }
rx_str rx_nfa_group_name(const rx_nfa *nfa, uint32_t p, size_t g) { return p < nfa->npat ? rx_info_name(&nfa->pat[p], g) : (rx_str){NULL, 0}; }
size_t rx_nfa_group_index(const rx_nfa *nfa, uint32_t p, const char *name, size_t len) { return p < nfa->npat ? rx_info_index(&nfa->pat[p], name, len) : RX_NONE; }
size_t rx_nfa_slot(const rx_nfa *nfa, uint32_t p, size_t g)
{
    if (p >= nfa->npat || g >= nfa->ngroups[p]) return RX_NONE;
    return g ? nfa->slot_base[p] + 2 * (g - 1) : 2 * (size_t)p;
}
size_t rx_class_members(const uint8_t classes[256], size_t cls, uint8_t members[256])
{
    size_t n = 0;
    for (size_t b = 0; b < 256; b++) if (classes[b] == cls) members[n++] = (uint8_t)b;
    return n;
}
uint32_t rx_nfa_next(const rx_nfa *nfa, uint32_t id, uint8_t b)
{
    const rx_nstate *s = &nfa->st[id];
    if (s->kind == RX_N_RANGE) return b >= s->lo && b <= s->hi ? s->next : RX_INF;
    if (s->kind == RX_N_SPARSE)
        for (uint32_t k = 0; k < s->arg; k++) {
            const rx_trans *t = &nfa->trans[s->next + k];
            if (b >= t->lo && b <= t->hi) return t->next;
        }
    return RX_INF;
}
rx_nfa_info rx_nfa_describe(const rx_nfa *nfa)
{
    rx_nfa_info r = {.states = nfa->n, .patterns = nfa->npat, .classes = nfa->nclasses, .slots = nfa->nslots, .looks = nfa->looks,
                     .looks_prefix_any = nfa->looks_prefix, .has_captures = nfa->ncaps > 0, .has_empty = nfa->has_empty, .utf8 = nfa->utf8,
                     .reverse = nfa->reverse, .always_anchored = nfa->start == nfa->start_unanchored, .memory = rx_blocks_size(nfa->owner)};
    while (!(nfa->ctx[r.line_terminator] & CTX_TERM)) r.line_terminator++;
    return r;
}

rx_nfa_state rx_nfa_state_at(const rx_nfa *nfa, uint32_t id)
{
    const rx_nstate *s = &nfa->st[id];
    rx_nfa_state r = {.kind = (rx_nkind)s->kind, .lo = s->lo, .hi = s->hi, .look = (rx_look)s->look, .next = s->next, .arg = s->arg};
    if (s->kind == RX_N_SPARSE) { r.trans = nfa->trans + s->next; r.n = s->arg; r.next = r.arg = 0; }
    if (s->kind == RX_N_UNION) { r.alts = nfa->alts + s->next; r.n = s->arg; r.next = r.arg = 0; }
    return r;
}

static bool splits(const rx_input *in, size_t at) { return at > 0 && at < in->len && (in->hay[at] & 0xC0) == 0x80; }

/* ---- lazy DFA ------------------------------------------------------------------------------- */
#if RX_WITH_LAZY_DFA

struct rx_hybrid { const rx_nfa *nfa; rx_dfa *d; rx_prefilter pf; size_t at; rx_hybrid_options o; bool quit[256]; };

bool rx_hybrid_reuse(rx_hybrid *h, const rx_nfa *nfa, const rx_hybrid_options *opt)
{
    rx_hybrid_options o = opt ? *opt : (rx_hybrid_options){0};          /* a copy: opt may be from h itself */
    if (!o.cache) o.cache = (size_t)2 << 20;
    if (!o.min_clears) o.min_clears = RX_MIN_CLEARS;
    if (!o.min_bytes_per_state) o.min_bytes_per_state = RX_MIN_BYTES_PER_STATE;
    o.start_states = o.start_states || o.prefilter;
    if (o.quit) { memmove(h->quit, o.quit, sizeof h->quit); o.quit = h->quit; }
    if (o.prefilter) { h->pf = *o.prefilter; o.prefilter = &h->pf; } else h->pf = (rx_prefilter){0};
    h->nfa = nfa;
    h->at = 0;
    h->o = o;
    if (o.strict && o.cache < rx_dfa_min_budget(nfa)) return false;
    if (!(h->d = rx_dfa_new(h->d, nfa, o.cache, o.all, o.start_states, o.quit, false))) return false;
    rx_dfa_patience(h->d, o.min_clears, o.min_bytes_per_state);
    return true;
}
rx_hybrid *rx_hybrid_new(const rx_nfa *nfa, const rx_hybrid_options *opt)
{
    rx_hybrid *h = calloc(1, sizeof *h);
    if (h && !rx_hybrid_reuse(h, nfa, opt)) { rx_hybrid_free(h); return NULL; }
    return h;
}
rx_hybrid_options rx_hybrid_get_options(const rx_hybrid *h) { return h->o; }
void rx_hybrid_free(rx_hybrid *h) { if (h) { rx_dfa_free(h->d); free(h); } }
void rx_hybrid_reset(rx_hybrid *h) { rx_dfa_reset(h->d); h->at = 0; }
size_t rx_hybrid_clear_count(const rx_hybrid *h) { return rx_dfa_clears(h->d); }
size_t rx_hybrid_min_cache(const rx_nfa *nfa) { return rx_dfa_min_budget(nfa); }
size_t rx_hybrid_memory(const rx_hybrid *h) { return sizeof *h + rx_dfa_memory(h->d); }
const rx_nfa *rx_hybrid_nfa(const rx_hybrid *h) { return h->nfa; }
bool rx_hybrid_quits(const rx_hybrid *h, uint8_t b) { return rx_dfa_quits(h->d, b); }

void rx_hybrid_search_start(rx_hybrid *h, size_t at) { rx_dfa_begin(h->d, at); h->at = at; }
void rx_hybrid_search_update(rx_hybrid *h, size_t at) { h->at = at; }
void rx_hybrid_search_finish(rx_hybrid *h, size_t at) { rx_dfa_end(h->d, at); h->at = at; }
size_t rx_hybrid_search_len(const rx_hybrid *h) { return rx_dfa_progress(h->d, h->at); }

static uint32_t hybrid_start(rx_hybrid *h, uint32_t from, int before)
{
    if (before >= 0 && rx_dfa_quits(h->d, (uint8_t)before)) return ID_GAVE_UP;
    return rx_dfa_start(h->d, from, before < 0 ? CTX_EDGE : h->nfa->ctx[before], h->at);
}
uint32_t rx_hybrid_start_input(rx_hybrid *h, const rx_input *in, int before)
{
    if (in->anchored && in->only_pattern > h->nfa->npat) return ID_DEAD;
    return hybrid_start(h, rx_nfa_start_for(h->nfa, in), before);
}
uint32_t rx_hybrid_start(rx_hybrid *h, bool anchored, int before) { return hybrid_start(h, rx_nfa_start(h->nfa, anchored), before); }
uint32_t rx_hybrid_step(rx_hybrid *h, uint32_t id, uint8_t b)
{
    uint32_t n;
    return id >= ID_DEAD ? id : rx_dfa_step(h->d, id, rx_dfa_classes(h->d, &n)[b], h->at);
}
uint32_t rx_hybrid_eoi(rx_hybrid *h, uint32_t id)
{
    uint32_t eoi;
    rx_dfa_classes(h->d, &eoi);
    return id >= ID_DEAD ? id : rx_dfa_step(h->d, id, eoi, h->at);
}
bool rx_hybrid_is_match(uint32_t id) { return id < ID_DEAD && (id & TAG_MATCH); }
bool rx_hybrid_is_start(uint32_t id) { return id < ID_DEAD && (id & TAG_START); }
bool rx_hybrid_is_dead(uint32_t id) { return id == ID_DEAD; }
bool rx_hybrid_is_quit(uint32_t id) { return id == ID_GAVE_UP; }
size_t rx_hybrid_matches(const rx_hybrid *h, uint32_t id, const uint32_t **patterns)
{
    const uint32_t *p = NULL;
    size_t n = id >= ID_DEAD ? 0 : rx_dfa_matches(h->d, id, &p);
    if (patterns) *patterns = p;
    return n;
}

int rx_hybrid_find_end(rx_hybrid *h, const rx_input *in, rx_half *out)
{
    if (in->end > in->len) return RX_NOMATCH;
    if (h->nfa->reverse) return RX_UNSUPPORTED;
    if (in->anchored && in->only_pattern > h->nfa->npat) return RX_NOMATCH;
    for (rx_input next = *in; next.start <= next.end; next.start++) {
        int r = rx_dfa_fwd(h->d, &next, &h->pf, &out->at, &out->pattern);
        if (r == DFA_GAVE_UP) out->pattern = rx_dfa_why(h->d, &out->at);
        if (r != DFA_MATCH || !h->nfa->utf8_empty || !splits(in, out->at)) return r;
        if (in->anchored) return RX_NOMATCH;
    }
    return RX_NOMATCH;
}

int rx_hybrid_find_start(rx_hybrid *h, const rx_input *in, rx_half *out)
{
    if (in->start > in->end || in->end > in->len) return RX_NOMATCH;
    if (!h->nfa->reverse) return RX_UNSUPPORTED;
    if (in->only_pattern > h->nfa->npat) return RX_NOMATCH;
    int r = rx_dfa_rev(h->d, in, in->end, in->only_pattern ? in->only_pattern - 1 : RX_INF, RX_NONE, &out->at, &out->pattern);
    if (r == DFA_GAVE_UP) out->pattern = rx_dfa_why(h->d, &out->at);
    return r == DFA_MATCH && h->nfa->utf8_empty && splits(in, out->at) ? RX_NOMATCH : r;
}

int rx_hybrid_find(rx_hybrid *fwd, rx_hybrid *rev, const rx_input *in, rx_match *m)
{
    rx_half e, s;
    int r = rx_hybrid_find_end(fwd, in, &e);
    if (r == RX_NOMATCH || r == RX_UNSUPPORTED) return r;
    *m = (rx_match){r == RX_MATCH ? in->start : e.at, e.at, e.pattern};
    if (r == RX_GAVE_UP || in->anchored) return r;
    rx_input back = *in;
    back.end = e.at;
    back.anchored = true;
    back.only_pattern = e.pattern + 1;
    r = rx_hybrid_find_start(rev, &back, &s);
    if (r == RX_GAVE_UP) *m = (rx_match){s.at, s.at, s.pattern};
    else if (r == RX_MATCH) m->start = s.at;
    return r == RX_NOMATCH ? RX_UNSUPPORTED : r;        /* then rev is not the reverse of fwd */
}

int rx_hybrid_next(rx_hybrid *fwd, rx_hybrid *rev, rx_iter *it, rx_match *m)
{
    int r = rx_hybrid_find(fwd, rev, &it->in, m);
    if (r == RX_MATCH && m->start == m->end && m->end == it->last_end) {
        it->in.start++;
        r = rx_hybrid_find(fwd, rev, &it->in, m);
    }
    if (r == RX_MATCH) it->in.start = it->last_end = m->end;
    return r;
}

#endif
/* ---- capture engines ------------------------------------------------------------------------ */

struct rx_vm { const rx_nfa *nfa; rx_vm_kind kind; rx_pike *pike; rx_back *back; rx_onepass one; rx_ctx ctx; size_t *slots, slots_room; bool all; rx_prefilter pf; rx_vm_options o; };

rx_status rx_vm_reuse(rx_vm *vm, const rx_nfa *nfa, rx_vm_kind kind, const rx_vm_options *opt)
{
    rx_vm_options o = opt ? *opt : (rx_vm_options){0};          /* a copy: opt may be from vm itself */
    if (!o.limit) o.limit = kind == RX_VM_ONEPASS ? (size_t)10 << 20 : kind == RX_VM_BACKTRACK ? RX_BACK_LIMIT : 0;
    if (o.prefilter) { vm->pf = *o.prefilter; o.prefilter = &vm->pf; } else vm->pf = (rx_prefilter){0};
    vm->nfa = nfa;
    vm->kind = kind;
    vm->all = o.all;
    vm->o = o;
    rx_ctx_free(&vm->ctx);
    vm->one = (rx_onepass){0};
    if (kind != RX_VM_PIKE) { rx_pike_free(vm->pike); vm->pike = NULL; }
    if (kind != RX_VM_BACKTRACK) { rx_back_free(vm->back); vm->back = NULL; }
    if ((kind == RX_VM_BACKTRACK && !RX_WITH_BACKTRACK) || (kind == RX_VM_ONEPASS && !RX_WITH_ONEPASS)) return RX_E_NOT_BUILT;
    if (!(vm->slots = rx_fit(vm->slots, &vm->slots_room, (nfa->nslots + 1) * sizeof *vm->slots))) return RX_E_NOMEM;
    if (kind == RX_VM_PIKE) return (vm->pike = rx_pike_new(vm->pike, nfa, nfa->nslots)) ? RX_OK : RX_E_NOMEM;
    if (kind == RX_VM_BACKTRACK) return (vm->back = rx_back_new(vm->back, o.limit)) ? RX_OK : RX_E_NOMEM;
    if (rx_setjmp(vm->ctx.fail)) return RX_E_NOMEM;
    return !nfa->reverse && rx_onepass_build(&vm->ctx, nfa, false, vm->all, vm->o.limit, &vm->one) ? RX_OK : RX_E_NOT_ONEPASS;
}
rx_status rx_vm_new(const rx_nfa *nfa, rx_vm_kind kind, const rx_vm_options *opt, rx_vm **out)
{
    rx_vm *vm = calloc(1, sizeof *vm);
    const rx_status e = vm ? rx_vm_reuse(vm, nfa, kind, opt) : RX_E_NOMEM;
    if (e) { rx_vm_free(vm); vm = NULL; }
    *out = vm;
    return e;
}
rx_vm_kind rx_vm_get_kind(const rx_vm *vm) { return vm->kind; }
rx_vm_options rx_vm_get_options(const rx_vm *vm) { return vm->o; }

void rx_vm_free(rx_vm *vm)
{
    if (!vm) return;
    rx_pike_free(vm->pike);
    rx_back_free(vm->back);
    rx_ctx_free(&vm->ctx);
    free(vm->slots);
    free(vm);
}

size_t rx_vm_max_len(const rx_vm *vm) { return vm->kind == RX_VM_BACKTRACK ? rx_back_max_len(vm->back, vm->nfa) : SIZE_MAX; }
size_t rx_vm_memory(const rx_vm *vm)
{
    return sizeof *vm + rx_blocks_size(vm->ctx.blocks) + vm->slots_room
         + (vm->pike ? rx_pike_memory(vm->pike) : 0) + (vm->back ? rx_back_memory(vm->back) : 0);
}
int rx_vm_which(rx_vm *vm, const rx_input *in, uint8_t *matched, size_t *count)
{
    *count = 0;
    if (vm->kind != RX_VM_PIKE || vm->nfa->reverse) return RX_UNSUPPORTED;
    if (vm->nfa->npat) memset(matched, 0, vm->nfa->npat);
    if (in->start > in->end || in->end > in->len || (in->anchored && in->only_pattern > vm->nfa->npat)) return RX_NOMATCH;
    *count = rx_pike_which(vm->pike, vm->nfa, in, vm->all, vm->nfa->utf8_empty, matched, vm->nfa->npat);
    return *count > 0;
}

int rx_vm_search(rx_vm *vm, const rx_input *in, rx_match *m, rx_span *groups, size_t n)
{
    const rx_nfa *nfa = vm->nfa;
    if (in->end > in->len) return RX_NOMATCH;
    if (nfa->reverse) return RX_UNSUPPORTED;
    const bool anchored = in->anchored || nfa->start == nfa->start_unanchored;
    if (vm->kind == RX_VM_ONEPASS && !anchored) return RX_UNSUPPORTED;
    const bool only = in->anchored && in->only_pattern;
    if (only && in->only_pattern > nfa->npat) return RX_NOMATCH;
    const uint32_t start = only ? nfa->pat_start[in->only_pattern - 1] : nfa->start;
    for (rx_input next = *in; next.start <= next.end; next.start++) {
        int r;
        if (vm->kind == RX_VM_PIKE) r = rx_pike_search(vm->pike, nfa, &next, start, vm->all, &vm->pf, vm->slots, nfa->nslots, &m->end, &m->pattern);
        else if (vm->kind == RX_VM_BACKTRACK) r = rx_back_search(vm->back, nfa, &next, start, &vm->pf, vm->slots, nfa->nslots, &m->end, &m->pattern);
        else r = rx_onepass_search(&vm->one, nfa, &next, only ? vm->one.pat_start[in->only_pattern - 1] : vm->one.start, vm->slots, &m->end, &m->pattern);
        if (r == RX_GAVE_UP) *m = (rx_match){in->start, in->start, RX_WHY_TOO_LONG};
        if (r != RX_MATCH) return r;
        if (nfa->utf8_empty && splits(in, m->end)) { if (anchored) return RX_NOMATCH; continue; }
        m->start = vm->slots[2 * (size_t)m->pattern];
        if (groups) rx_fill_groups(nfa, m->pattern, vm->slots, groups, n);
        return RX_MATCH;
    }
    return RX_NOMATCH;
}

int rx_vm_next(rx_vm *vm, rx_iter *it, rx_match *m, rx_span *groups, size_t n)
{
    int r = rx_vm_search(vm, &it->in, m, groups, n);
    if (r == RX_MATCH && m->end == it->last_end) {          /* so it is empty; m->start need not be known */
        it->in.start++;
        r = rx_vm_search(vm, &it->in, m, groups, n);
    }
    if (r == RX_MATCH) it->in.start = it->last_end = m->end;
    return r;
}
