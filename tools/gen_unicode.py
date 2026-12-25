"""Generate src/unicode_tables.c from the tables in rust-lang/regex (regex-syntax).

    python tools/gen_unicode.py <path to regex checkout>

Upstream resolves a name in several steps (property name -> canonical name -> table, with special
cases for `cf`, `sc`, `lc`, `any`, `assigned`). All of that is decided here, so the C side is one
binary search: normalized name -> range set.

Range sets are packed: one u32 per range, (lo << 11 | length), where length = hi - lo + 1 when that
fits in 11 bits, and 0 when the next word holds hi instead.
"""
import re, sys, os

root = os.path.join(sys.argv[1], 'regex-syntax', 'src', 'unicode_tables')
out = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'src', 'unicode_tables.c')


def read(name):
    with open(os.path.join(root, name + '.rs'), encoding='utf-8') as f:
        return f.read()


CHAR = r"'(\\u\{[0-9a-fA-F]+\}|\\.|[^\\])'"
SIMPLE = {'n': 10, 'r': 13, 't': 9, '0': 0, "'": 39, '"': 34, '\\': 92}


def ch(s):
    if s.startswith('\\u{'):
        return int(s[3:-1], 16)
    if s.startswith('\\'):
        return SIMPLE[s[1]]
    assert len(s) == 1
    return ord(s)


def consts(text):
    res = {}
    for m in re.finditer(r"pub const (\w+): &'static \[\(char, char\)\] =\s*&\[(.*?)\];", text, re.S):
        res[m.group(1)] = [(ch(a), ch(b)) for a, b in
                           re.findall(r"\(\s*" + CHAR + r",\s*" + CHAR + r"\s*,?\s*\)", m.group(2), re.S)]
    return res


def by_name(text):
    m = re.search(r"pub const BY_NAME[^=]*=\s*&\[(.*?)\];", text, re.S)
    return re.findall(r'\(\s*"([^"]+)",\s*(\w+)\s*,?\s*\)', m.group(1))


# The sets come in groups, each of which can be left out of the build (src/rx_config.h). \d and \s have their own,
# as they are of use with either of two switches.
GROUPS = [('age', 'RX_WITH_UNICODE_AGE'), ('bool', 'RX_WITH_UNICODE_BOOL'), ('gencat', 'RX_WITH_UNICODE_GENCAT'),
          ('script', 'RX_WITH_UNICODE_SCRIPT'), ('segment', 'RX_WITH_UNICODE_SEGMENT'),
          ('digit', 'RX_WITH_UNICODE_PERL || RX_WITH_UNICODE_GENCAT'), ('space', 'RX_WITH_UNICODE_PERL || RX_WITH_UNICODE_BOOL')]
GROUP_OF = {'age': 0, 'property_bool': 1, 'script': 3, 'script_extension': 3,
            'grapheme_cluster_break': 4, 'sentence_break': 4, 'word_break': 4}
group_words, sets, set_ids = [[] for _ in GROUPS], [], {}


def add_set(key, ranges):
    if key in set_ids:
        return set_ids[key]
    group = GROUP_OF.get(key.split(':')[0], 2)
    group = 5 if key == gencat['Decimal_Number'][0] else 6 if key == boolp['White_Space'][0] else group
    words = group_words[group]
    off = len(words)
    for lo, hi in ranges:
        n = hi - lo + 1
        if n < 2048:
            words.append(lo << 11 | n)
        else:
            words.extend([lo << 11, hi])
    set_ids[key] = len(sets)
    assert len(words) < 1 << 28
    sets.append((group << 28 | off, len(words) - off))
    return set_ids[key]


def load(name):
    text = read(name)
    c = consts(text)
    return {canon: (name + ':' + const, c[const]) for canon, const in by_name(text)}


gencat = load('general_category')
script, scx = load('script'), load('script_extension')
gcb, sb, wb = load('grapheme_cluster_break'), load('sentence_break'), load('word_break')
boolp, age = load('property_bool'), load('age')

unassigned = gencat['Unassigned'][1]
assigned, prev = [], 0
for lo, hi in sorted(unassigned):
    if lo > prev:
        assigned.append((prev, lo - 1))
    prev = hi + 1
if prev <= 0x10FFFF:
    assigned.append((prev, 0x10FFFF))
gencat['Any'] = ('any', [(0, 0x10FFFF)])
gencat['ASCII'] = ('ascii', [(0, 0x7F)])
gencat['Assigned'] = ('assigned', assigned)

prop_names = dict(re.findall(r'\(\s*"([^"]+)",\s*"([^"]+)"\s*,?\s*\)', read('property_names')))
values = {}
pv = read('property_values')
heads = [(m.start(), m.group(1)) for m in re.finditer(r'\(\s*"([A-Z]\w+)",\s*&\[', pv)]
for i, (pos, name) in enumerate(heads):
    end = heads[i + 1][0] if i + 1 < len(heads) else len(pv)
    body = pv[pv.index('&[', pos) + 2:end]
    values[name] = dict(re.findall(r'\(\s*"([^"]+)",\s*"([^"]+)"\s*,?\s*\)', body))
gc_vals = dict(values['General_Category'], any='Any', assigned='Assigned', ascii='ASCII')

# Age is cumulative (\p{age=6.0} is everything assigned up to 6.0): the sets are stored in
# chronological order and the lookup unions a prefix of them.
ages = sorted(age, key=lambda v: tuple(map(int, v[1:].split('_'))))
age_first = len(sets)
for v in ages:
    add_set(*age[v])

NO_TABLE = 0xFFFFFFFF        # RX_UNI_NO_TABLE: a known name for which there is nothing, so that errors can say so

# the bare form, \p{name}
binary = {}
for norm in set(prop_names) | set(gc_vals) | set(values['Script']):
    if norm not in ('cf', 'sc', 'lc') and norm in prop_names:
        canon = prop_names[norm]
        if canon in boolp:
            binary[norm] = add_set(*boolp[canon])
        # else: a real property that is not boolean, which upstream reports as not found
    elif norm in gc_vals:
        # Surrogate has a name but no table
        binary[norm] = add_set(*gencat[gc_vals[norm]]) if gc_vals[norm] in gencat else NO_TABLE
    elif norm in values['Script']:
        binary[norm] = add_set(*script[values['Script'][norm]]) if values['Script'][norm] in script else NO_TABLE

# the valued form, \p{name=value}
kinds = ['General_Category', 'Script', 'Script_Extensions', 'Age',
         'Grapheme_Cluster_Break', 'Sentence_Break', 'Word_Break']
tables = {'General_Category': (gc_vals, gencat), 'Script': (values['Script'], script),
          'Script_Extensions': (values.get('Script_Extensions', values['Script']), scx),
          'Age': (values['Age'], age),
          'Grapheme_Cluster_Break': (values['Grapheme_Cluster_Break'], gcb),
          'Sentence_Break': (values['Sentence_Break'], sb), 'Word_Break': (values['Word_Break'], wb)}
valued = []
for k, kind in enumerate(kinds):
    norms, tbl = tables[kind]
    for norm in sorted(norms):
        if norms[norm] in tbl:
            valued.append((k, norm, add_set(*tbl[norms[norm]])))
props = sorted((n, kinds.index(c) if c in kinds else NO_TABLE) for n, c in prop_names.items())

folds = []
fold = read('case_folding_simple')
for m in re.finditer(r"\(\s*" + CHAR + r",\s*&\[(.*?)\]\s*,?\s*\)", fold, re.S):
    for t in re.findall(CHAR, m.group(2), re.S):
        folds.append((ch(m.group(1)), ch(t)))
assert folds == sorted(folds, key=lambda p: p[0])

perl_word = consts(read('perl_word'))['PERL_WORD']
version = re.search(r'Unicode version: ([\d.]+)', read('perl_word')).group(1).rstrip('.')


def dump(f, items, per):
    for i in range(0, len(items), per):
        f.write('    ' + ', '.join(items[i:i + per]) + ',\n')


with open(out, 'w', encoding='ascii', newline='\n') as f:
    f.write('/* GENERATED by tools/gen_unicode.py from rust-lang/regex. Do not edit.\n'
            '   Unicode %s. Data: https://www.unicode.org/license.txt */\n#include "unicode.h"\n\n' % version)
    for (name, switch), words in zip(GROUPS, group_words):
        f.write('#if %s\nstatic const uint32_t %s_words[] = {\n' % (switch, name))
        dump(f, ['0x%X' % w for w in words], 10)
        f.write('};\n#else\n#define %s_words NULL\n#endif\n\n' % name)
    f.write('const uint32_t *const rx_uni_groups[] = {%s};\n\n' % ', '.join(g[0] + '_words' for g in GROUPS))
    f.write('const rx_uni_set rx_uni_sets[] = {\n')
    dump(f, ['{0x%X, %d}' % s for s in sets], 8)
    f.write('};\n\n#if RX_WITH_UNICODE_AGE || RX_WITH_UNICODE_BOOL || RX_WITH_UNICODE_GENCAT || RX_WITH_UNICODE_SCRIPT || RX_WITH_UNICODE_SEGMENT\n'
            'const rx_uni_name rx_uni_binary[] = {\n')
    dump(f, ['{"%s", %d}' % kv for kv in sorted(binary.items())], 4)
    f.write('};\nconst size_t rx_uni_nbinary = %d;\n\n' % len(binary))
    f.write('const rx_uni_name rx_uni_props[] = {\n')
    dump(f, ['{"%s", %d}' % kv for kv in props], 4)
    f.write('};\nconst size_t rx_uni_nprops = %d;\n\n' % len(props))
    f.write('const rx_uni_name rx_uni_values[] = {\n')
    starts = []
    for k in range(len(kinds)):
        rows = ['{"%s", %d}' % (n, s) for kk, n, s in valued if kk == k]
        starts.append((starts[-1] + prevn) if starts else 0)
        prevn = len(rows)
        f.write('    /* %s */\n' % kinds[k])
        dump(f, rows, 4)
    starts.append(starts[-1] + prevn)
    f.write('};\nconst uint32_t rx_uni_value_start[] = {%s};\n' % ', '.join(map(str, starts)))
    f.write('#else\nconst rx_uni_name rx_uni_binary[1], rx_uni_props[1], rx_uni_values[1];\nconst size_t rx_uni_nbinary = 0, rx_uni_nprops = 0;\n'
            'const uint32_t rx_uni_value_start[%d];\n#endif\n\n#if RX_WITH_UNICODE_CASE\n' % len(starts))
    f.write('const rx_range rx_uni_folds[] = {   /* from, to */\n')
    dump(f, ['{0x%X, 0x%X}' % p for p in folds], 6)
    f.write('};\nconst size_t rx_uni_nfolds = %d;\n#else\nconst rx_range rx_uni_folds[1];\nconst size_t rx_uni_nfolds = 0;\n#endif\n\n' % len(folds))
    f.write('#if RX_WITH_UNICODE_PERL || RX_WITH_UNICODE_WORD_BOUNDARY\n')
    f.write('const rx_range rx_uni_perl_word[] = {\n')
    dump(f, ['{0x%X, 0x%X}' % p for p in perl_word], 6)
    f.write('};\nconst size_t rx_uni_nperl_word = %d;\n#else\nconst rx_range rx_uni_perl_word[1];\nconst size_t rx_uni_nperl_word = 0;\n#endif\n\n' % len(perl_word))
    f.write('const uint32_t rx_uni_age_first = %d;\n' % age_first)
    f.write('const uint32_t rx_uni_digit = %d, rx_uni_space = %d, rx_uni_alpha = %d, rx_uni_number = %d,\n    rx_uni_other = %d, rx_uni_separator = %d, rx_uni_extend = %d, rx_uni_ignorable = %d;\n' % (
        set_ids[gencat['Decimal_Number'][0]], set_ids[boolp['White_Space'][0]],
        set_ids[boolp['Alphabetic'][0]], set_ids[gencat['Number'][0]],
        set_ids[gencat['Other'][0]], set_ids[gencat['Separator'][0]], set_ids[boolp['Grapheme_Extend'][0]],
        set_ids[boolp['Default_Ignorable_Code_Point'][0]]))
print('Unicode %s: %d sets, %d range words, %d names, %d values, %d folds, %d \\w ranges' % (
    version, len(sets), sum(map(len, group_words)), len(binary), len(valued), len(folds), len(perl_word)))
assert min(len(age[a][1]) for a in ages) > 0 and len(perl_word) > 700
for k, n in ((boolp, 40), (script, 150), (gcb, 10), (sb, 10), (wb, 15)):
    assert len(k) >= n and all(v[1] for v in k.values()), len(k)
