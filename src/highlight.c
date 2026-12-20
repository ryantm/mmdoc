/* SPDX-License-Identifier: CC0-1.0 */
#include "highlight.h"
#include "fast_scan.h"
#include "highlight_tables.h"
#include <stdint.h>
#include <string.h>

/* ---- Equivalence-class & O(1) CHD Minimal Perfect Hash helpers ---- */

static inline bool cm_has(char c, uint8_t mask) {
  return (HL_CHAR_MASK[(unsigned char)c] & mask) != 0;
}

static inline uint8_t ascii_lower(uint8_t c) {
  return (uint8_t)(c + ((unsigned)(c - 'A') < 26u ? 32u : 0u));
}

/* Portable little-endian 4-byte-chunked multiplicative hash. */
static inline uint32_t hl_hash_cs(const char *s, size_t len, uint32_t seed) {
  uint32_t h = seed ^ (uint32_t)len;
  size_t i = 0;
  while (i + 4 <= len) {
    uint32_t w = (uint32_t)(uint8_t)s[i] | ((uint32_t)(uint8_t)s[i + 1] << 8) |
                 ((uint32_t)(uint8_t)s[i + 2] << 16) |
                 ((uint32_t)(uint8_t)s[i + 3] << 24);
    h = (h ^ w) * 0x9E3779B1u;
    i += 4;
  }
  while (i < len)
    h = (h ^ (uint8_t)s[i++]) * 0x01000193u;
  return h ^ (h >> 16);
}

static __attribute__((noinline)) uint32_t hl_hash_ci4(const char *s, size_t len,
                                                      uint32_t seed) {
  uint32_t h = seed ^ (uint32_t)len;
  size_t i = 0;
  while (i + 4 <= len) {
    uint32_t w = (uint32_t)ascii_lower((uint8_t)s[i]) |
                 ((uint32_t)ascii_lower((uint8_t)s[i + 1]) << 8) |
                 ((uint32_t)ascii_lower((uint8_t)s[i + 2]) << 16) |
                 ((uint32_t)ascii_lower((uint8_t)s[i + 3]) << 24);
    h = (h ^ w) * 0x9E3779B1u;
    i += 4;
  }
  while (i < len)
    h = (h ^ ascii_lower((uint8_t)s[i++])) * 0x01000193u;
  return h ^ (h >> 16);
}

static inline uint32_t hl_chd_slot(uint32_t h, uint32_t disp, uint32_t count) {
  uint32_t x = (h ^ (disp * 0x9E3779B1u)) * 0x85EBCA6Bu;
  x ^= x >> 13;
  return (uint32_t)(((uint64_t)x * (uint64_t)count) >> 32);
}

static inline bool eq_ci_lower(const char *ref, const char *s, size_t len) {
  for (size_t i = 0; i < len; i++) {
    if ((uint8_t)ref[i] != ascii_lower((uint8_t)s[i]))
      return false;
  }
  return true;
}

static HlLang classify_lang(const char *lang, size_t len) {
  if (lang == nullptr || len == 0 || len > HL_LANG_MAX_LEN)
    return HL_PLAIN;
  uint32_t h = hl_hash_ci4(lang, len, HL_LANG_SEED);
  uint32_t slot =
      hl_chd_slot(h, HL_LANG_DISP[h & HL_LANG_BMASK], HL_LANG_COUNT);
  uint16_t meta = HL_LANG_META[slot];
  return ((meta & 31u) == len &&
          eq_ci_lower(HL_LANG_POOL + (meta >> 5), lang, len))
             ? (HlLang)HL_LANG_ID[slot]
             : HL_PLAIN;
}

static inline char lookup_kw(const char *s, size_t len, uint8_t grp, bool ci,
                             uint64_t fmask) {
  if (len < HL_KW_MIN_LEN || len > HL_KW_MAX_LEN)
    return 0;
  unsigned fc = (unsigned)((unsigned char)s[0] - 'A');
  if (fc >= 64u || !((fmask >> fc) & 1u))
    return 0;
  uint32_t h =
      ci ? hl_hash_ci4(s, len, HL_KW_SEED) : hl_hash_cs(s, len, HL_KW_SEED);
  uint32_t slot = hl_chd_slot(h, HL_KW_DISP[h & HL_KW_BMASK], HL_KW_COUNT);
  uint8_t role = (uint8_t)((HL_KW_ROLES[slot] >> (grp * 2u)) & 3u);
  if (role == 0)
    return 0;
  uint16_t meta = HL_KW_META[slot];
  if ((meta & 31u) != len)
    return 0;
  const char *w = HL_KW_POOL + (meta >> 5);
  if (ci ? !eq_ci_lower(w, s, len) : memcmp(w, s, len) != 0)
    return 0;
  return role == 1 ? 'k' : 'n';
}

/* ---- Non-inlined SWAR scan wrappers (L1I-compact, no IPA cloning) ---- */

#if defined(__GNUC__) && !defined(__clang__)
#define HL_NOINLINE __attribute__((noinline, noclone))
#else
#define HL_NOINLINE __attribute__((noinline))
#endif

static HL_NOINLINE size_t hl_scan1(const char *s, size_t len, uint8_t b1) {
  return mmdoc_scan_byte(s, len, b1);
}

static HL_NOINLINE size_t hl_scan2(const char *s, size_t len, uint8_t b1,
                                   uint8_t b2) {
  return mmdoc_scan_2bytes(s, len, b1, b2);
}

static HL_NOINLINE size_t hl_scan3(const char *s, size_t len, uint8_t b1,
                                   uint8_t b2, uint8_t b3) {
  return mmdoc_scan_3bytes(s, len, b1, b2, b3);
}

/* ---- Fast buffered HTML5 Data-State emitter with tag coalescing ---- */

typedef struct {
  MmdocBuf *buf;
  char open_tag;
} HlOut;

static inline int hl_ensure(MmdocBuf *b, size_t extra) {
  return __builtin_expect(extra < b->cap - b->len, 1)
             ? 0
             : mmdoc_buf_reserve(b, extra);
}

static inline int hl_raw(MmdocBuf *b, const char *s, size_t len) {
  if (len == 0)
    return 0;
  if (hl_ensure(b, len) != 0)
    return -1;
  memcpy(b->data + b->len, s, len);
  b->len += len;
  return 0;
}

/* HTML5 Data State (text inside <code>): only '&', '<', '>' need escaping.
 * Literal '"' is valid HTML5 text, saving 10B per quoted string & avoiding
 * quote-escaping stops in SWAR clean-span scans. */
static int hl_escaped(MmdocBuf *b, const char *s, size_t len) {
  size_t i = 0;
  while (i < len) {
    size_t clean = mmdoc_scan_html_text_clean(s + i, len - i);
    if (clean > 0) {
      if (hl_raw(b, s + i, clean) != 0)
        return -1;
      i += clean;
      if (i >= len)
        break;
    }
    const char *ent = (s[i] == '&') ? "&amp;" : (s[i] == '<') ? "&lt;" : "&gt;";
    if (hl_raw(b, ent, s[i] == '&' ? 5u : 4u) != 0)
      return -1;
    i++;
  }
  return 0;
}

static inline int hl_close(HlOut *o) {
  if (o->open_tag == 0)
    return 0;
  if (hl_ensure(o->buf, 6) != 0)
    return -1;
  char *d = o->buf->data + o->buf->len;
  d[0] = '<', d[1] = '/', d[2] = 'h', d[3] = '-', d[4] = o->open_tag,
  d[5] = '>';
  o->buf->len += 6;
  o->open_tag = 0;
  return 0;
}

static bool is_ws_nl(const char *s, size_t len) {
  for (size_t i = 0; i < len; i++) {
    char c = s[i];
    if (c != ' ' && c != '\t' && c != '\n' && c != '\r')
      return false;
  }
  return true;
}

static HL_NOINLINE int hl_emit_slow(HlOut *o, const char *s, size_t plain,
                                    size_t ts, size_t te, char tag,
                                    bool raw_safe, bool gap_dirty) {
  size_t gap = ts - plain, tlen = te - ts;
  if (tlen == 0)
    return 0;
  if (o->open_tag == tag &&
      (gap == 0 || (tag == 'c' && !gap_dirty && is_ws_nl(s + plain, gap)))) {
    if (gap > 0 && hl_raw(o->buf, s + plain, gap) != 0)
      return -1;
    return raw_safe ? hl_raw(o->buf, s + ts, tlen)
                    : hl_escaped(o->buf, s + ts, tlen);
  }
  if (o->open_tag != 0 && hl_close(o) != 0)
    return -1;
  if (gap > 0) {
    if ((gap_dirty ? hl_escaped(o->buf, s + plain, gap)
                   : hl_raw(o->buf, s + plain, gap)) != 0)
      return -1;
  }
  if (hl_ensure(o->buf, 5 + (raw_safe ? tlen : 0)) != 0)
    return -1;
  char *d = o->buf->data + o->buf->len;
  d[0] = '<', d[1] = 'h', d[2] = '-', d[3] = tag, d[4] = '>';
  o->buf->len += 5;
  o->open_tag = tag;
  if (raw_safe) {
    memcpy(d + 5, s + ts, tlen);
    o->buf->len += tlen;
    return 0;
  }
  return hl_escaped(o->buf, s + ts, tlen);
}

/* Inline fast path (used at hl_lex main exit): clean gap + HTML-safe token. */
static inline int hl_emit_fast(HlOut *o, const char *s, size_t plain, size_t ts,
                               size_t te, char tag, bool raw_safe,
                               bool gap_dirty) {
  if (__builtin_expect(!gap_dirty && raw_safe && o->open_tag != tag, 1)) {
    size_t gap = ts - plain, tlen = te - ts;
    size_t close_n = (o->open_tag != 0) ? 6u : 0u;
    if (__builtin_expect(close_n + gap + 5 + tlen < o->buf->cap - o->buf->len,
                         1)) {
      char *d = o->buf->data + o->buf->len;
      if (close_n) {
        d[0] = '<', d[1] = '/', d[2] = 'h', d[3] = '-', d[4] = o->open_tag,
        d[5] = '>';
        d += 6;
      }
      if (gap) {
        memcpy(d, s + plain, gap);
        d += gap;
      }
      d[0] = '<', d[1] = 'h', d[2] = '-', d[3] = tag, d[4] = '>';
      memcpy(d + 5, s + ts, tlen);
      o->buf->len += close_n + gap + 5 + tlen;
      o->open_tag = tag;
      return 0;
    }
  }
  return hl_emit_slow(o, s, plain, ts, te, tag, raw_safe, gap_dirty);
}

#define hl_emit hl_emit_slow

static int hl_flush(HlOut *o, const char *s, size_t plain, size_t end,
                    bool dirty) {
  if (end <= plain)
    return 0;
  if (o->open_tag != 0 && hl_close(o) != 0)
    return -1;
  return dirty ? hl_escaped(o->buf, s + plain, end - plain)
               : hl_raw(o->buf, s + plain, end - plain);
}

static int hl_finish(HlOut *o, const char *s, size_t plain, size_t len,
                     bool dirty) {
  if (plain < len && hl_flush(o, s, plain, len, dirty) != 0)
    return -1;
  if (hl_close(o) != 0)
    return -1;
  if (o->buf->data != nullptr && o->buf->cap > o->buf->len)
    o->buf->data[o->buf->len] = '\0';
  return 0;
}

/* ---- Strictly O(n) SWAR primitive scanners ---- */

static size_t scan_quoted(const char *s, size_t len, size_t i, char q, bool ml,
                          bool raw, bool doubled) {
  size_t j = i + 1;
  while (j < len) {
    j += raw ? (ml ? hl_scan1(s + j, len - j, (uint8_t)q)
                   : hl_scan2(s + j, len - j, (uint8_t)q, '\n'))
             : (ml ? hl_scan2(s + j, len - j, (uint8_t)q, '\\')
                   : hl_scan3(s + j, len - j, (uint8_t)q, '\\', '\n'));
    if (j >= len || s[j] == '\n')
      break;
    if (!raw && s[j] == '\\') {
      j += (j + 1 < len) ? 2 : 1;
      continue;
    }
    if (raw && doubled && j + 1 < len && s[j + 1] == q) {
      j += 2;
      continue;
    }
    return j + 1;
  }
  return j;
}

static size_t scan_triple(const char *s, size_t len, size_t i, char q,
                          bool raw) {
  size_t j = i + 3;
  while (j < len) {
    j += raw ? hl_scan1(s + j, len - j, (uint8_t)q)
             : hl_scan2(s + j, len - j, (uint8_t)q, '\\');
    if (j >= len)
      break;
    if (!raw && s[j] == '\\') {
      j += (j + 1 < len) ? 2 : 1;
      continue;
    }
    if (j + 2 < len && s[j + 1] == q && s[j + 2] == q)
      return j + 3;
    j++;
  }
  return len;
}

static size_t scan_nested_block(const char *s, size_t len, size_t i, char o0,
                                char o1, char c0, char c1, bool nested) {
  size_t j = i + 2;
  for (int d = 1; j < len && d > 0;) {
    j += nested ? hl_scan2(s + j, len - j, (uint8_t)c0, (uint8_t)o0)
                : hl_scan1(s + j, len - j, (uint8_t)c0);
    if (j + 1 >= len)
      return len;
    if (nested && s[j] == o0 && s[j + 1] == o1)
      d++, j += 2;
    else if (s[j] == c0 && s[j + 1] == c1)
      d--, j += 2;
    else
      j++;
  }
  return j;
}

static size_t scan_lua_bracket(const char *s, size_t len, size_t i) {
  if (i >= len || s[i] != '[')
    return 0;
  size_t k = i + 1;
  while (k < len && s[k] == '=')
    k++;
  if (k >= len || s[k] != '[')
    return 0;
  size_t eqs = k - (i + 1), j = k + 1;
  while (j < len) {
    j += hl_scan1(s + j, len - j, ']');
    if (j >= len)
      return len;
    size_t m = j + 1;
    while (m < len && m - (j + 1) < eqs && s[m] == '=')
      m++;
    if (m - (j + 1) == eqs && m < len && s[m] == ']')
      return m + 1;
    j = m;
  }
  return len;
}

static size_t scan_number(const char *s, size_t len, size_t i, uint32_t F) {
  size_t j = i;
  uint8_t sep = (F & LF_STR_CPP_RAW) ? CM_PRIME : 0;
  if (j + 1 < len && s[j] == '0' &&
      (s[j + 1] == 'x' || s[j + 1] == 'X' || s[j + 1] == 'b' ||
       s[j + 1] == 'B' || s[j + 1] == 'o' || s[j + 1] == 'O')) {
    j += 2;
    while (j < len && (cm_has(s[j], CM_HEX | sep) || s[j] == '_'))
      j++;
  } else {
    while (j < len && (cm_has(s[j], CM_DIGIT | sep) || s[j] == '_'))
      j++;
    if (j + 1 < len && s[j] == '.' && cm_has(s[j + 1], CM_DIGIT)) {
      j++;
      while (j < len && (cm_has(s[j], CM_DIGIT | sep) || s[j] == '_'))
        j++;
    }
    if (j < len && (s[j] == 'e' || s[j] == 'E' || s[j] == 'p' || s[j] == 'P')) {
      size_t k = j + 1 + (j + 1 < len && (s[j + 1] == '+' || s[j + 1] == '-'));
      if (k < len && cm_has(s[k], CM_DIGIT)) {
        j = k;
        while (j < len && (cm_has(s[j], CM_DIGIT) || s[j] == '_'))
          j++;
      }
    }
  }
  if (F & LF_CSS_EXT) {
    if (j < len && s[j] == '%')
      j++;
    else
      while (j < len && cm_has(s[j], CM_ALPHA))
        j++;
  } else if ((F & LF_STR_RUST_RAW) && j < len &&
             (s[j] == 'u' || s[j] == 'i' || s[j] == 'f')) {
    while (++j < len && cm_has(s[j], CM_ID))
      ;
  } else {
    while (j < len && (s[j] == 'u' || s[j] == 'U' || s[j] == 'l' ||
                       s[j] == 'L' || s[j] == 'f' || s[j] == 'F'))
      j++;
  }
  return j;
}

static size_t scan_shell_var(const char *s, size_t len, size_t i) {
  if (i + 1 >= len)
    return 0;
  char n = s[i + 1];
  if (n == '{') {
    size_t j = i + 2;
    for (int d = 1; j < len && d > 0 && s[j] != '\n';) {
      if (s[j] == '\\' && j + 1 < len)
        j += 2;
      else
        d += (s[j] == '{') - (s[j] == '}'), j++;
    }
    return j;
  }
  if (cm_has(n, CM_ALPHA)) {
    size_t j = i + 2;
    while (j < len && cm_has(s[j], CM_ID))
      j++;
    return j;
  }
  return (cm_has(n, CM_DIGIT) || n == '@' || n == '*' || n == '?' || n == '$' ||
          n == '#')
             ? i + 2
             : 0;
}

static __attribute__((noinline)) size_t scan_raw_prefixed(const char *s,
                                                          size_t len, size_t i,
                                                          uint32_t F) {
  char c = s[i];
  if ((F & LF_STR_RUST_RAW) && (c == 'r' || ((c == 'b' || c == 'c') &&
                                             i + 1 < len && s[i + 1] == 'r'))) {
    size_t k = (c == 'r') ? i + 1 : i + 2, hashes = 0;
    while (k < len && s[k] == '#')
      hashes++, k++;
    if (k < len && s[k] == '"') {
      for (size_t j = k + 1; j < len;) {
        j += hl_scan1(s + j, len - j, '"');
        if (j >= len)
          return len;
        size_t m = j + 1;
        while (m < len && m - (j + 1) < hashes && s[m] == '#')
          m++;
        if (m - (j + 1) == hashes)
          return m;
        j = m;
      }
      return len;
    }
  }
  if ((F & LF_STR_CPP_RAW) && c == 'R' && i + 1 < len && s[i + 1] == '"') {
    size_t ds = i + 2, k = ds;
    while (k < len && k - ds < 16 && s[k] != '(' && s[k] != '\n' &&
           !cm_has(s[k], CM_WS))
      k++;
    if (k < len && s[k] == '(') {
      size_t dlen = k - ds;
      for (size_t j = k + 1; j < len;) {
        j += hl_scan1(s + j, len - j, ')');
        if (j >= len)
          return len;
        if (j + 1 + dlen < len && memcmp(s + j + 1, s + ds, dlen) == 0 &&
            s[j + 1 + dlen] == '"')
          return j + 2 + dlen;
        j++;
      }
      return len;
    }
  }
  return 0;
}

static size_t scan_rust_char(const char *s, size_t len, size_t i) {
  if (i + 2 >= len || s[i + 1] == '\n')
    return 0;
  if (s[i + 1] == '\\') {
    size_t j = i + 3, lim = (len - j < 12) ? len : j + 12;
    while (j < lim && s[j] != '\'' && s[j] != '\n')
      j++;
    return (j < len && s[j] == '\'') ? j + 1 : 0;
  }
  if (s[i + 1] == '\'')
    return 0;
  unsigned char b = (unsigned char)s[i + 1];
  size_t w = (b < 0x80) ? 1 : (b < 0xE0) ? 2 : (b < 0xF0) ? 3 : 4;
  return (i + 1 + w < len && s[i + 1 + w] == '\'') ? i + 2 + w : 0;
}

static inline bool is_nix_delim(const char *s, size_t i) {
  if (i == 0)
    return true;
  char p = s[i - 1];
  return cm_has(p, CM_WS) || p == '\n' || p == '(' || p == '[' || p == '{' ||
         p == '=' || p == ':' || p == ';' || p == ',' || p == '+';
}

/* ---- Direct-Dispatch Equivalence-Class Pushdown Automaton (EC-SWAR-PDA) ----
 */

typedef enum : uint8_t {
  M_CODE = 0,
  M_DQ_INTERP,
  M_NIX_IND,
  M_BT_INTERP,
  M_EXPR,
  M_CMDSUB,
} HlMode;

typedef struct {
  HlMode mode;
  uint16_t depth;
} HlFrame;

typedef struct {
  const char *delim;
  size_t dlen;
  bool strip_tabs;
} Heredoc;

static constexpr size_t HL_STACK_MAX = 32;

static __attribute__((noinline)) int
consume_heredoc(HlOut *o, const char *s, size_t len, size_t *ip, size_t *plainp,
                bool *dirtyp, Heredoc *hd) {
  size_t i = *ip;
  if (hl_flush(o, s, *plainp, i, *dirtyp) != 0)
    return -1;
  *plainp = i, *dirtyp = false;
  size_t body = i;
  while (i < len) {
    size_t ls = i, le = i + hl_scan1(s + i, len - i, '\n'), cs = ls;
    if (hd->strip_tabs)
      while (cs < le && s[cs] == '\t')
        cs++;
    size_t cl = le - cs - (le > cs && s[le - 1] == '\r');
    if (cl == hd->dlen && memcmp(s + cs, hd->delim, hd->dlen) == 0) {
      if (ls > body) {
        if (hl_emit(o, s, *plainp, body, ls, 's', false, false) != 0)
          return -1;
        *plainp = ls;
      }
      if (hl_emit(o, s, *plainp, ls, le, 'n', false, false) != 0)
        return -1;
      *plainp = *ip = le;
      hd->delim = nullptr;
      return 0;
    }
    i = (le < len) ? le + 1 : len;
  }
  if (i > body && hl_emit(o, s, *plainp, body, i, 's', false, false) != 0)
    return -1;
  *plainp = *ip = i;
  hd->delim = nullptr;
  return 0;
}

static inline int emit_seg(HlOut *o, const char *s, size_t *plainp,
                           bool *dirtyp, size_t seg, size_t end) {
  if (end <= seg)
    return 0;
  if (hl_emit(o, s, *plainp, seg, end, 's', false, *dirtyp) != 0)
    return -1;
  *plainp = end, *dirtyp = false;
  return 0;
}

static __attribute__((noinline)) int
step_interp(HlOut *o, const char *s, size_t len, size_t *ip, size_t *plainp,
            bool *dirtyp, HlFrame *stk, size_t *spp, uint32_t F) {
  size_t i = *ip, sp = *spp, seg = i;
  HlMode mode = stk[sp].mode;
  if (mode == M_NIX_IND) {
    while (i < len) {
      i += hl_scan2(s + i, len - i, '\'', '$');
      if (i >= len)
        break;
      if (s[i] == '\'' && i + 1 < len && s[i + 1] == '\'') {
        if (i + 2 < len && (s[i + 2] == '\'' || s[i + 2] == '$')) {
          i += 3;
          continue;
        }
        if (i + 2 < len && s[i + 2] == '\\') {
          i += (i + 3 < len) ? 4 : 3;
          continue;
        }
        i += 2;
        if (emit_seg(o, s, plainp, dirtyp, seg, i) != 0)
          return -1;
        if (sp > 0)
          sp--;
        goto done;
      }
      if (s[i] == '$' && i + 1 < len && s[i + 1] == '{') {
        if (emit_seg(o, s, plainp, dirtyp, seg, i) != 0)
          return -1;
        i += 2;
        if (sp + 1 < HL_STACK_MAX)
          stk[++sp] = (HlFrame){M_EXPR, 1};
        goto done;
      }
      i++;
    }
  } else {
    char q = (mode == M_BT_INTERP) ? '`' : '"';
    bool sh = (F & LF_STR_SH_INTERP) != 0 && mode == M_DQ_INTERP;
    while (i < len) {
      i += hl_scan3(s + i, len - i, (uint8_t)q, '\\', '$');
      if (i >= len)
        break;
      if (s[i] == '\\') {
        i += (i + 1 < len) ? 2 : 1;
        continue;
      }
      if (s[i] == q) {
        i++;
        if (emit_seg(o, s, plainp, dirtyp, seg, i) != 0)
          return -1;
        if (sp > 0)
          sp--;
        goto done;
      }
      if (!sh && i + 1 < len && s[i + 1] == '{') {
        if (emit_seg(o, s, plainp, dirtyp, seg, i) != 0)
          return -1;
        i += 2;
        if (sp + 1 < HL_STACK_MAX)
          stk[++sp] = (HlFrame){M_EXPR, 1};
        goto done;
      }
      if (sh && i + 1 < len) {
        if (s[i + 1] == '(') {
          if (emit_seg(o, s, plainp, dirtyp, seg, i) != 0)
            return -1;
          i += 2;
          if (sp + 1 < HL_STACK_MAX)
            stk[++sp] = (HlFrame){M_CMDSUB, 1};
          goto done;
        }
        size_t ve = scan_shell_var(s, len, i);
        if (ve > 0) {
          if (emit_seg(o, s, plainp, dirtyp, seg, i) != 0 ||
              hl_emit(o, s, *plainp, i, ve, 'v', false, *dirtyp) != 0)
            return -1;
          i = *plainp = seg = ve, *dirtyp = false;
          continue;
        }
      }
      i++;
    }
  }
  if (emit_seg(o, s, plainp, dirtyp, seg, i) != 0)
    return -1;
done:
  *ip = i, *spp = sp;
  return 0;
}

static int hl_lex(HlOut *o, const char *s, size_t len, HlLang lang) {
  const HlLangSpec spec = HL_LANG_SPECS[lang];
  const uint32_t F = spec.flags;
  const uint8_t kw_grp = spec.kw_grp, id_mask = spec.id_mask;
  const bool kw_ci = (F & LF_KW_CI) != 0;
  const uint64_t fmask = (kw_grp != KW_NONE) ? HL_KW_FMASK[kw_grp] : 0;

  HlFrame stk[HL_STACK_MAX];
  size_t sp = 0;
  stk[0] = (HlFrame){M_CODE, 0};

  Heredoc hd = {nullptr, 0, false};
  size_t i = 0, plain = 0, non_attr_until = 0;
  bool at_bol = true, after_dot = false, key_ctx = true, dirty = false;

  while (i < len) {
    HlMode mode = stk[sp].mode;
    if (__builtin_expect(mode >= M_DQ_INTERP && mode <= M_BT_INTERP, 0)) {
      if (step_interp(o, s, len, &i, &plain, &dirty, stk, &sp, F) != 0)
        return -1;
      continue;
    }

    /* ---- Direct-dispatch 256-entry equivalence-class switch ---- */
    char c = s[i];
    size_t te = i;
    char tag = 0;
    bool raw = false;

    switch (HL_BYTE_ACT[(unsigned char)c]) {
    case BA_PLAIN:
      i++;
      while (i < len && HL_BYTE_ACT[(unsigned char)s[i]] <= BA_WS)
        i++;
      at_bol = after_dot = key_ctx = false;
      continue;

    case BA_WS:
      i++;
      while (i < len && (s[i] == ' ' || s[i] == '\t'))
        i++;
      continue;

    case BA_NL:
      i++;
      at_bol = key_ctx = true;
      after_dot = false;
      if (__builtin_expect(hd.delim != nullptr, 0) &&
          consume_heredoc(o, s, len, &i, &plain, &dirty, &hd) != 0)
        return -1;
      continue;

    case BA_ALPHA: {
      if (__builtin_expect((F & (LF_STR_RUST_RAW | LF_STR_CPP_RAW)) != 0, 0) &&
          (i == 0 || !cm_has(s[i - 1], CM_ID))) {
        size_t re = scan_raw_prefixed(s, len, i, F);
        if (re > 0) {
          te = re, tag = 's';
          break;
        }
      }
      if ((F & LF_SHELL_EXT) && i > 0 &&
          (cm_has(s[i - 1], CM_ID) || s[i - 1] == '-' || s[i - 1] == '/' ||
           s[i - 1] == '.'))
        break;
      size_t j = i + 1;
      while (j < len && cm_has(s[j], id_mask))
        j++;
      te = j;
      /* Nix bare URI (https://...) or relative path (foo/bar.nix) */
      if (F & LF_NIX_EXT) {
        if (j + 2 < len && s[j] == ':' && s[j + 1] == '/' && s[j + 2] == '/') {
          j += 3;
          while (j < len && (unsigned char)s[j] > 0x20 && s[j] != '"' &&
                 s[j] != '\'' && s[j] != ')' && s[j] != ']' && s[j] != '}' &&
                 s[j] != ';')
            j++;
          te = j, tag = 's';
          break;
        }
        if (j + 1 < len && s[j] == '/' && cm_has(s[j + 1], CM_PATH) &&
            s[j + 1] != '/') {
          j++;
          while (j < len && cm_has(s[j], CM_PATH))
            j++;
          te = j, tag = 's', raw = true;
          break;
        }
      }
      if (F & (LF_CONFIG_YAML | LF_CONFIG_TOML | LF_CSS_EXT)) {
        size_t k = j;
        while (k < len && cm_has(s[k], CM_WS))
          k++;
        if (((F & LF_CONFIG_YAML) && key_ctx && k < len && s[k] == ':' &&
             (k + 1 == len || cm_has(s[k + 1], CM_WS) || s[k + 1] == '\n')) ||
            ((F & LF_CONFIG_TOML) && (at_bol || key_ctx) && k < len &&
             s[k] == '=' && (k + 1 >= len || s[k + 1] != '=')) ||
            ((F & LF_CSS_EXT) && k < len && s[k] == ':' &&
             (k + 1 == len || cm_has(s[k + 1], CM_WS) || s[k + 1] == '\n'))) {
          tag = 'a', raw = true;
          break;
        }
      }
      if ((F & LF_NIX_EXT) && !after_dot && i >= non_attr_until && j < len &&
          (s[j] == '=' || s[j] == '.' || s[j] == ' ' || s[j] == '\t')) {
        size_t se = j;
        while (se + 1 < len && s[se] == '.' && cm_has(s[se + 1], CM_ALPHA)) {
          se += 2;
          while (se < len && cm_has(s[se], CM_NIX))
            se++;
        }
        size_t k = se;
        while (k < len && cm_has(s[k], CM_WS))
          k++;
        if (k < len && s[k] == '=' && (k + 1 >= len || s[k + 1] != '=')) {
          te = se, tag = 'a', raw = true;
          break;
        }
        non_attr_until = se;
      }
      if (!(after_dot && (F & LF_NIX_EXT)) && fmask != 0) {
        tag = lookup_kw(s + i, j - i, kw_grp, kw_ci, fmask);
        raw = true;
      }
      if (tag == 0) {
        i = te, at_bol = after_dot = key_ctx = false;
        continue;
      }
      break;
    }

    case BA_DIGIT:
      if (i == 0 ||
          (!cm_has(s[i - 1], CM_ID) &&
           (!(F & LF_NIX_EXT) || (s[i - 1] != '-' && s[i - 1] != '.'))))
        te = scan_number(s, len, i, F), tag = 'n', raw = true;
      break;

    case BA_DQ:
      if (!(F & LF_STR_DQ))
        break;
      if ((F & LF_STR_TRIPLE) && i + 2 < len && s[i + 1] == '"' &&
          s[i + 2] == '"') {
        te = scan_triple(s, len, i, '"', false), tag = 's';
      } else if (F & (LF_STR_DQ_INTERP | LF_STR_SH_INTERP)) {
        /* 1-shot SWAR fast path: 88%+ of Nix/Shell strings have no $/\. */
        size_t j = i + 1 + hl_scan3(s + i + 1, len - (i + 1), '"', '\\', '$');
        if (j < len && s[j] == '"') {
          te = j + 1, tag = 's';
        } else {
          te = i + 1, tag = 's', raw = true;
          if (sp + 1 < HL_STACK_MAX)
            stk[++sp] = (HlFrame){M_DQ_INTERP, 0};
        }
      } else {
        te = scan_quoted(s, len, i, '"', (F & LF_STR_ML_DQ) != 0, false, false);
        tag = 's';
        if (F & LF_JSON_KEY) {
          size_t k = te;
          while (k < len && cm_has(s[k], CM_WS))
            k++;
          if (k < len && s[k] == ':')
            tag = 'a';
        }
      }
      break;

    case BA_SQ:
      if ((F & LF_STR_NIX_IND) && i + 1 < len && s[i + 1] == '\'') {
        size_t j = i + 2 + hl_scan2(s + i + 2, len - (i + 2), '\'', '$');
        if (j + 1 < len && s[j] == '\'' && s[j + 1] == '\'' &&
            (j + 2 >= len ||
             (s[j + 2] != '\'' && s[j + 2] != '$' && s[j + 2] != '\\'))) {
          te = j + 2, tag = 's';
        } else {
          te = i + 2, tag = 's', raw = true;
          if (sp + 1 < HL_STACK_MAX)
            stk[++sp] = (HlFrame){M_NIX_IND, 0};
        }
      } else if (F & LF_STR_SQ) {
        if ((F & LF_STR_TRIPLE) && i + 2 < len && s[i + 1] == '\'' &&
            s[i + 2] == '\'') {
          te = scan_triple(s, len, i, '\'', (F & LF_STR_SQ_RAW) != 0),
          tag = 's';
        } else if (F & LF_STR_RUST_RAW) {
          size_t cl = scan_rust_char(s, len, i);
          if (cl > 0)
            te = cl, tag = 's';
          else if (i + 1 < len && cm_has(s[i + 1], CM_ALPHA)) {
            te = i + 2;
            while (te < len && cm_has(s[te], CM_ID))
              te++;
            tag = 'v', raw = true;
          }
        } else {
          bool ml = (F & LF_STR_SQ_RAW) != 0 &&
                    !(F & (LF_CONFIG_TOML | LF_CONFIG_YAML));
          te = scan_quoted(s, len, i, '\'', ml, (F & LF_STR_SQ_RAW) != 0,
                           (F & LF_STR_SQ_DOUBLED) != 0);
          tag = 's';
        }
      }
      break;

    case BA_BT:
      if (F & LF_STR_BT_RAW)
        te = scan_quoted(s, len, i, '`', true, true, false), tag = 's';
      else if (F & LF_STR_BT_INTERP) {
        te = i + 1, tag = 's', raw = true;
        if (sp + 1 < HL_STACK_MAX)
          stk[++sp] = (HlFrame){M_BT_INTERP, 0};
      }
      break;

    case BA_HASH:
      if ((F & LF_CMT_HASH) &&
          (!(F & LF_CMT_HASH_WS) || at_bol || i == 0 ||
           cm_has(s[i - 1], CM_WS) || s[i - 1] == '\n' || s[i - 1] == ';' ||
           s[i - 1] == '&' || s[i - 1] == '|' || s[i - 1] == '(')) {
        te = i + 1 + hl_scan1(s + i + 1, len - (i + 1), '\n'), tag = 'c';
      } else if ((F & LF_C_PREPROC) && at_bol) {
        size_t j = i + 1;
        while (j < len) {
          j += hl_scan1(s + j, len - j, '\n');
          if (j > i && s[j - 1] == '\\' && j < len) {
            j++;
            continue;
          }
          break;
        }
        te = j, tag = 'n';
      } else if ((F & LF_STR_RUST_RAW) &&
                 ((i + 1 < len && s[i + 1] == '[') ||
                  (i + 2 < len && s[i + 1] == '!' && s[i + 2] == '['))) {
        size_t j = (s[i + 1] == '!') ? i + 3 : i + 2;
        for (int d = 1; j < len && d > 0;) {
          j += hl_scan3(s + j, len - j, '[', ']', '"');
          if (j >= len)
            break;
          if (s[j] == '"')
            j = scan_quoted(s, len, j, '"', true, false, false);
          else
            d += (s[j] == '[') - (s[j] == ']'), j++;
        }
        te = j, tag = 'n';
      } else if ((F & LF_CSS_EXT) && i + 1 < len && cm_has(s[i + 1], CM_HEX)) {
        size_t j = i + 1;
        while (j < len && cm_has(s[j], CM_HEX))
          j++;
        size_t hl = j - (i + 1);
        if ((hl == 3 || hl == 4 || hl == 6 || hl == 8) &&
            (j == len || !cm_has(s[j], CM_ID)))
          te = j, tag = 'n', raw = true;
      }
      break;

    case BA_SLASH:
      if ((F & LF_CMT_SLASH) && i + 1 < len && s[i + 1] == '/')
        te = i + 2 + hl_scan1(s + i + 2, len - (i + 2), '\n'), tag = 'c';
      else if ((F & LF_CMT_BLOCK) && i + 1 < len && s[i + 1] == '*')
        te = scan_nested_block(s, len, i, '/', '*', '*', '/',
                               (F & LF_CMT_BLOCK_NEST) != 0),
        tag = 'c';
      else if ((F & LF_NIX_EXT) && is_nix_delim(s, i) && i + 1 < len &&
               cm_has(s[i + 1], CM_PATH) && s[i + 1] != '/') {
        te = i + 1;
        while (te < len && cm_has(s[te], CM_PATH))
          te++;
        tag = 's', raw = true;
      }
      break;

    case BA_DASH:
      if ((F & LF_CONFIG_YAML) && at_bol) {
        if (i + 2 < len && s[i + 1] == '-' && s[i + 2] == '-' &&
            (i + 3 == len || s[i + 3] == '\n' || cm_has(s[i + 3], CM_WS))) {
          te = i + 3, tag = 'n', raw = true;
          break;
        }
        if (i + 1 == len || cm_has(s[i + 1], CM_WS)) {
          i++;
          continue;
        }
      }
      if ((F & LF_CMT_DASH) && i + 1 < len && s[i + 1] == '-') {
        size_t end = ((F & LF_CMT_LUA_BLOCK) && i + 2 < len && s[i + 2] == '[')
                         ? scan_lua_bracket(s, len, i + 2)
                         : 0;
        te = end ? end : i + 2 + hl_scan1(s + i + 2, len - (i + 2), '\n');
        tag = 'c';
      } else if ((F & LF_JSON_KEY) && i + 1 < len && cm_has(s[i + 1], CM_DIGIT))
        te = scan_number(s, len, i + 1, F), tag = 'n', raw = true;
      else if ((F & LF_CSS_EXT) && i + 2 < len && s[i + 1] == '-' &&
               cm_has(s[i + 2], CM_ID)) {
        te = i + 2;
        while (te < len && cm_has(s[te], CM_SH))
          te++;
        tag = 'v', raw = true;
      }
      break;

    case BA_SEMI:
      if (F & LF_CMT_SEMI)
        te = i + 1 + hl_scan1(s + i + 1, len - (i + 1), '\n'), tag = 'c';
      break;

    case BA_DOLLAR:
      if ((F & LF_SHELL_EXT) && i + 1 < len) {
        if (s[i + 1] == '\'')
          te = scan_quoted(s, len, i + 1, '\'', true, false, false), tag = 's';
        else if (s[i + 1] == '(') {
          te = i + 2;
          if (sp + 1 < HL_STACK_MAX)
            stk[++sp] = (HlFrame){M_CMDSUB, 1};
        } else {
          size_t ve = scan_shell_var(s, len, i);
          if (ve > 0)
            te = ve, tag = 'v';
        }
      }
      break;

    case BA_LT:
      if ((F & LF_NIX_EXT) && i + 1 < len && cm_has(s[i + 1], CM_ID)) {
        size_t j = i + 1;
        while (j < len && cm_has(s[j], CM_PATH) && s[j] != '~')
          j++;
        if (j < len && s[j] == '>')
          te = j + 1, tag = 's';
      } else if ((F & LF_SHELL_EXT) && i + 1 < len && s[i + 1] == '<' &&
                 (i + 2 >= len || s[i + 2] != '<') && hd.delim == nullptr) {
        size_t k = i + 2;
        bool st = (k < len && s[k] == '-') ? (k++, true) : false;
        while (k < len && cm_has(s[k], CM_WS))
          k++;
        char qc = (k < len && (s[k] == '\'' || s[k] == '"')) ? s[k++] : 0;
        if (!qc && k < len && s[k] == '\\')
          k++;
        size_t ds = k;
        while (k < len && cm_has(s[k], CM_CFG))
          k++;
        if (k > ds && k - ds <= 64 && (!qc || (k < len && s[k] == qc))) {
          hd = (Heredoc){s + ds, k - ds, st};
          if (qc)
            k++;
          if (hl_emit(o, s, plain, ds - (qc ? 1u : 0u), k, 'n', false, true) !=
              0)
            return -1;
          i = plain = k, dirty = false, at_bol = false;
          continue;
        }
      }
      if (tag == 0)
        dirty = true;
      break;

    case BA_AT_BANG:
      if ((F & LF_AT_META) && c == '@' && i + 1 < len &&
          cm_has(s[i + 1], CM_ALPHA)) {
        te = i + 2;
        while (te < len && cm_has(s[te], CM_CFG))
          te++;
        tag = (F & LF_CSS_EXT) ? 'k' : 'n', raw = true;
      } else if ((F & LF_CSS_EXT) && c == '!' && i + 10 <= len &&
                 memcmp(s + i, "!important", 10) == 0) {
        te = i + 10, tag = 'k', raw = true;
      }
      break;

    default: /* BA_SPECIAL: { } ( ) [ ] . , ~ \ & > */
      if (c == '&' || c == '>') {
        dirty = true;
        break;
      }
      if (c == '\\' && (F & LF_SHELL_EXT) && i + 1 < len && s[i + 1] != '\n') {
        if (s[i + 1] == '&' || s[i + 1] == '<' || s[i + 1] == '>')
          dirty = true;
        te = i + 2;
        break;
      }
      if ((mode == M_EXPR && (c == '{' || c == '}')) ||
          (mode == M_CMDSUB && (c == '(' || c == ')'))) {
        if (c == '{' || c == '(') {
          stk[sp].depth++;
        } else if (--stk[sp].depth == 0 && sp > 0) {
          if (hl_flush(o, s, plain, i + 1, dirty) != 0)
            return -1;
          plain = i + 1, dirty = false;
          sp--;
        }
        break;
      }
      if (c == '{' && (F & LF_CMT_HASK_BLOCK) && i + 1 < len &&
          s[i + 1] == '-') {
        te = scan_nested_block(s, len, i, '{', '-', '-', '}', true), tag = 'c';
      } else if (c == '[' && (F & LF_CONFIG_TOML) && at_bol) {
        size_t j = i + 1 + hl_scan2(s + i + 1, len - (i + 1), ']', '\n');
        if (j < len && s[j] == ']') {
          j += 1 + (j + 1 < len && s[j + 1] == ']');
          te = j, tag = 't';
        }
      } else if (c == '[' && (F & LF_CMT_LUA_BLOCK)) {
        size_t end = scan_lua_bracket(s, len, i);
        if (end > 0)
          te = end, tag = 's';
      } else if ((c == '.' || c == '~') && (F & LF_NIX_EXT) &&
                 is_nix_delim(s, i)) {
        size_t sl =
            (i + 1 < len && s[i + 1] == '/') ? i + 1
            : (c == '.' && i + 2 < len && s[i + 1] == '.' && s[i + 2] == '/')
                ? i + 2
                : 0;
        if (sl > 0 && sl + 1 < len && cm_has(s[sl + 1], CM_PATH) &&
            s[sl + 1] != '/') {
          te = sl + 1;
          while (te < len && cm_has(s[te], CM_PATH))
            te++;
          tag = 's', raw = true;
        }
      } else if (c == '.' && (F & LF_CONFIG_YAML) && at_bol && i + 2 < len &&
                 s[i + 1] == '.' && s[i + 2] == '.' &&
                 (i + 3 == len || s[i + 3] == '\n' ||
                  cm_has(s[i + 3], CM_WS))) {
        te = i + 3, tag = 'n', raw = true;
      } else if (c == '.') {
        if (i + 1 < len && s[i + 1] == '.') {
          while (i < len && s[i] == '.')
            i++;
          after_dot = false;
        } else {
          i++, after_dot = true;
        }
        at_bol = key_ctx = false;
        continue;
      } else if ((F & (LF_CONFIG_YAML | LF_CONFIG_TOML)) &&
                 (c == '{' || c == ',')) {
        i++, at_bol = after_dot = false, key_ctx = true;
        continue;
      }
      break;
    }

    if (tag != 0) {
      if (hl_emit_fast(o, s, plain, i, te, tag, raw, dirty) != 0)
        return -1;
      plain = te, dirty = false;
    }
    i = (te > i) ? te : i + 1;
    at_bol = after_dot = key_ctx = false;
  }
  return hl_finish(o, s, plain, len, dirty);
}

/* ---- Specialized highlighters: ShellSession, XML, Diff, Markdown ---- */

static int highlight_shellsession(HlOut *o, const char *s, size_t len) {
  size_t i = 0, plain = 0;
  bool cont = false;
  while (i < len) {
    size_t ls = i, le = i + hl_scan1(s + i, len - i, '\n');
    size_t next_i = (le < len) ? le + 1 : len;
    if (cont) {
      if (hl_flush(o, s, plain, ls, true) != 0 ||
          hl_lex(o, s + ls, le - ls, HL_SHELL) != 0)
        return -1;
      plain = le, cont = (le > ls && s[le - 1] == '\\'), i = next_i;
      continue;
    }
    size_t p = ls;
    while (p < le && cm_has(s[p], CM_WS))
      p++;
    size_t pe = 0;
    HlLang cl = HL_SHELL;
    if (p + 2 <= le && s[p] == '$' && s[p + 1] == ' ')
      pe = p + 2;
    else if (p + 10 <= le && memcmp(s + p, "nix-repl> ", 10) == 0)
      pe = p + 10, cl = HL_NIX;
    else if (p + 2 <= le && s[p] == '#' && s[p + 1] == ' ') {
      size_t w = p + 2;
      while (w < le && cm_has(s[w], CM_SH))
        w++;
      if (!(w < le && s[w] == ':'))
        pe = p + 2;
    }
    if (pe > 0) {
      if (hl_emit(o, s, plain, p, pe, 'p', false, true) != 0 ||
          hl_close(o) != 0)
        return -1;
      if (pe < le) {
        if (cl == HL_NIX && s[pe] == ':') {
          size_t k = pe + 1;
          while (k < le && cm_has(s[k], CM_ALPHA))
            k++;
          if (hl_emit(o, s, pe, pe, k, 'k', true, false) != 0 ||
              hl_close(o) != 0)
            return -1;
          if (k < le && hl_lex(o, s + k, le - k, HL_NIX) != 0)
            return -1;
        } else if (hl_lex(o, s + pe, le - pe, cl) != 0) {
          return -1;
        }
      }
      plain = le;
      cont = (cl == HL_SHELL && le > pe && s[le - 1] == '\\');
    }
    i = next_i;
  }
  return hl_finish(o, s, plain, len, true);
}

static size_t scan_xml_delim(const char *s, size_t len, size_t j, char d) {
  while (j + 2 < len) {
    j += hl_scan1(s + j, len - j, (uint8_t)d);
    if (j + 2 < len && s[j + 1] == d && s[j + 2] == '>')
      return j + 3;
    j++;
  }
  return len;
}

static int highlight_xml(HlOut *o, const char *s, size_t len) {
  size_t i = 0, plain = 0;
  while (i < len) {
    i += hl_scan1(s + i, len - i, '<');
    if (i >= len)
      break;
    if (i + 4 <= len && memcmp(s + i, "<!--", 4) == 0) {
      size_t j = scan_xml_delim(s, len, i + 4, '-');
      if (hl_emit(o, s, plain, i, j, 'c', false, true) != 0)
        return -1;
      i = plain = j;
    } else if (i + 9 <= len && memcmp(s + i, "<![CDATA[", 9) == 0) {
      size_t j = scan_xml_delim(s, len, i + 9, ']');
      if (hl_emit(o, s, plain, i, j, 's', false, true) != 0)
        return -1;
      i = plain = j;
    } else if (i + 1 < len && (s[i + 1] == '!' || s[i + 1] == '?')) {
      size_t j = i + 2 + hl_scan1(s + i + 2, len - (i + 2), '>');
      if (j < len)
        j++;
      if (hl_emit(o, s, plain, i, j, 'n', false, true) != 0)
        return -1;
      i = plain = j;
    } else if (i + 1 < len && (cm_has(s[i + 1], CM_ALPHA) || s[i + 1] == '/')) {
      size_t j = i + 1 + (s[i + 1] == '/'), ns = j;
      while (j < len && (cm_has(s[j], CM_CFG) || s[j] == ':'))
        j++;
      if (j > ns) {
        if (hl_emit(o, s, plain, ns, j, 'v', true, true) != 0)
          return -1;
        plain = j;
      }
      while (j < len && s[j] != '>') {
        if (s[j] == '"' || s[j] == '\'') {
          size_t qs = j;
          j = scan_quoted(s, len, j, s[j], true, true, false);
          if (hl_emit(o, s, plain, qs, j, 's', false, true) != 0)
            return -1;
          plain = j;
        } else if (cm_has(s[j], CM_ALPHA)) {
          size_t as = j;
          while (j < len && (cm_has(s[j], CM_CFG) || s[j] == ':'))
            j++;
          if (hl_emit(o, s, plain, as, j, 'a', true, true) != 0)
            return -1;
          plain = j;
        } else {
          j++;
        }
      }
      i = (j < len) ? j + 1 : j;
    } else {
      i++;
    }
  }
  return hl_finish(o, s, plain, len, true);
}

static int highlight_diff(HlOut *o, const char *s, size_t len) {
  size_t i = 0, plain = 0;
  while (i < len) {
    size_t le = i + hl_scan1(s + i, len - i, '\n'), llen = le - i;
    char tag = 0;
    if (llen > 0) {
      if ((llen >= 3 &&
           (memcmp(s + i, "+++", 3) == 0 || memcmp(s + i, "---", 3) == 0)) ||
          (llen >= 2 && memcmp(s + i, "@@", 2) == 0) ||
          (llen >= 5 && memcmp(s + i, "diff ", 5) == 0))
        tag = 'n';
      else if (s[i] == '+')
        tag = 's';
      else if (s[i] == '-')
        tag = 'v';
    }
    if (tag != 0) {
      if (o->open_tag == tag && (tag == 's' || tag == 'v') && plain + 1 == i &&
          s[plain] == '\n') {
        if (hl_raw(o->buf, "\n", 1) != 0 ||
            hl_escaped(o->buf, s + i, llen) != 0)
          return -1;
      } else if (hl_emit(o, s, plain, i, le, tag, false, true) != 0) {
        return -1;
      }
      plain = le;
    }
    i = (le < len) ? le + 1 : len;
  }
  return hl_finish(o, s, plain, len, true);
}

static int highlight_markdown(HlOut *o, const char *s, size_t len) {
  size_t i = 0, plain = 0;
  char fence = 0;
  while (i < len) {
    size_t le = i + hl_scan1(s + i, len - i, '\n'), p = i;
    while (p < le && s[p] == ' ' && p - i < 3)
      p++;
    if (p + 2 < le && (s[p] == '`' || s[p] == '~') && s[p + 1] == s[p] &&
        s[p + 2] == s[p]) {
      fence = (fence == 0) ? s[p] : (fence == s[p] ? 0 : fence);
      if (hl_emit(o, s, plain, i, le, 'n', false, true) != 0)
        return -1;
      plain = le;
    } else if (fence != 0) {
      if (hl_emit(o, s, plain, i, le, 's', false, true) != 0)
        return -1;
      plain = le;
    } else if (p < le && (s[p] == '#' || s[p] == '>')) {
      if (hl_emit(o, s, plain, i, le, s[p] == '#' ? 't' : 'c', false, true) !=
          0)
        return -1;
      plain = le;
    } else {
      for (size_t k = i; k < le;) {
        k += hl_scan1(s + k, le - k, '`');
        if (k >= le)
          break;
        size_t end = k + 1 + hl_scan1(s + k + 1, le - (k + 1), '`');
        if (end >= le)
          break;
        end++;
        if (hl_emit(o, s, plain, k, end, 's', false, true) != 0)
          return -1;
        plain = k = end;
      }
    }
    i = (le < len) ? le + 1 : len;
  }
  return hl_finish(o, s, plain, len, true);
}

int mmdoc_highlight_code(MmdocBuf *out, const char *lang, size_t lang_len,
                         const char *code, size_t code_len) {
  if (code_len == 0)
    return 0;
  if (mmdoc_buf_reserve(out, code_len + (code_len >> 1) + 64) != 0)
    return -1;
  HlLang hl = classify_lang(lang, lang_len);
  HlOut o = {.buf = out, .open_tag = 0};
  switch (hl) {
  case HL_PLAIN:
    return hl_finish(&o, code, 0, code_len, true);
  case HL_SHELLSESSION:
    return highlight_shellsession(&o, code, code_len);
  case HL_XML:
    return highlight_xml(&o, code, code_len);
  case HL_DIFF:
    return highlight_diff(&o, code, code_len);
  case HL_MARKDOWN:
    return highlight_markdown(&o, code, code_len);
  default:
    return hl_lex(&o, code, code_len, hl);
  }
}
