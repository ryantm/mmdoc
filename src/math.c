/* SPDX-License-Identifier: CC0-1.0 */
#include "math.h"
#include "math_tables.h"
#include <ctype.h>
#include <stdckdint.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Limits (strict O(N) / bounded memory guarantees) ---- */

static constexpr size_t MATH_MAX_DEPTH = 96;
static constexpr size_t MATH_MAX_NODES = 131072;
static constexpr size_t MATH_MAX_TOKENS = 262144;
static constexpr size_t MATH_MAX_EXPANSIONS = 1024;
static constexpr size_t MATH_MAX_MACROS = 64;
static constexpr size_t MATH_MAX_ENVS = 16;

/* ---- MathML AST ---- */

typedef enum : uint8_t {
  MNODE_NONE = 0,
  MNODE_MROW,
  MNODE_MI,
  MNODE_MN,
  MNODE_MO,
  MNODE_MTEXT,
  MNODE_MSPACE,
  MNODE_MFRAC,
  MNODE_MSQRT,
  MNODE_MROOT,
  MNODE_MSUB,
  MNODE_MSUP,
  MNODE_MSUBSUP,
  MNODE_MUNDER,
  MNODE_MOVER,
  MNODE_MUNDEROVER,
  MNODE_MMULTISCRIPTS,
  MNODE_MPRESCRIPTS,
  MNODE_MTABLE,
  MNODE_MTR,
  MNODE_MTD,
  MNODE_MSTYLE,
  MNODE_MPADDED,
  MNODE_MPHANTOM,
  MNODE_MERROR,
  MNODE_A,
} MathNodeKind;

typedef enum : uint8_t {
  MV_DEFAULT = 0,
  MV_NORMAL,
  MV_BOLD,
  MV_ITALIC,
  MV_BOLD_ITALIC,
  MV_DOUBLE_STRUCK,
  MV_SCRIPT,
  MV_BOLD_SCRIPT,
  MV_FRAKTUR,
  MV_BOLD_FRAKTUR,
  MV_SANS,
  MV_BOLD_SANS,
  MV_SANS_ITALIC,
  MV_SANS_BOLD_ITALIC,
  MV_MONO,
} MathVariant;

enum : uint32_t {
  MNF_NORMAL_VARIANT = 1u << 0,
  MNF_STRETCHY_TRUE = 1u << 1,
  MNF_STRETCHY_FALSE = 1u << 2,
  MNF_SYMMETRIC = 1u << 3,
  MNF_LARGEOP = 1u << 4,
  MNF_MOVABLE_LIMITS = 1u << 5,
  MNF_FORCE_LIMITS = 1u << 6,
  MNF_FORCE_NOLIMITS = 1u << 7,
  MNF_ACCENT = 1u << 8,
  MNF_FENCE = 1u << 9,
  MNF_FORM_PREFIX = 1u << 10,
  MNF_DISPLAY_TRUE = 1u << 11,
  MNF_DISPLAY_FALSE = 1u << 12,
  MNF_LINETHICK_ZERO = 1u << 13,
  MNF_HAS_SCRIPTLEVEL = 1u << 14,
  MNF_KEEP_MROW = 1u << 15,
  MNF_LSPACE_ZERO = 1u << 16,
  MNF_RSPACE_ZERO = 1u << 17,
  MNF_INVISIBLE_FN = 1u << 18,
  MNF_IS_OP_LIKE = 1u << 19,
  MNF_IS_PREFIX_TRIGGER = 1u << 20,
  MNF_UNDER_BRACE = 1u << 21,
  MNF_OVER_BRACE = 1u << 22,
};

typedef struct {
  uint32_t first_child;
  uint32_t last_child;
  uint32_t next_sibling;
  uint32_t text_off;
  uint32_t text_len;
  uint32_t attr_off; /* extra pre-formatted safe attributes in pool */
  uint32_t attr_len;
  uint32_t flags;
  MathNodeKind kind;
  int8_t scriptlevel;
} MathNode;

/* ---- Token representation ---- */

typedef enum : uint8_t {
  MTOK_EOF = 0,
  MTOK_CMD,    /* \foo or \, (text does not include leading \) */
  MTOK_LBRACE, /* { or \bgroup */
  MTOK_RBRACE, /* } or \egroup */
  MTOK_SUB,    /* _ */
  MTOK_SUP,    /* ^ */
  MTOK_AMP,    /* & */
  MTOK_PRIME,  /* ' */
  MTOK_NUM,    /* digits / decimal */
  MTOK_LETTER, /* single ASCII letter or UTF-8 non-ASCII char */
  MTOK_OTHER,  /* single ASCII punctuation / operator */
  MTOK_SPACE,  /* whitespace run (used in text mode) */
  MTOK_PARAM,  /* #1..#9 */
} MathTokKind;

typedef struct {
  MathTokKind kind;
  uint8_t param_num;
  uint32_t off;
  uint32_t len;
} MathTok;

typedef struct {
  char name[48];
  uint8_t nargs;
  bool has_opt;
  uint32_t opt_tok_off;
  uint32_t opt_tok_len;
  uint32_t body_tok_off;
  uint32_t body_tok_len;
} MathMacro;

typedef struct {
  char name[48];
  uint8_t nargs;
  uint32_t beg_tok_off;
  uint32_t beg_tok_len;
  uint32_t end_tok_off;
  uint32_t end_tok_len;
} MathEnvDef;

typedef struct {
  /* Pool of all strings (src copied + generated UTF-8 / attr strings) */
  char *pool;
  size_t pool_len;
  size_t pool_cap;

  /* Flat AST node array (index 0 = null) */
  MathNode *nodes;
  uint32_t nodes_len;
  uint32_t nodes_cap;

  /* Token stream + macro storage tokens */
  MathTok *toks;
  size_t toks_len;
  size_t toks_cap;

  /* Separate token store for macro bodies so main stream can expand cleanly */
  MathTok *mtoks;
  size_t mtoks_len;
  size_t mtoks_cap;

  MathMacro macros[MATH_MAX_MACROS];
  size_t macros_len;

  MathEnvDef envs[MATH_MAX_ENVS];
  size_t envs_len;

  size_t pos;
  size_t depth;
  size_t expansions;
  bool display;
  bool oom;
} MathParser;

/* ---- Pool & Node helpers ---- */

static uint32_t mp_pool_alloc(MathParser *p, size_t len) {
  if (p->oom)
    return UINT32_MAX;
  size_t need = 0;
  if (ckd_add(&need, p->pool_len, len) || ckd_add(&need, need, 1) ||
      need > UINT32_MAX) {
    p->oom = true;
    return UINT32_MAX;
  }
  if (need > p->pool_cap) {
    size_t nc = p->pool_cap == 0 ? 512 : p->pool_cap;
    while (nc < need) {
      if (ckd_mul(&nc, nc, 2)) {
        nc = need;
        break;
      }
    }
    char *next = realloc(p->pool, nc);
    if (next == nullptr) {
      p->oom = true;
      return UINT32_MAX;
    }
    p->pool = next;
    p->pool_cap = nc;
  }
  uint32_t off = (uint32_t)p->pool_len;
  p->pool_len += len + 1;
  p->pool[off + len] = '\0';
  return off;
}

static uint32_t mp_pool_copy(MathParser *p, const char *s, size_t len) {
  bool in_pool =
      (p->pool != nullptr && s >= p->pool && s < p->pool + p->pool_cap);
  size_t rel = in_pool ? (size_t)(s - p->pool) : 0;
  uint32_t off = mp_pool_alloc(p, len);
  if (off == UINT32_MAX)
    return UINT32_MAX;
  if (in_pool)
    s = p->pool + rel;
  if (len > 0)
    memcpy(p->pool + off, s, len);
  return off;
}

static uint32_t mp_node_new(MathParser *p, MathNodeKind kind) {
  if (p->oom || p->nodes_len >= MATH_MAX_NODES)
    return 0;
  if (p->nodes_len == p->nodes_cap) {
    uint32_t nc = p->nodes_cap == 0 ? 128 : p->nodes_cap * 2;
    if (nc > MATH_MAX_NODES)
      nc = MATH_MAX_NODES;
    size_t bytes = 0;
    if (ckd_mul(&bytes, (size_t)nc, sizeof(*p->nodes))) {
      p->oom = true;
      return 0;
    }
    MathNode *next = realloc(p->nodes, bytes);
    if (next == nullptr) {
      p->oom = true;
      return 0;
    }
    p->nodes = next;
    p->nodes_cap = nc;
  }
  uint32_t id = p->nodes_len++;
  p->nodes[id] = (MathNode){.kind = kind};
  return id;
}

static void mp_node_append(MathParser *p, uint32_t parent, uint32_t child) {
  if (parent == 0 || child == 0)
    return;
  MathNode *pn = &p->nodes[parent];
  p->nodes[child].next_sibling = 0;
  if (pn->last_child == 0) {
    pn->first_child = child;
    pn->last_child = child;
  } else {
    p->nodes[pn->last_child].next_sibling = child;
    pn->last_child = child;
  }
}

static void mp_node_set_text(MathParser *p, uint32_t id, const char *s,
                             size_t len) {
  if (id == 0 || len == 0)
    return;
  uint32_t off = mp_pool_copy(p, s, len);
  if (off != UINT32_MAX) {
    p->nodes[id].text_off = off;
    p->nodes[id].text_len = (uint32_t)len;
  }
}

static void mp_node_append_attr(MathParser *p, uint32_t id, const char *attr,
                                size_t len) {
  if (id == 0 || len == 0)
    return;
  uint32_t old_len = p->nodes[id].attr_len;
  uint32_t old_off = p->nodes[id].attr_off;
  uint32_t off = mp_pool_alloc(p, (size_t)old_len + len);
  if (off == UINT32_MAX)
    return;
  if (old_len > 0)
    memcpy(p->pool + off, p->pool + old_off, old_len);
  memcpy(p->pool + off + old_len, attr, len);
  p->nodes[id].attr_off = off;
  p->nodes[id].attr_len = old_len + (uint32_t)len;
}

static uint32_t mp_make_leaf(MathParser *p, MathNodeKind kind, const char *s,
                             size_t len, uint32_t flags) {
  uint32_t id = mp_node_new(p, kind);
  if (id == 0)
    return 0;
  p->nodes[id].flags = flags;
  mp_node_set_text(p, id, s, len);
  return id;
}

static uint32_t mp_make_empty_mrow(MathParser *p) {
  return mp_node_new(p, MNODE_MROW);
}

static uint32_t mp_wrap_mrow_if_null(MathParser *p, uint32_t id) {
  return id != 0 ? id : mp_make_empty_mrow(p);
}

/* ---- Table lookups ---- */

static const MathSymEntry *lookup_symbol(const char *name, size_t len) {
  size_t lo = 0;
  size_t hi = MATH_SYMBOLS_COUNT;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    const char *mn = MATH_SYMBOLS[mid].name;
    size_t mlen = strlen(mn);
    size_t cmp_len = len < mlen ? len : mlen;
    int cmp = memcmp(mn, name, cmp_len);
    if (cmp == 0) {
      if (mlen == len)
        return &MATH_SYMBOLS[mid];
      cmp = mlen < len ? -1 : 1;
    }
    if (cmp < 0)
      lo = mid + 1;
    else
      hi = mid;
  }
  return nullptr;
}

static const char *lookup_not_symbol(const char *utf8, size_t len) {
  size_t lo = 0;
  size_t hi = MATH_NOT_COUNT;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    const char *mb = MATH_NOT_TABLE[mid].base;
    size_t mlen = strlen(mb);
    size_t cmp_len = len < mlen ? len : mlen;
    int cmp = memcmp(mb, utf8, cmp_len);
    if (cmp == 0) {
      if (mlen == len)
        return MATH_NOT_TABLE[mid].negated;
      cmp = mlen < len ? -1 : 1;
    }
    if (cmp < 0)
      lo = mid + 1;
    else
      hi = mid;
  }
  return nullptr;
}

static bool sanitize_css_color(const char *in, size_t len, char out[32]) {
  while (len > 0 && isspace((unsigned char)in[0])) {
    in++;
    len--;
  }
  while (len > 0 && isspace((unsigned char)in[len - 1]))
    len--;
  if (len == 0 || len >= 30)
    return false;
  /* Hex color #RGB or #RRGGBB */
  if (in[0] == '#' && (len == 4 || len == 7)) {
    for (size_t i = 1; i < len; i++) {
      if (!isxdigit((unsigned char)in[i]))
        return false;
    }
    memcpy(out, in, len);
    out[len] = '\0';
    return true;
  }
  /* Named color (case-insensitive) */
  char lower[32];
  for (size_t i = 0; i < len; i++) {
    if (!isalpha((unsigned char)in[i]))
      return false;
    lower[i] = (char)tolower((unsigned char)in[i]);
  }
  lower[len] = '\0';
  size_t lo = 0;
  size_t hi = MATH_COLORS_COUNT;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    int cmp = strcmp(MATH_COLORS[mid].name, lower);
    if (cmp == 0) {
      snprintf(out, 32, "%s", MATH_COLORS[mid].css);
      return true;
    }
    if (cmp < 0)
      lo = mid + 1;
    else
      hi = mid;
  }
  return false;
}

/* ---- UTF-8 & Unicode Mathematical Alphanumeric Symbols ---- */

static size_t utf8_encode(uint32_t cp, char out[4]) {
  if (cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
    cp = 0xFFFD;
  if (cp < 0x80) {
    out[0] = (char)cp;
    return 1;
  }
  if (cp < 0x800) {
    out[0] = (char)(0xC0 | (cp >> 6));
    out[1] = (char)(0x80 | (cp & 0x3F));
    return 2;
  }
  if (cp < 0x10000) {
    out[0] = (char)(0xE0 | (cp >> 12));
    out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[2] = (char)(0x80 | (cp & 0x3F));
    return 3;
  }
  out[0] = (char)(0xF0 | (cp >> 18));
  out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
  out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
  out[3] = (char)(0x80 | (cp & 0x3F));
  return 4;
}

static uint32_t utf8_decode(const char *s, size_t len, size_t *step) {
  if (len == 0) {
    *step = 0;
    return 0;
  }
  unsigned char b0 = (unsigned char)s[0];
  if (b0 < 0x80) {
    *step = 1;
    return b0;
  }
  if ((b0 & 0xE0) == 0xC0 && len >= 2 && ((unsigned char)s[1] & 0xC0) == 0x80) {
    *step = 2;
    return ((uint32_t)(b0 & 0x1F) << 6) | ((uint32_t)s[1] & 0x3F);
  }
  if ((b0 & 0xF0) == 0xE0 && len >= 3 && ((unsigned char)s[1] & 0xC0) == 0x80 &&
      ((unsigned char)s[2] & 0xC0) == 0x80) {
    *step = 3;
    return ((uint32_t)(b0 & 0x0F) << 12) | (((uint32_t)s[1] & 0x3F) << 6) |
           ((uint32_t)s[2] & 0x3F);
  }
  if ((b0 & 0xF8) == 0xF0 && len >= 4 && ((unsigned char)s[1] & 0xC0) == 0x80 &&
      ((unsigned char)s[2] & 0xC0) == 0x80 &&
      ((unsigned char)s[3] & 0xC0) == 0x80) {
    *step = 4;
    return ((uint32_t)(b0 & 0x07) << 18) | (((uint32_t)s[1] & 0x3F) << 12) |
           (((uint32_t)s[2] & 0x3F) << 6) | ((uint32_t)s[3] & 0x3F);
  }
  *step = 1;
  return 0xFFFD;
}

static uint32_t map_math_alphanum(uint32_t cp, MathVariant v) {
  if (v == MV_DEFAULT || v == MV_NORMAL)
    return cp;

  /* ASCII uppercase A-Z */
  if (cp >= 'A' && cp <= 'Z') {
    uint32_t idx = cp - 'A';
    switch (v) {
    case MV_BOLD:
      return 0x1D400 + idx;
    case MV_ITALIC:
      return 0x1D434 + idx;
    case MV_BOLD_ITALIC:
      return 0x1D468 + idx;
    case MV_SCRIPT:
      switch (cp) {
      case 'B':
        return 0x212C;
      case 'E':
        return 0x2130;
      case 'F':
        return 0x2131;
      case 'H':
        return 0x210B;
      case 'I':
        return 0x2110;
      case 'L':
        return 0x2112;
      case 'M':
        return 0x2133;
      case 'R':
        return 0x211B;
      default:
        return 0x1D49C + idx;
      }
    case MV_BOLD_SCRIPT:
      return 0x1D4D0 + idx;
    case MV_FRAKTUR:
      switch (cp) {
      case 'C':
        return 0x212D;
      case 'H':
        return 0x210C;
      case 'I':
        return 0x2111;
      case 'R':
        return 0x211C;
      case 'Z':
        return 0x2128;
      default:
        return 0x1D504 + idx;
      }
    case MV_DOUBLE_STRUCK:
      switch (cp) {
      case 'C':
        return 0x2102;
      case 'H':
        return 0x210D;
      case 'N':
        return 0x2115;
      case 'P':
        return 0x2119;
      case 'Q':
        return 0x211A;
      case 'R':
        return 0x211D;
      case 'Z':
        return 0x2124;
      default:
        return 0x1D538 + idx;
      }
    case MV_BOLD_FRAKTUR:
      return 0x1D56C + idx;
    case MV_SANS:
      return 0x1D5A0 + idx;
    case MV_BOLD_SANS:
      return 0x1D5D4 + idx;
    case MV_SANS_ITALIC:
      return 0x1D608 + idx;
    case MV_SANS_BOLD_ITALIC:
      return 0x1D63C + idx;
    case MV_MONO:
      return 0x1D670 + idx;
    default:
      return cp;
    }
  }

  /* ASCII lowercase a-z */
  if (cp >= 'a' && cp <= 'z') {
    uint32_t idx = cp - 'a';
    switch (v) {
    case MV_BOLD:
      return 0x1D41A + idx;
    case MV_ITALIC:
      return cp == 'h' ? 0x210E : (0x1D44E + idx);
    case MV_BOLD_ITALIC:
      return 0x1D482 + idx;
    case MV_SCRIPT:
      if (cp == 'e')
        return 0x212F;
      if (cp == 'g')
        return 0x210A;
      if (cp == 'o')
        return 0x2134;
      return 0x1D4B6 + idx;
    case MV_BOLD_SCRIPT:
      return 0x1D4EA + idx;
    case MV_FRAKTUR:
      return 0x1D51E + idx;
    case MV_DOUBLE_STRUCK:
      return 0x1D552 + idx;
    case MV_BOLD_FRAKTUR:
      return 0x1D586 + idx;
    case MV_SANS:
      return 0x1D5BA + idx;
    case MV_BOLD_SANS:
      return 0x1D5EE + idx;
    case MV_SANS_ITALIC:
      return 0x1D622 + idx;
    case MV_SANS_BOLD_ITALIC:
      return 0x1D656 + idx;
    case MV_MONO:
      return 0x1D68A + idx;
    default:
      return cp;
    }
  }

  /* ASCII digits 0-9 */
  if (cp >= '0' && cp <= '9') {
    uint32_t idx = cp - '0';
    switch (v) {
    case MV_BOLD:
    case MV_BOLD_ITALIC:
      return 0x1D7CE + idx;
    case MV_DOUBLE_STRUCK:
      return 0x1D7D8 + idx;
    case MV_SANS:
    case MV_SANS_ITALIC:
      return 0x1D7E2 + idx;
    case MV_BOLD_SANS:
    case MV_SANS_BOLD_ITALIC:
      return 0x1D7EC + idx;
    case MV_MONO:
      return 0x1D7F6 + idx;
    default:
      return cp;
    }
  }

  /* Greek uppercase Alpha..Omega (0x0391..0x03A9, skipping 0x03A2) */
  if (cp >= 0x0391 && cp <= 0x03A9 && cp != 0x03A2) {
    uint32_t idx = cp - 0x0391;
    switch (v) {
    case MV_BOLD:
      return 0x1D6A8 + idx;
    case MV_ITALIC:
      return 0x1D6E2 + idx;
    case MV_BOLD_ITALIC:
      return 0x1D71C + idx;
    case MV_BOLD_SANS:
      return 0x1D756 + idx;
    case MV_SANS_BOLD_ITALIC:
      return 0x1D790 + idx;
    default:
      return cp;
    }
  }

  /* Greek lowercase alpha..omega (0x03B1..0x03C9) */
  if (cp >= 0x03B1 && cp <= 0x03C9) {
    uint32_t idx = cp - 0x03B1;
    switch (v) {
    case MV_BOLD:
      return 0x1D6C2 + idx;
    case MV_ITALIC:
      return 0x1D6FC + idx;
    case MV_BOLD_ITALIC:
      return 0x1D736 + idx;
    case MV_BOLD_SANS:
      return 0x1D770 + idx;
    case MV_SANS_BOLD_ITALIC:
      return 0x1D7AA + idx;
    default:
      return cp;
    }
  }

  /* Greek variants: epsilon(03F5), theta(03D1), kappa(03F0), phi(03D5),
   * rho(03F1), pi(03D6), partial(2202), nabla(2207) */
  int gextra = -1;
  if (cp == 0x2202)
    gextra = 25;
  else if (cp == 0x03F5)
    gextra = 26;
  else if (cp == 0x03D1)
    gextra = 27;
  else if (cp == 0x03F0)
    gextra = 28;
  else if (cp == 0x03D5)
    gextra = 29;
  else if (cp == 0x03F1)
    gextra = 30;
  else if (cp == 0x03D6)
    gextra = 31;
  if (gextra >= 0) {
    switch (v) {
    case MV_BOLD:
      return 0x1D6C2 + (uint32_t)gextra;
    case MV_ITALIC:
      return 0x1D6FC + (uint32_t)gextra;
    case MV_BOLD_ITALIC:
      return 0x1D736 + (uint32_t)gextra;
    case MV_BOLD_SANS:
      return 0x1D770 + (uint32_t)gextra;
    case MV_SANS_BOLD_ITALIC:
      return 0x1D7AA + (uint32_t)gextra;
    default:
      return cp;
    }
  }
  if (cp == 0x2207) {
    switch (v) {
    case MV_BOLD:
      return 0x1D6C1;
    case MV_ITALIC:
      return 0x1D6FB;
    case MV_BOLD_ITALIC:
      return 0x1D735;
    case MV_BOLD_SANS:
      return 0x1D76F;
    case MV_SANS_BOLD_ITALIC:
      return 0x1D7A9;
    default:
      return cp;
    }
  }

  return cp;
}

static void apply_variant_to_text(MathParser *p, uint32_t id, MathVariant v) {
  if (id == 0 || v == MV_DEFAULT)
    return;
  MathNode *n = &p->nodes[id];
  if (n->kind != MNODE_MI && n->kind != MNODE_MN)
    return;
  if (v == MV_NORMAL) {
    if (n->kind == MNODE_MI)
      n->flags |= MNF_NORMAL_VARIANT;
    return;
  }
  if (n->text_len == 0)
    return;
  const char *src = p->pool + n->text_off;
  size_t slen = n->text_len;
  char tmp[128];
  size_t w = 0;
  size_t i = 0;
  bool changed = false;
  while (i < slen && w + 4 < sizeof(tmp)) {
    size_t step = 0;
    uint32_t cp = utf8_decode(src + i, slen - i, &step);
    if (step == 0)
      break;
    uint32_t mapped = map_math_alphanum(cp, v);
    if (mapped != cp)
      changed = true;
    w += utf8_encode(mapped, tmp + w);
    i += step;
  }
  if (changed) {
    uint32_t off = mp_pool_copy(p, tmp, w);
    if (off != UINT32_MAX) {
      p->nodes[id].text_off = off;
      p->nodes[id].text_len = (uint32_t)w;
      p->nodes[id].flags &= ~MNF_NORMAL_VARIANT;
    }
  }
}

static void apply_variant_subtree(MathParser *p, uint32_t root, MathVariant v,
                                  size_t depth) {
  if (root == 0 || v == MV_DEFAULT || depth > MATH_MAX_DEPTH)
    return;
  MathNodeKind k = p->nodes[root].kind;
  if (k == MNODE_MI || k == MNODE_MN) {
    apply_variant_to_text(p, root, v);
    return;
  }
  for (uint32_t c = p->nodes[root].first_child; c != 0;
       c = p->nodes[c].next_sibling) {
    apply_variant_subtree(p, c, v, depth + 1);
  }
}

/* ---- Tokenizer ---- */

static bool mp_push_tok(MathParser *p, MathTok t) {
  if (p->oom || p->toks_len >= MATH_MAX_TOKENS)
    return false;
  if (p->toks_len == p->toks_cap) {
    size_t nc = p->toks_cap == 0 ? 128 : p->toks_cap * 2;
    if (nc > MATH_MAX_TOKENS)
      nc = MATH_MAX_TOKENS;
    size_t bytes = 0;
    if (ckd_mul(&bytes, nc, sizeof(*p->toks))) {
      p->oom = true;
      return false;
    }
    MathTok *next = realloc(p->toks, bytes);
    if (next == nullptr) {
      p->oom = true;
      return false;
    }
    p->toks = next;
    p->toks_cap = nc;
  }
  p->toks[p->toks_len++] = t;
  return true;
}

static uint32_t mp_store_mtoks(MathParser *p, const MathTok *arr, size_t n) {
  if (p->oom || n == 0)
    return 0;
  size_t need = 0;
  if (ckd_add(&need, p->mtoks_len, n) || need > MATH_MAX_TOKENS)
    return UINT32_MAX;
  if (need > p->mtoks_cap) {
    size_t nc = p->mtoks_cap == 0 ? 128 : p->mtoks_cap;
    while (nc < need)
      nc *= 2;
    if (nc > MATH_MAX_TOKENS)
      nc = MATH_MAX_TOKENS;
    size_t bytes = 0;
    if (ckd_mul(&bytes, nc, sizeof(*p->mtoks))) {
      p->oom = true;
      return UINT32_MAX;
    }
    MathTok *next = realloc(p->mtoks, bytes);
    if (next == nullptr) {
      p->oom = true;
      return UINT32_MAX;
    }
    p->mtoks = next;
    p->mtoks_cap = nc;
  }
  uint32_t off = (uint32_t)p->mtoks_len;
  memcpy(p->mtoks + off, arr, n * sizeof(*arr));
  p->mtoks_len += n;
  return off;
}

static void mp_tokenize(MathParser *p, const char *tex, size_t tex_len) {
  uint32_t base = mp_pool_copy(p, tex, tex_len);
  if (base == UINT32_MAX)
    return;
  size_t i = 0;
  while (i < tex_len && !p->oom && p->toks_len < MATH_MAX_TOKENS) {
    unsigned char c = (unsigned char)tex[i];
    if (c == '%') {
      /* TeX comment: skip to newline */
      while (i < tex_len && tex[i] != '\n')
        i++;
      if (i < tex_len)
        i++;
      continue;
    }
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
      size_t s0 = i;
      while (i < tex_len && (tex[i] == ' ' || tex[i] == '\t' ||
                             tex[i] == '\r' || tex[i] == '\n'))
        i++;
      mp_push_tok(
          p, (MathTok){MTOK_SPACE, 0, base + (uint32_t)s0, (uint32_t)(i - s0)});
      continue;
    }
    if (c == '\\') {
      i++;
      if (i >= tex_len) {
        mp_push_tok(p, (MathTok){MTOK_CMD, 0, base + (uint32_t)(i - 1), 1});
        break;
      }
      if (isalpha((unsigned char)tex[i])) {
        size_t s0 = i;
        while (i < tex_len && isalpha((unsigned char)tex[i]))
          i++;
        mp_push_tok(
            p, (MathTok){MTOK_CMD, 0, base + (uint32_t)s0, (uint32_t)(i - s0)});
        /* TeX rule: spaces immediately after a control word are skipped */
        while (i < tex_len && (tex[i] == ' ' || tex[i] == '\t'))
          i++;
      } else {
        /* Control symbol (single character, including \ , \\, \{, \}, \, etc.)
         */
        size_t s0 = i;
        size_t step = 1;
        if ((unsigned char)tex[i] >= 0x80)
          utf8_decode(tex + i, tex_len - i, &step);
        if (step == 0)
          step = 1;
        i += step;
        mp_push_tok(
            p, (MathTok){MTOK_CMD, 0, base + (uint32_t)s0, (uint32_t)step});
      }
      continue;
    }
    if (c == '{') {
      mp_push_tok(p, (MathTok){MTOK_LBRACE, 0, base + (uint32_t)i, 1});
      i++;
      continue;
    }
    if (c == '}') {
      mp_push_tok(p, (MathTok){MTOK_RBRACE, 0, base + (uint32_t)i, 1});
      i++;
      continue;
    }
    if (c == '_') {
      mp_push_tok(p, (MathTok){MTOK_SUB, 0, base + (uint32_t)i, 1});
      i++;
      continue;
    }
    if (c == '^') {
      mp_push_tok(p, (MathTok){MTOK_SUP, 0, base + (uint32_t)i, 1});
      i++;
      continue;
    }
    if (c == '&') {
      mp_push_tok(p, (MathTok){MTOK_AMP, 0, base + (uint32_t)i, 1});
      i++;
      continue;
    }
    if (c == '\'') {
      mp_push_tok(p, (MathTok){MTOK_PRIME, 0, base + (uint32_t)i, 1});
      i++;
      continue;
    }
    if (c == '#' && i + 1 < tex_len && tex[i + 1] >= '1' && tex[i + 1] <= '9') {
      mp_push_tok(p, (MathTok){MTOK_PARAM, (uint8_t)(tex[i + 1] - '0'),
                               base + (uint32_t)i, 2});
      i += 2;
      continue;
    }
    if (isdigit(c) ||
        (c == '.' && i + 1 < tex_len && isdigit((unsigned char)tex[i + 1]))) {
      size_t s0 = i;
      bool saw_dot = (c == '.');
      i++;
      while (i < tex_len) {
        if (isdigit((unsigned char)tex[i])) {
          i++;
        } else if (tex[i] == '.' && !saw_dot && i + 1 < tex_len &&
                   isdigit((unsigned char)tex[i + 1])) {
          saw_dot = true;
          i++;
        } else {
          break;
        }
      }
      mp_push_tok(
          p, (MathTok){MTOK_NUM, 0, base + (uint32_t)s0, (uint32_t)(i - s0)});
      continue;
    }
    if (isalpha(c)) {
      mp_push_tok(p, (MathTok){MTOK_LETTER, 0, base + (uint32_t)i, 1});
      i++;
      continue;
    }
    if (c >= 0x80) {
      size_t step = 0;
      utf8_decode(tex + i, tex_len - i, &step);
      if (step == 0)
        step = 1;
      mp_push_tok(
          p, (MathTok){MTOK_LETTER, 0, base + (uint32_t)i, (uint32_t)step});
      i += step;
      continue;
    }
    mp_push_tok(p, (MathTok){MTOK_OTHER, 0, base + (uint32_t)i, 1});
    i++;
  }
  mp_push_tok(p, (MathTok){MTOK_EOF, 0, 0, 0});
}

/* ---- Token cursor helpers ---- */

static inline MathTok mp_peek_raw(const MathParser *p) {
  if (p->pos >= p->toks_len)
    return (MathTok){MTOK_EOF, 0, 0, 0};
  return p->toks[p->pos];
}

static inline void mp_skip_spaces(MathParser *p) {
  while (p->pos < p->toks_len && p->toks[p->pos].kind == MTOK_SPACE)
    p->pos++;
}

static inline MathTok mp_peek(MathParser *p) {
  mp_skip_spaces(p);
  return mp_peek_raw(p);
}

static inline MathTok mp_next(MathParser *p) {
  mp_skip_spaces(p);
  if (p->pos >= p->toks_len)
    return (MathTok){MTOK_EOF, 0, 0, 0};
  return p->toks[p->pos++];
}

static inline const char *mp_tok_str(const MathParser *p, MathTok t) {
  return t.len > 0 ? (p->pool + t.off) : "";
}

static inline bool mp_tok_is_cmd(const MathParser *p, MathTok t,
                                 const char *name) {
  if (t.kind != MTOK_CMD)
    return false;
  size_t nl = strlen(name);
  return t.len == nl && memcmp(p->pool + t.off, name, nl) == 0;
}

static inline bool mp_tok_is_char(const MathParser *p, MathTok t, char c) {
  return (t.kind == MTOK_OTHER || t.kind == MTOK_LETTER) && t.len == 1 &&
         p->pool[t.off] == c;
}

static bool mp_consume_star(MathParser *p) {
  MathTok t = mp_peek(p);
  if (mp_tok_is_char(p, t, '*')) {
    p->pos++;
    return true;
  }
  return false;
}

/* Splice a token array at p->pos (for macro / environment expansion). */
static bool mp_splice_toks(MathParser *p, const MathTok *ins, size_t ins_len) {
  if (p->oom || ins_len == 0)
    return true;
  if (p->expansions >= MATH_MAX_EXPANSIONS)
    return false;
  size_t new_len = 0;
  if (ckd_add(&new_len, p->toks_len, ins_len) || new_len > MATH_MAX_TOKENS)
    return false;
  p->expansions++;
  if (new_len > p->toks_cap) {
    size_t nc = p->toks_cap == 0 ? 128 : p->toks_cap;
    while (nc < new_len)
      nc *= 2;
    if (nc > MATH_MAX_TOKENS)
      nc = MATH_MAX_TOKENS;
    size_t bytes = 0;
    if (ckd_mul(&bytes, nc, sizeof(*p->toks))) {
      p->oom = true;
      return false;
    }
    MathTok *next = realloc(p->toks, bytes);
    if (next == nullptr) {
      p->oom = true;
      return false;
    }
    p->toks = next;
    p->toks_cap = nc;
  }
  memmove(p->toks + p->pos + ins_len, p->toks + p->pos,
          (p->toks_len - p->pos) * sizeof(*p->toks));
  memcpy(p->toks + p->pos, ins, ins_len * sizeof(*p->toks));
  p->toks_len = new_len;
  return true;
}

static const MathMacro *mp_find_macro(const MathParser *p, const char *name,
                                      size_t len) {
  for (size_t i = p->macros_len; i > 0; i--) {
    const MathMacro *m = &p->macros[i - 1];
    if (strlen(m->name) == len && memcmp(m->name, name, len) == 0)
      return m;
  }
  return nullptr;
}

static const MathEnvDef *mp_find_env(const MathParser *p, const char *name,
                                     size_t len) {
  for (size_t i = p->envs_len; i > 0; i--) {
    const MathEnvDef *e = &p->envs[i - 1];
    if (strlen(e->name) == len && memcmp(e->name, name, len) == 0)
      return e;
  }
  return nullptr;
}

/* Read balanced raw tokens for a macro argument (either { ... } or single
 * token) */
static void mp_read_raw_arg_toks(MathParser *p, size_t *out_start,
                                 size_t *out_len) {
  mp_skip_spaces(p);
  if (p->pos >= p->toks_len || p->toks[p->pos].kind == MTOK_EOF) {
    *out_start = p->pos;
    *out_len = 0;
    return;
  }
  if (p->toks[p->pos].kind == MTOK_LBRACE) {
    p->pos++;
    size_t start = p->pos;
    size_t depth = 1;
    while (p->pos < p->toks_len && p->toks[p->pos].kind != MTOK_EOF) {
      if (p->toks[p->pos].kind == MTOK_LBRACE)
        depth++;
      else if (p->toks[p->pos].kind == MTOK_RBRACE) {
        depth--;
        if (depth == 0) {
          *out_start = start;
          *out_len = p->pos - start;
          p->pos++;
          return;
        }
      }
      p->pos++;
    }
    *out_start = start;
    *out_len = p->pos - start;
    return;
  }
  *out_start = p->pos;
  *out_len = 1;
  p->pos++;
}

/* Read a balanced raw string from {...} (or single token) into buf */
static size_t mp_read_raw_braced_str(MathParser *p, char *buf, size_t cap) {
  mp_skip_spaces(p);
  size_t w = 0;
  if (p->pos >= p->toks_len || p->toks[p->pos].kind == MTOK_EOF) {
    buf[0] = '\0';
    return 0;
  }
  if (p->toks[p->pos].kind == MTOK_LBRACE) {
    p->pos++;
    size_t depth = 1;
    while (p->pos < p->toks_len && p->toks[p->pos].kind != MTOK_EOF) {
      MathTok t = p->toks[p->pos++];
      if (t.kind == MTOK_LBRACE) {
        depth++;
        if (w + 1 < cap)
          buf[w++] = '{';
      } else if (t.kind == MTOK_RBRACE) {
        depth--;
        if (depth == 0)
          break;
        if (w + 1 < cap)
          buf[w++] = '}';
      } else if (t.kind == MTOK_CMD) {
        if (w + 1 < cap)
          buf[w++] = '\\';
        size_t cl = t.len < cap - 1 - w ? t.len : cap - 1 - w;
        if (cl > 0) {
          memcpy(buf + w, p->pool + t.off, cl);
          w += cl;
        }
      } else {
        size_t cl = t.len < cap - 1 - w ? t.len : cap - 1 - w;
        if (cl > 0) {
          memcpy(buf + w, p->pool + t.off, cl);
          w += cl;
        }
      }
    }
  } else {
    MathTok t = p->toks[p->pos++];
    size_t cl = t.len < cap - 1 ? t.len : cap - 1;
    if (cl > 0) {
      memcpy(buf, p->pool + t.off, cl);
      w = cl;
    }
  }
  buf[w] = '\0';
  return w;
}

/* Read optional [...] argument as raw string; returns true if present */
static bool mp_read_opt_bracket_str(MathParser *p, char *buf, size_t cap) {
  size_t saved = p->pos;
  mp_skip_spaces(p);
  if (p->pos >= p->toks_len || !mp_tok_is_char(p, p->toks[p->pos], '[')) {
    p->pos = saved;
    buf[0] = '\0';
    return false;
  }
  p->pos++;
  size_t w = 0;
  size_t bdepth = 0;
  while (p->pos < p->toks_len && p->toks[p->pos].kind != MTOK_EOF) {
    MathTok t = p->toks[p->pos++];
    if (t.kind == MTOK_LBRACE) {
      bdepth++;
      if (w + 1 < cap)
        buf[w++] = '{';
    } else if (t.kind == MTOK_RBRACE) {
      if (bdepth > 0)
        bdepth--;
      if (w + 1 < cap)
        buf[w++] = '}';
    } else if (bdepth == 0 && mp_tok_is_char(p, t, ']')) {
      break;
    } else {
      size_t cl = t.len < cap - 1 - w ? t.len : cap - 1 - w;
      if (cl > 0) {
        memcpy(buf + w, p->pool + t.off, cl);
        w += cl;
      }
    }
  }
  buf[w] = '\0';
  return true;
}

/* ---- Forward declarations ---- */

typedef enum : uint8_t {
  STOP_EOF = 0,
  STOP_RBRACE,
  STOP_RIGHT,
  STOP_END_ENV,
  STOP_RBRACKET,
  STOP_CELL, /* stops at &, \\, \cr, \end */
} StopMode;

typedef struct {
  MathVariant variant;
  bool in_text;
  bool display;
} ParseEnv;

static uint32_t parse_list(MathParser *p, StopMode stop, ParseEnv env,
                           uint32_t *out_tag);
static uint32_t parse_arg(MathParser *p, ParseEnv env);
static uint32_t parse_opt_arg(MathParser *p, ParseEnv env, bool *present);
static uint32_t parse_text_arg(MathParser *p, ParseEnv env, const char *cls);
static uint32_t parse_delim(MathParser *p, bool stretchy, const char *minsize);

/* ---- Delimiter parsing ---- */

static bool read_delimiter_glyph(MathParser *p, char out[16], size_t *out_len,
                                 bool *is_null) {
  *is_null = false;
  MathTok t = mp_peek(p);
  if (t.kind == MTOK_EOF)
    return false;
  if (t.kind == MTOK_OTHER && t.len == 1) {
    char c = p->pool[t.off];
    if (c == '.') {
      p->pos++;
      *is_null = true;
      *out_len = 0;
      out[0] = '\0';
      return true;
    }
    if (c == '(' || c == ')' || c == '[' || c == ']' || c == '|' || c == '/' ||
        c == '<' || c == '>') {
      p->pos++;
      if (c == '<') {
        memcpy(out, "\xE2\x9F\xA8", 3);
        *out_len = 3;
      } else if (c == '>') {
        memcpy(out, "\xE2\x9F\xA9", 3);
        *out_len = 3;
      } else {
        out[0] = c;
        *out_len = 1;
      }
      out[*out_len] = '\0';
      return true;
    }
  }
  if (t.kind == MTOK_CMD) {
    const char *cn = mp_tok_str(p, t);
    const MathSymEntry *sym = lookup_symbol(cn, t.len);
    if (sym != nullptr &&
        (sym->kind == MSYM_MO_OPEN || sym->kind == MSYM_MO_CLOSE ||
         (sym->flags & MSYM_F_STRETCHY))) {
      p->pos++;
      size_t sl = strlen(sym->utf8);
      if (sl >= 16)
        sl = 15;
      memcpy(out, sym->utf8, sl);
      out[sl] = '\0';
      *out_len = sl;
      return true;
    }
  }
  return false;
}

static uint32_t parse_delim(MathParser *p, bool stretchy, const char *minsize) {
  char glyph[16];
  size_t glen = 0;
  bool is_null = false;
  if (!read_delimiter_glyph(p, glyph, &glen, &is_null))
    return 0;
  if (is_null)
    return 0;
  uint32_t flags = MNF_FENCE | MNF_SYMMETRIC |
                   (stretchy ? MNF_STRETCHY_TRUE : MNF_STRETCHY_FALSE);
  uint32_t mo = mp_make_leaf(p, MNODE_MO, glyph, glen, flags);
  if (mo != 0 && minsize != nullptr) {
    char attr[64];
    int n = snprintf(attr, sizeof(attr), " minsize=\"%s\" maxsize=\"%s\"",
                     minsize, minsize);
    if (n > 0)
      mp_node_append_attr(p, mo, attr, (size_t)n);
  }
  return mo;
}

/* ---- Safe dimension parsing (for \kern, \hspace, \mspace, \rule) ---- */

static bool sanitize_tex_dim(const char *in, size_t len, char out[32]) {
  while (len > 0 && isspace((unsigned char)in[0])) {
    in++;
    len--;
  }
  while (len > 0 && isspace((unsigned char)in[len - 1]))
    len--;
  if (len == 0 || len >= 28)
    return false;
  size_t i = 0;
  if (in[i] == '+' || in[i] == '-')
    i++;
  size_t digits = 0;
  bool dot = false;
  while (i < len) {
    if (isdigit((unsigned char)in[i])) {
      digits++;
      i++;
    } else if (in[i] == '.' && !dot) {
      dot = true;
      i++;
    } else {
      break;
    }
  }
  if (digits == 0)
    return false;
  double val = strtod(in, nullptr);
  while (i < len && isspace((unsigned char)in[i]))
    i++;
  const char *unit = in + i;
  size_t ulen = len - i;
  if (ulen == 2 && memcmp(unit, "mu", 2) == 0) {
    /* 18mu = 1em */
    snprintf(out, 32, "%.3gem", val / 18.0);
    return true;
  }
  if (ulen == 2 && (memcmp(unit, "em", 2) == 0 || memcmp(unit, "ex", 2) == 0 ||
                    memcmp(unit, "pt", 2) == 0 || memcmp(unit, "px", 2) == 0 ||
                    memcmp(unit, "cm", 2) == 0 || memcmp(unit, "mm", 2) == 0 ||
                    memcmp(unit, "in", 2) == 0 || memcmp(unit, "pc", 2) == 0)) {
    snprintf(out, 32, "%.4g%c%c", val, unit[0], unit[1]);
    return true;
  }
  if (ulen == 0) {
    snprintf(out, 32, "%.4gem", val);
    return true;
  }
  return false;
}

/* ---- Macro definition handlers ---- */

static void parse_newcommand(MathParser *p) {
  mp_consume_star(p);
  char name[48];
  size_t nlen = 0;
  mp_skip_spaces(p);
  MathTok t = mp_peek_raw(p);
  if (t.kind == MTOK_LBRACE) {
    p->pos++;
    t = mp_next(p);
    if (t.kind == MTOK_CMD && t.len < sizeof(name)) {
      memcpy(name, p->pool + t.off, t.len);
      nlen = t.len;
      name[nlen] = '\0';
    }
    if (mp_peek(p).kind == MTOK_RBRACE)
      p->pos++;
  } else if (t.kind == MTOK_CMD) {
    p->pos++;
    if (t.len < sizeof(name)) {
      memcpy(name, p->pool + t.off, t.len);
      nlen = t.len;
      name[nlen] = '\0';
    }
  }
  uint8_t nargs = 0;
  char opt_buf[32];
  if (mp_read_opt_bracket_str(p, opt_buf, sizeof(opt_buf))) {
    int v = atoi(opt_buf);
    if (v >= 0 && v <= 9)
      nargs = (uint8_t)v;
  }
  /* Optional default value for #1: [default] */
  bool has_opt = false;
  uint32_t opt_off = 0, opt_len = 0;
  size_t saved = p->pos;
  if (mp_tok_is_char(p, mp_peek(p), '[')) {
    p->pos++;
    size_t os = p->pos;
    size_t bd = 0;
    while (p->pos < p->toks_len && p->toks[p->pos].kind != MTOK_EOF) {
      if (p->toks[p->pos].kind == MTOK_LBRACE)
        bd++;
      else if (p->toks[p->pos].kind == MTOK_RBRACE && bd > 0)
        bd--;
      else if (bd == 0 && mp_tok_is_char(p, p->toks[p->pos], ']'))
        break;
      p->pos++;
    }
    size_t ol = p->pos - os;
    if (p->pos < p->toks_len && mp_tok_is_char(p, p->toks[p->pos], ']'))
      p->pos++;
    opt_off = mp_store_mtoks(p, p->toks + os, ol);
    if (opt_off != UINT32_MAX) {
      opt_len = (uint32_t)ol;
      has_opt = true;
    }
  } else {
    p->pos = saved;
  }

  size_t bs = 0, bl = 0;
  mp_read_raw_arg_toks(p, &bs, &bl);
  if (nlen == 0 || p->macros_len >= MATH_MAX_MACROS)
    return;
  uint32_t boff = mp_store_mtoks(p, p->toks + bs, bl);
  if (boff == UINT32_MAX)
    return;
  MathMacro *m = &p->macros[p->macros_len++];
  memset(m, 0, sizeof(*m));
  memcpy(m->name, name, nlen + 1);
  m->nargs = nargs;
  m->has_opt = has_opt;
  m->opt_tok_off = opt_off;
  m->opt_tok_len = opt_len;
  m->body_tok_off = boff;
  m->body_tok_len = (uint32_t)bl;
}

static void parse_def(MathParser *p) {
  mp_skip_spaces(p);
  MathTok t = mp_peek_raw(p);
  char name[48];
  size_t nlen = 0;
  if (t.kind == MTOK_CMD && t.len < sizeof(name)) {
    p->pos++;
    memcpy(name, p->pool + t.off, t.len);
    nlen = t.len;
    name[nlen] = '\0';
  }
  uint8_t nargs = 0;
  while (p->pos < p->toks_len && p->toks[p->pos].kind != MTOK_EOF &&
         p->toks[p->pos].kind != MTOK_LBRACE) {
    if (p->toks[p->pos].kind == MTOK_PARAM && p->toks[p->pos].param_num > nargs)
      nargs = p->toks[p->pos].param_num;
    p->pos++;
  }
  size_t bs = 0, bl = 0;
  mp_read_raw_arg_toks(p, &bs, &bl);
  if (nlen == 0 || p->macros_len >= MATH_MAX_MACROS)
    return;
  uint32_t boff = mp_store_mtoks(p, p->toks + bs, bl);
  if (boff == UINT32_MAX)
    return;
  MathMacro *m = &p->macros[p->macros_len++];
  memset(m, 0, sizeof(*m));
  memcpy(m->name, name, nlen + 1);
  m->nargs = nargs;
  m->body_tok_off = boff;
  m->body_tok_len = (uint32_t)bl;
}

static void parse_let(MathParser *p) {
  MathTok lhs = mp_next(p);
  if (mp_tok_is_char(p, mp_peek(p), '='))
    p->pos++;
  MathTok rhs = mp_next(p);
  if (lhs.kind != MTOK_CMD || lhs.len >= 48 || rhs.kind == MTOK_EOF ||
      p->macros_len >= MATH_MAX_MACROS)
    return;
  uint32_t boff = mp_store_mtoks(p, &rhs, 1);
  if (boff == UINT32_MAX)
    return;
  MathMacro *m = &p->macros[p->macros_len++];
  memset(m, 0, sizeof(*m));
  memcpy(m->name, p->pool + lhs.off, lhs.len);
  m->name[lhs.len] = '\0';
  m->nargs = 0;
  m->body_tok_off = boff;
  m->body_tok_len = 1;
}

static void parse_declare_math_operator(MathParser *p) {
  bool starred = mp_consume_star(p);
  char name[48];
  size_t nlen = 0;
  mp_skip_spaces(p);
  MathTok t = mp_peek_raw(p);
  if (t.kind == MTOK_LBRACE) {
    p->pos++;
    t = mp_next(p);
    if (t.kind == MTOK_CMD && t.len < sizeof(name)) {
      memcpy(name, p->pool + t.off, t.len);
      nlen = t.len;
      name[nlen] = '\0';
    }
    if (mp_peek(p).kind == MTOK_RBRACE)
      p->pos++;
  } else if (t.kind == MTOK_CMD && t.len < sizeof(name)) {
    p->pos++;
    memcpy(name, p->pool + t.off, t.len);
    nlen = t.len;
    name[nlen] = '\0';
  }
  size_t bs = 0, bl = 0;
  mp_read_raw_arg_toks(p, &bs, &bl);
  if (nlen == 0 || p->macros_len >= MATH_MAX_MACROS)
    return;
  /* Build \operatorname[*]{body} */
  uint32_t op_off = mp_pool_copy(p, "operatorname", 12);
  uint32_t star_off = mp_pool_copy(p, "*", 1);
  uint32_t lb_off = mp_pool_copy(p, "{", 1);
  uint32_t rb_off = mp_pool_copy(p, "}", 1);
  if (op_off == UINT32_MAX || star_off == UINT32_MAX || lb_off == UINT32_MAX ||
      rb_off == UINT32_MAX)
    return;
  size_t total = bl + (starred ? 4 : 3);
  MathTok *tmp = malloc(total * sizeof(*tmp));
  if (tmp == nullptr) {
    p->oom = true;
    return;
  }
  size_t k = 0;
  tmp[k++] = (MathTok){MTOK_CMD, 0, op_off, 12};
  if (starred)
    tmp[k++] = (MathTok){MTOK_OTHER, 0, star_off, 1};
  tmp[k++] = (MathTok){MTOK_LBRACE, 0, lb_off, 1};
  if (bl > 0) {
    memcpy(tmp + k, p->toks + bs, bl * sizeof(*tmp));
    k += bl;
  }
  tmp[k++] = (MathTok){MTOK_RBRACE, 0, rb_off, 1};
  uint32_t boff = mp_store_mtoks(p, tmp, k);
  free(tmp);
  if (boff == UINT32_MAX)
    return;
  MathMacro *m = &p->macros[p->macros_len++];
  memset(m, 0, sizeof(*m));
  memcpy(m->name, name, nlen + 1);
  m->body_tok_off = boff;
  m->body_tok_len = (uint32_t)k;
}

static void parse_newenvironment(MathParser *p) {
  mp_consume_star(p);
  char name[48];
  size_t nlen = mp_read_raw_braced_str(p, name, sizeof(name));
  uint8_t nargs = 0;
  char opt_buf[32];
  if (mp_read_opt_bracket_str(p, opt_buf, sizeof(opt_buf))) {
    int v = atoi(opt_buf);
    if (v >= 0 && v <= 9)
      nargs = (uint8_t)v;
  }
  /* Skip optional default argument if present */
  mp_read_opt_bracket_str(p, opt_buf, sizeof(opt_buf));
  size_t bs = 0, bl = 0, es = 0, el = 0;
  mp_read_raw_arg_toks(p, &bs, &bl);
  mp_read_raw_arg_toks(p, &es, &el);
  if (nlen == 0 || p->envs_len >= MATH_MAX_ENVS)
    return;
  uint32_t boff = mp_store_mtoks(p, p->toks + bs, bl);
  uint32_t eoff = mp_store_mtoks(p, p->toks + es, el);
  if (boff == UINT32_MAX || eoff == UINT32_MAX)
    return;
  MathEnvDef *e = &p->envs[p->envs_len++];
  memset(e, 0, sizeof(*e));
  memcpy(e->name, name, nlen + 1);
  e->nargs = nargs;
  e->beg_tok_off = boff;
  e->beg_tok_len = (uint32_t)bl;
  e->end_tok_off = eoff;
  e->end_tok_len = (uint32_t)el;
}

static bool expand_macro(MathParser *p, const MathMacro *m) {
  if (p->expansions >= MATH_MAX_EXPANSIONS)
    return false;
  size_t arg_s[9] = {};
  size_t arg_l[9] = {};
  bool arg_in_mtoks[9] = {};
  uint8_t arg_idx = 0;
  if (m->has_opt && m->nargs >= 1) {
    size_t saved = p->pos;
    if (mp_tok_is_char(p, mp_peek(p), '[')) {
      p->pos++;
      size_t os = p->pos;
      size_t bd = 0;
      while (p->pos < p->toks_len && p->toks[p->pos].kind != MTOK_EOF) {
        if (p->toks[p->pos].kind == MTOK_LBRACE)
          bd++;
        else if (p->toks[p->pos].kind == MTOK_RBRACE && bd > 0)
          bd--;
        else if (bd == 0 && mp_tok_is_char(p, p->toks[p->pos], ']'))
          break;
        p->pos++;
      }
      arg_s[0] = os;
      arg_l[0] = p->pos - os;
      if (p->pos < p->toks_len && mp_tok_is_char(p, p->toks[p->pos], ']'))
        p->pos++;
    } else {
      p->pos = saved;
      arg_s[0] = m->opt_tok_off;
      arg_l[0] = m->opt_tok_len;
      arg_in_mtoks[0] = true;
    }
    arg_idx = 1;
  }
  for (; arg_idx < m->nargs && arg_idx < 9; arg_idx++)
    mp_read_raw_arg_toks(p, &arg_s[arg_idx], &arg_l[arg_idx]);

  /* Compute expanded length */
  size_t out_len = 0;
  for (uint32_t i = 0; i < m->body_tok_len; i++) {
    MathTok bt = p->mtoks[m->body_tok_off + i];
    if (bt.kind == MTOK_PARAM && bt.param_num >= 1 &&
        bt.param_num <= m->nargs) {
      if (ckd_add(&out_len, out_len, arg_l[bt.param_num - 1]))
        return false;
    } else {
      out_len++;
    }
  }
  if (out_len == 0)
    return true;
  if (out_len > MATH_MAX_TOKENS)
    return false;
  MathTok *exp = malloc(out_len * sizeof(*exp));
  if (exp == nullptr) {
    p->oom = true;
    return false;
  }
  size_t w = 0;
  for (uint32_t i = 0; i < m->body_tok_len; i++) {
    MathTok bt = p->mtoks[m->body_tok_off + i];
    if (bt.kind == MTOK_PARAM && bt.param_num >= 1 &&
        bt.param_num <= m->nargs) {
      uint8_t idx = (uint8_t)(bt.param_num - 1);
      const MathTok *src =
          arg_in_mtoks[idx] ? (p->mtoks + arg_s[idx]) : (p->toks + arg_s[idx]);
      if (arg_l[idx] > 0) {
        memcpy(exp + w, src, arg_l[idx] * sizeof(*exp));
        w += arg_l[idx];
      }
    } else {
      exp[w++] = bt;
    }
  }
  bool ok = mp_splice_toks(p, exp, w);
  free(exp);
  return ok;
}

/* ---- Text mode argument parser (\text, \textrm, \textbf, etc.) ---- */

static void flush_text_buf(MathParser *p, uint32_t row, MmdocBuf *cur,
                           const char *cls) {
  if (cur->len == 0)
    return;
  /* Replace leading and trailing ASCII spaces with NBSP so MathML/HTML
   * preserves intentional spacing in \text{ if } */
  MmdocBuf norm;
  mmdoc_buf_init(&norm, cur->len + 16);
  for (size_t k = 0; k < cur->len; k++) {
    if (cur->data[k] == ' ' && (k == 0 || k + 1 == cur->len)) {
      if (mmdoc_buf_reserve(&norm, 2) == 0) {
        norm.data[norm.len++] = (char)0xC2;
        norm.data[norm.len++] = (char)0xA0;
        norm.data[norm.len] = '\0';
      }
    } else if (mmdoc_buf_reserve(&norm, 1) == 0) {
      norm.data[norm.len++] = cur->data[k];
      norm.data[norm.len] = '\0';
    }
  }
  uint32_t mt =
      mp_make_leaf(p, MNODE_MTEXT, norm.data ? norm.data : "", norm.len, 0);
  if (mt != 0 && cls != nullptr)
    mp_node_append_attr(p, mt, cls, strlen(cls));
  mp_node_append(p, row, mt);
  mmdoc_buf_free(&norm);
  cur->len = 0;
}

static uint32_t parse_text_arg(MathParser *p, ParseEnv env, const char *cls) {
  mp_skip_spaces(p);
  if (p->pos >= p->toks_len || p->toks[p->pos].kind == MTOK_EOF)
    return mp_make_leaf(p, MNODE_MTEXT, "", 0, 0);

  if (p->toks[p->pos].kind != MTOK_LBRACE) {
    MathTok t = p->toks[p->pos++];
    uint32_t mt = mp_make_leaf(p, MNODE_MTEXT, mp_tok_str(p, t), t.len, 0);
    if (mt != 0 && cls != nullptr)
      mp_node_append_attr(p, mt, cls, strlen(cls));
    return mt;
  }
  p->pos++; /* consume '{' */

  uint32_t row = mp_node_new(p, MNODE_MROW);
  if (row == 0)
    return 0;
  MmdocBuf cur;
  mmdoc_buf_init(&cur, 64);

  size_t bdepth = 1;
  while (p->pos < p->toks_len && p->toks[p->pos].kind != MTOK_EOF && !p->oom) {
    MathTok t = p->toks[p->pos++];
    if (t.kind == MTOK_LBRACE) {
      bdepth++;
      continue;
    }
    if (t.kind == MTOK_RBRACE) {
      bdepth--;
      if (bdepth == 0)
        break;
      continue;
    }
    if (t.kind == MTOK_OTHER && t.len == 1 && p->pool[t.off] == '$') {
      /* Nested inline math inside \text{...$x$...} */
      flush_text_buf(p, row, &cur, cls);
      size_t ms = p->pos;
      while (p->pos < p->toks_len && p->toks[p->pos].kind != MTOK_EOF &&
             !(p->toks[p->pos].kind == MTOK_OTHER && p->toks[p->pos].len == 1 &&
               p->pool[p->toks[p->pos].off] == '$') &&
             !(p->toks[p->pos].kind == MTOK_RBRACE && bdepth == 1)) {
        p->pos++;
      }
      size_t me = p->pos;
      if (p->pos < p->toks_len && p->toks[p->pos].kind == MTOK_OTHER &&
          p->toks[p->pos].len == 1 && p->pool[p->toks[p->pos].off] == '$')
        p->pos++;
      /* Temporarily parse sub-slice [ms, me) */
      size_t saved_pos = p->pos;
      size_t saved_len = p->toks_len;
      MathTok saved_end = p->toks[me];
      p->toks[me] = (MathTok){MTOK_EOF, 0, 0, 0};
      p->pos = ms;
      p->toks_len = me + 1;
      ParseEnv inner_env = env;
      inner_env.in_text = false;
      inner_env.display = false;
      uint32_t sub = parse_list(p, STOP_EOF, inner_env, nullptr);
      p->toks[me] = saved_end;
      p->toks_len = saved_len;
      p->pos = saved_pos;
      mp_node_append(p, row, sub);
      continue;
    }
    if (t.kind == MTOK_SPACE) {
      if (mmdoc_buf_reserve(&cur, 1) == 0) {
        cur.data[cur.len++] = ' ';
        cur.data[cur.len] = '\0';
      }
      continue;
    }
    if (t.kind == MTOK_OTHER && t.len == 1 && p->pool[t.off] == '~') {
      if (mmdoc_buf_reserve(&cur, 2) == 0) {
        cur.data[cur.len++] = (char)0xC2;
        cur.data[cur.len++] = (char)0xA0;
        cur.data[cur.len] = '\0';
      }
      continue;
    }
    if (t.kind == MTOK_CMD && t.len == 1 && p->pool[t.off] == '(') {
      /* Nested inline math \(...\) inside \text{...} / \mbox{...} */
      flush_text_buf(p, row, &cur, cls);
      size_t ms = p->pos;
      while (p->pos < p->toks_len && p->toks[p->pos].kind != MTOK_EOF &&
             !(p->toks[p->pos].kind == MTOK_CMD && p->toks[p->pos].len == 1 &&
               p->pool[p->toks[p->pos].off] == ')') &&
             !(p->toks[p->pos].kind == MTOK_RBRACE && bdepth == 1)) {
        p->pos++;
      }
      size_t me = p->pos;
      if (p->pos < p->toks_len && p->toks[p->pos].kind == MTOK_CMD &&
          p->toks[p->pos].len == 1 && p->pool[p->toks[p->pos].off] == ')')
        p->pos++;
      size_t saved_pos = p->pos;
      size_t saved_len = p->toks_len;
      MathTok saved_end = p->toks[me];
      p->toks[me] = (MathTok){MTOK_EOF, 0, 0, 0};
      p->pos = ms;
      p->toks_len = me + 1;
      ParseEnv inner_env = env;
      inner_env.in_text = false;
      inner_env.display = false;
      uint32_t sub = parse_list(p, STOP_EOF, inner_env, nullptr);
      p->toks[me] = saved_end;
      p->toks_len = saved_len;
      p->pos = saved_pos;
      mp_node_append(p, row, sub);
      continue;
    }
    if (t.kind == MTOK_CMD) {
      const char *cn = mp_tok_str(p, t);
      if (t.len == 1 &&
          (cn[0] == '{' || cn[0] == '}' || cn[0] == '%' || cn[0] == '$' ||
           cn[0] == '#' || cn[0] == '&' || cn[0] == '_' || cn[0] == ' ')) {
        if (mmdoc_buf_reserve(&cur, 1) == 0) {
          cur.data[cur.len++] = cn[0];
          cur.data[cur.len] = '\0';
        }
        continue;
      }
      if (t.len == 1 && (cn[0] == ',' || cn[0] == ';' || cn[0] == ':')) {
        if (mmdoc_buf_reserve(&cur, 3) == 0) {
          cur.data[cur.len++] = (char)0xE2;
          cur.data[cur.len++] = (char)0x80;
          cur.data[cur.len++] = (char)0x89;
          cur.data[cur.len] = '\0';
        }
        continue;
      }
      const MathSymEntry *sym = lookup_symbol(cn, t.len);
      if (sym != nullptr && sym->kind != MSYM_SPACE &&
          sym->kind != MSYM_ACCENT) {
        size_t sl = strlen(sym->utf8);
        if (mmdoc_buf_reserve(&cur, sl) == 0) {
          memcpy(cur.data + cur.len, sym->utf8, sl);
          cur.len += sl;
          cur.data[cur.len] = '\0';
        }
        continue;
      }
      /* Ignore styling commands inside text */
      continue;
    }
    if (t.len > 0 && mmdoc_buf_reserve(&cur, t.len) == 0) {
      memcpy(cur.data + cur.len, p->pool + t.off, t.len);
      cur.len += t.len;
      cur.data[cur.len] = '\0';
    }
  }
  flush_text_buf(p, row, &cur, cls);
  mmdoc_buf_free(&cur);

  /* Unwrap single mtext child */
  uint32_t fc = p->nodes[row].first_child;
  if (fc != 0 && p->nodes[fc].next_sibling == 0)
    return fc;
  if (fc == 0)
    return mp_make_leaf(p, MNODE_MTEXT, "", 0, 0);
  return row;
}

/* ---- Environment parser (\begin{...} ... \end{...}) ---- */

typedef struct {
  char align[32]; /* 'l', 'c', 'r' */
  uint8_t
      vline[33]; /* 0=none, 1=solid, 2=dashed (before col i, or after last) */
  size_t ncols;
} ArraySpec;

static void parse_array_spec(const char *spec, ArraySpec *out) {
  memset(out, 0, sizeof(*out));
  for (size_t i = 0; spec[i] != '\0'; i++) {
    char c = spec[i];
    if (c == '|') {
      if (out->ncols <= 32)
        out->vline[out->ncols] = 1;
    } else if (c == ':') {
      if (out->ncols <= 32)
        out->vline[out->ncols] = 2;
    } else if (c == 'l' || c == 'c' || c == 'r') {
      if (out->ncols < 32)
        out->align[out->ncols++] = c;
    }
  }
}

static void skip_optional_row_spacing(MathParser *p) {
  mp_consume_star(p);
  char dim[32];
  mp_read_opt_bracket_str(p, dim, sizeof(dim));
}

static uint32_t parse_environment(MathParser *p, ParseEnv env) {
  char env_name[64];
  size_t elen = mp_read_raw_braced_str(p, env_name, sizeof(env_name));
  if (elen == 0)
    return mp_make_empty_mrow(p);

  /* User-defined environment via \newenvironment */
  const MathEnvDef *udef = mp_find_env(p, env_name, elen);
  if (udef != nullptr && p->expansions < MATH_MAX_EXPANSIONS) {
    /* Read user env args if any, splice begin tokens, parse until \end{env} */
    size_t dummy_s = 0, dummy_l = 0;
    for (uint8_t a = 0; a < udef->nargs; a++)
      mp_read_raw_arg_toks(p, &dummy_s, &dummy_l);
    if (udef->beg_tok_len > 0)
      mp_splice_toks(p, p->mtoks + udef->beg_tok_off, udef->beg_tok_len);
    uint32_t body = parse_list(p, STOP_END_ENV, env, nullptr);
    /* Consume \end{env_name} */
    if (mp_tok_is_cmd(p, mp_peek(p), "end")) {
      p->pos++;
      char end_n[64];
      mp_read_raw_braced_str(p, end_n, sizeof(end_n));
    }
    if (udef->end_tok_len > 0) {
      uint32_t wrap = mp_node_new(p, MNODE_MROW);
      mp_node_append(p, wrap, body);
      mp_splice_toks(p, p->mtoks + udef->end_tok_off, udef->end_tok_len);
      /* Parse just the spliced end tokens */
      uint32_t tail = parse_list(p, STOP_EOF, env, nullptr);
      mp_node_append(p, wrap, tail);
      return wrap;
    }
    return body;
  }

  /* Simple wrapper environments: equation, equation*, displaymath, math */
  if (strcmp(env_name, "equation") == 0 || strcmp(env_name, "equation*") == 0 ||
      strcmp(env_name, "displaymath") == 0 || strcmp(env_name, "math") == 0) {
    ParseEnv inner = env;
    inner.display = strcmp(env_name, "math") != 0;
    uint32_t tag = 0;
    uint32_t body = parse_list(p, STOP_END_ENV, inner, &tag);
    if (mp_tok_is_cmd(p, mp_peek(p), "end")) {
      p->pos++;
      char end_n[64];
      mp_read_raw_braced_str(p, end_n, sizeof(end_n));
    }
    if (tag != 0) {
      uint32_t tbl = mp_node_new(p, MNODE_MTABLE);
      mp_node_append_attr(p, tbl, " class=\"mmdoc-math-tagged\"", 26);
      uint32_t tr = mp_node_new(p, MNODE_MTR);
      uint32_t td1 = mp_node_new(p, MNODE_MTD);
      mp_node_append(p, td1, body);
      uint32_t td2 = mp_node_new(p, MNODE_MTD);
      mp_node_append_attr(p, td2, " class=\"mmdoc-math-tag\"", 23);
      mp_node_append(p, td2, tag);
      mp_node_append(p, tr, td1);
      mp_node_append(p, tr, td2);
      mp_node_append(p, tbl, tr);
      return tbl;
    }
    return body;
  }

  /* Determine fence & alignment mode for table-like environments */
  const char *open_fence = nullptr;
  const char *close_fence = nullptr;
  bool is_cases = false;
  bool cases_text_col2 = false;
  bool is_align = false;
  bool is_eqnarray = false;
  bool is_multline = false;
  bool is_small = false;
  bool is_array = false;
  bool force_display = false;
  char default_align = 'c';
  ArraySpec spec = {};

  if (strcmp(env_name, "matrix") == 0 || strcmp(env_name, "matrix*") == 0) {
  } else if (strcmp(env_name, "pmatrix") == 0 ||
             strcmp(env_name, "pmatrix*") == 0) {
    open_fence = "(";
    close_fence = ")";
  } else if (strcmp(env_name, "bmatrix") == 0 ||
             strcmp(env_name, "bmatrix*") == 0) {
    open_fence = "[";
    close_fence = "]";
  } else if (strcmp(env_name, "Bmatrix") == 0 ||
             strcmp(env_name, "Bmatrix*") == 0) {
    open_fence = "{";
    close_fence = "}";
  } else if (strcmp(env_name, "vmatrix") == 0 ||
             strcmp(env_name, "vmatrix*") == 0) {
    open_fence = "|";
    close_fence = "|";
  } else if (strcmp(env_name, "Vmatrix") == 0 ||
             strcmp(env_name, "Vmatrix*") == 0) {
    open_fence = "\xE2\x80\x96";
    close_fence = "\xE2\x80\x96";
  } else if (strcmp(env_name, "smallmatrix") == 0) {
    is_small = true;
  } else if (strcmp(env_name, "cases") == 0 ||
             strcmp(env_name, "dcases") == 0 ||
             strcmp(env_name, "cases*") == 0 ||
             strcmp(env_name, "dcases*") == 0 ||
             strcmp(env_name, "numcases") == 0 ||
             strcmp(env_name, "subnumcases") == 0) {
    open_fence = "{";
    is_cases = true;
    default_align = 'l';
    if (strcmp(env_name, "dcases") == 0 || strcmp(env_name, "dcases*") == 0)
      force_display = true;
    if (strcmp(env_name, "cases*") == 0 || strcmp(env_name, "dcases*") == 0)
      cases_text_col2 = true;
    if (strcmp(env_name, "numcases") == 0 ||
        strcmp(env_name, "subnumcases") == 0) {
      /* numcases takes a prefix arg {lhs} */
      char dummy[64];
      mp_read_raw_braced_str(p, dummy, sizeof(dummy));
    }
  } else if (strcmp(env_name, "rcases") == 0 ||
             strcmp(env_name, "drcases") == 0) {
    close_fence = "}";
    is_cases = true;
    default_align = 'l';
    if (strcmp(env_name, "drcases") == 0)
      force_display = true;
  } else if (strcmp(env_name, "array") == 0 ||
             strcmp(env_name, "darray") == 0 ||
             strcmp(env_name, "subarray") == 0 ||
             strcmp(env_name, "crampedsubarray") == 0) {
    is_array = true;
    if (strcmp(env_name, "darray") == 0)
      force_display = true;
    /* Optional vertical position [t/b/c] */
    char pos_opt[16];
    mp_read_opt_bracket_str(p, pos_opt, sizeof(pos_opt));
    char colspec[64];
    mp_read_raw_braced_str(p, colspec, sizeof(colspec));
    parse_array_spec(colspec, &spec);
  } else if (strcmp(env_name, "align") == 0 ||
             strcmp(env_name, "align*") == 0 ||
             strcmp(env_name, "aligned") == 0 ||
             strcmp(env_name, "split") == 0 ||
             strcmp(env_name, "flalign") == 0 ||
             strcmp(env_name, "flalign*") == 0 ||
             strcmp(env_name, "alignat") == 0 ||
             strcmp(env_name, "alignat*") == 0 ||
             strcmp(env_name, "alignedat") == 0 ||
             strcmp(env_name, "xalignat") == 0 ||
             strcmp(env_name, "xalignat*") == 0 ||
             strcmp(env_name, "xxalignat") == 0) {
    is_align = true;
    force_display = true;
    if (strstr(env_name, "alignat") != nullptr) {
      /* alignat takes {n} column-pair count */
      char dummy[32];
      mp_read_raw_braced_str(p, dummy, sizeof(dummy));
    }
    if (strcmp(env_name, "aligned") == 0 ||
        strcmp(env_name, "alignedat") == 0) {
      char pos_opt[16];
      mp_read_opt_bracket_str(p, pos_opt, sizeof(pos_opt));
    }
  } else if (strcmp(env_name, "eqnarray") == 0 ||
             strcmp(env_name, "eqnarray*") == 0) {
    is_eqnarray = true;
    force_display = true;
  } else if (strcmp(env_name, "gather") == 0 ||
             strcmp(env_name, "gather*") == 0 ||
             strcmp(env_name, "gathered") == 0) {
    force_display = true;
    if (strcmp(env_name, "gathered") == 0) {
      char pos_opt[16];
      mp_read_opt_bracket_str(p, pos_opt, sizeof(pos_opt));
    }
  } else if (strcmp(env_name, "multline") == 0 ||
             strcmp(env_name, "multline*") == 0) {
    is_multline = true;
    force_display = true;
  } else if (strcmp(env_name, "CD") == 0) {
    force_display = true;
  }

  /* Starred matrix optional alignment [l/c/r] */
  if (elen > 0 && env_name[elen - 1] == '*' &&
      strstr(env_name, "matrix") != nullptr) {
    char opt[16];
    if (mp_read_opt_bracket_str(p, opt, sizeof(opt)) &&
        (opt[0] == 'l' || opt[0] == 'c' || opt[0] == 'r'))
      default_align = opt[0];
  }

  uint32_t tbl = mp_node_new(p, MNODE_MTABLE);
  if (tbl == 0)
    return 0;
  if (force_display)
    p->nodes[tbl].flags |= MNF_DISPLAY_TRUE;
  if (is_cases)
    mp_node_append_attr(p, tbl, " class=\"mmdoc-math-cases\"", 25);
  else if (is_align || is_eqnarray)
    mp_node_append_attr(p, tbl, " class=\"mmdoc-math-align\"", 25);
  else if (is_array)
    mp_node_append_attr(p, tbl, " class=\"mmdoc-math-array\"", 25);

  ParseEnv cell_env = env;
  cell_env.display = force_display;

  uint8_t pending_hline = 0; /* 1=solid, 2=dashed */
  size_t row_count = 0;

  while (p->pos < p->toks_len && !p->oom) {
    MathTok t = mp_peek(p);
    if (t.kind == MTOK_EOF)
      break;
    if (mp_tok_is_cmd(p, t, "end")) {
      p->pos++;
      char end_n[64];
      mp_read_raw_braced_str(p, end_n, sizeof(end_n));
      break;
    }
    if (mp_tok_is_cmd(p, t, "hline")) {
      p->pos++;
      pending_hline = 1;
      continue;
    }
    if (mp_tok_is_cmd(p, t, "hdashline")) {
      p->pos++;
      pending_hline = 2;
      continue;
    }

    uint32_t tr = mp_node_new(p, MNODE_MTR);
    if (tr == 0)
      break;
    if (pending_hline == 1)
      mp_node_append_attr(p, tr, " class=\"mmdoc-row-hline-top\"", 28);
    else if (pending_hline == 2)
      mp_node_append_attr(p, tr, " class=\"mmdoc-row-hdash-top\"", 28);
    pending_hline = 0;

    uint32_t row_tag = 0;
    size_t col = 0;
    bool row_has_content = false;

    for (;;) {
      MathTok ct = mp_peek(p);
      if (ct.kind == MTOK_EOF || mp_tok_is_cmd(p, ct, "end"))
        break;
      if (mp_tok_is_cmd(p, ct, "\\") || mp_tok_is_cmd(p, ct, "cr")) {
        p->pos++;
        skip_optional_row_spacing(p);
        break;
      }

      /* Handle \multicolumn{span}{spec}{content} */
      int colspan = 1;
      char mc_align = 0;
      uint32_t cell_content = 0;
      if (mp_tok_is_cmd(p, ct, "multicolumn")) {
        p->pos++;
        char span_s[16], spec_s[32];
        mp_read_raw_braced_str(p, span_s, sizeof(span_s));
        mp_read_raw_braced_str(p, spec_s, sizeof(spec_s));
        int sv = atoi(span_s);
        if (sv >= 1 && sv <= 32)
          colspan = sv;
        for (size_t k = 0; spec_s[k]; k++) {
          if (spec_s[k] == 'l' || spec_s[k] == 'c' || spec_s[k] == 'r') {
            mc_align = spec_s[k];
            break;
          }
        }
        cell_content = parse_arg(p, cell_env);
        row_has_content = true;
      } else if (cases_text_col2 && col == 1) {
        /* Read until \\ or \end as text */
        MmdocBuf tb;
        mmdoc_buf_init(&tb, 32);
        while (p->pos < p->toks_len && p->toks[p->pos].kind != MTOK_EOF) {
          MathTok tt = p->toks[p->pos];
          if (tt.kind == MTOK_AMP || mp_tok_is_cmd(p, tt, "\\") ||
              mp_tok_is_cmd(p, tt, "cr") || mp_tok_is_cmd(p, tt, "end"))
            break;
          p->pos++;
          const char *ts = mp_tok_str(p, tt);
          if (tt.kind == MTOK_SPACE) {
            if (mmdoc_buf_reserve(&tb, 1) == 0) {
              tb.data[tb.len++] = ' ';
              tb.data[tb.len] = '\0';
            }
          } else if (tt.len > 0 && mmdoc_buf_reserve(&tb, tt.len) == 0) {
            memcpy(tb.data + tb.len, ts, tt.len);
            tb.len += tt.len;
            tb.data[tb.len] = '\0';
          }
        }
        cell_content =
            mp_make_leaf(p, MNODE_MTEXT, tb.data ? tb.data : "", tb.len, 0);
        mmdoc_buf_free(&tb);
        row_has_content = true;
      } else {
        cell_content = parse_list(p, STOP_CELL, cell_env, &row_tag);
        row_has_content = true;
      }

      uint32_t td = mp_node_new(p, MNODE_MTD);
      if (td == 0)
        break;
      char ca = default_align;
      if (mc_align != 0)
        ca = mc_align;
      else if (is_array && col < spec.ncols)
        ca = spec.align[col];
      else if (is_align)
        ca = (col % 2 == 0) ? 'r' : 'l';
      else if (is_eqnarray)
        ca = (col == 0) ? 'r' : (col == 1 ? 'c' : 'l');
      else if (is_multline)
        ca = (row_count == 0) ? 'l' : 'c';

      if (ca == 'l')
        mp_node_append_attr(p, td, " style=\"text-align:left\"", 24);
      else if (ca == 'r')
        mp_node_append_attr(p, td, " style=\"text-align:right\"", 25);

      if (is_array && col < 32) {
        if (spec.vline[col] == 1)
          mp_node_append_attr(p, td, " class=\"mmdoc-col-vl\"", 21);
        else if (spec.vline[col] == 2)
          mp_node_append_attr(p, td, " class=\"mmdoc-col-vld\"", 22);
        if (col + 1 == spec.ncols && spec.vline[spec.ncols] == 1)
          mp_node_append_attr(p, td, " data-vr=\"1\"", 12);
      }

      if (colspan > 1) {
        char cs[24];
        int n = snprintf(cs, sizeof(cs), " columnspan=\"%d\"", colspan);
        if (n > 0)
          mp_node_append_attr(p, td, cs, (size_t)n);
      }

      mp_node_append(p, td, cell_content);
      mp_node_append(p, tr, td);
      col += (size_t)colspan;

      MathTok sep = mp_peek(p);
      if (sep.kind == MTOK_AMP) {
        p->pos++;
        /* Check if followed immediately by \\ or \end (trailing empty cell) */
        MathTok after = mp_peek(p);
        if (mp_tok_is_cmd(p, after, "\\") || mp_tok_is_cmd(p, after, "cr") ||
            mp_tok_is_cmd(p, after, "end") || after.kind == MTOK_EOF) {
          uint32_t empty_td = mp_node_new(p, MNODE_MTD);
          mp_node_append(p, tr, empty_td);
          if (mp_tok_is_cmd(p, after, "\\") || mp_tok_is_cmd(p, after, "cr")) {
            p->pos++;
            skip_optional_row_spacing(p);
          }
          break;
        }
        continue;
      }
      if (mp_tok_is_cmd(p, sep, "\\") || mp_tok_is_cmd(p, sep, "cr")) {
        p->pos++;
        skip_optional_row_spacing(p);
        break;
      }
      break;
    }

    if (row_tag != 0) {
      uint32_t td_tag = mp_node_new(p, MNODE_MTD);
      mp_node_append_attr(p, td_tag, " class=\"mmdoc-math-tag\"", 23);
      mp_node_append(p, td_tag, row_tag);
      mp_node_append(p, tr, td_tag);
    }

    if (row_has_content || p->nodes[tr].first_child != 0) {
      mp_node_append(p, tbl, tr);
      row_count++;
    }
  }

  /* Trailing \hline after last row */
  if (pending_hline != 0 && p->nodes[tbl].last_child != 0) {
    uint32_t last_tr = p->nodes[tbl].last_child;
    if (pending_hline == 1)
      mp_node_append_attr(p, last_tr, " class=\"mmdoc-row-hline-bot\"", 28);
    else
      mp_node_append_attr(p, last_tr, " class=\"mmdoc-row-hdash-bot\"", 28);
  }

  uint32_t res = tbl;
  if (is_small) {
    uint32_t st = mp_node_new(p, MNODE_MSTYLE);
    if (st != 0) {
      p->nodes[st].flags |= MNF_HAS_SCRIPTLEVEL;
      p->nodes[st].scriptlevel = 1;
      mp_node_append(p, st, res);
      res = st;
    }
  }
  if (open_fence != nullptr || close_fence != nullptr) {
    uint32_t wrap = mp_node_new(p, MNODE_MROW);
    if (wrap != 0) {
      p->nodes[wrap].flags |= MNF_KEEP_MROW;
      if (open_fence != nullptr) {
        uint32_t lo =
            mp_make_leaf(p, MNODE_MO, open_fence, strlen(open_fence),
                         MNF_FENCE | MNF_STRETCHY_TRUE | MNF_SYMMETRIC);
        mp_node_append(p, wrap, lo);
      }
      mp_node_append(p, wrap, res);
      if (close_fence != nullptr) {
        uint32_t ro =
            mp_make_leaf(p, MNODE_MO, close_fence, strlen(close_fence),
                         MNF_FENCE | MNF_STRETCHY_TRUE | MNF_SYMMETRIC);
        mp_node_append(p, wrap, ro);
      }
      res = wrap;
    }
  }
  return res;
}

/* ---- Primary atom parser ---- */

static uint32_t parse_atom(MathParser *p, ParseEnv env, uint32_t *out_tag,
                           bool prev_is_prefix_trigger) {
  if (p->oom || p->depth >= MATH_MAX_DEPTH)
    return 0;
  MathTok t = mp_peek(p);
  if (t.kind == MTOK_EOF)
    return 0;

  if (t.kind == MTOK_LBRACE) {
    p->pos++;
    p->depth++;
    uint32_t inner = parse_list(p, STOP_RBRACE, env, out_tag);
    p->depth--;
    if (mp_peek(p).kind == MTOK_RBRACE)
      p->pos++;
    return inner;
  }

  if (t.kind == MTOK_NUM) {
    p->pos++;
    uint32_t id = mp_make_leaf(p, MNODE_MN, mp_tok_str(p, t), t.len, 0);
    if (env.variant != MV_DEFAULT)
      apply_variant_to_text(p, id, env.variant);
    return id;
  }

  if (t.kind == MTOK_LETTER) {
    p->pos++;
    uint32_t id = mp_make_leaf(p, MNODE_MI, mp_tok_str(p, t), t.len, 0);
    if (env.variant != MV_DEFAULT)
      apply_variant_to_text(p, id, env.variant);
    return id;
  }

  if (t.kind == MTOK_OTHER) {
    p->pos++;
    const char *s = mp_tok_str(p, t);
    char c = s[0];
    if (c == '-') {
      uint32_t fl =
          prev_is_prefix_trigger ? MNF_FORM_PREFIX : MNF_IS_PREFIX_TRIGGER;
      return mp_make_leaf(p, MNODE_MO, "\xE2\x88\x92", 3, fl);
    }
    if (c == '+') {
      uint32_t fl =
          prev_is_prefix_trigger ? MNF_FORM_PREFIX : MNF_IS_PREFIX_TRIGGER;
      return mp_make_leaf(p, MNODE_MO, "+", 1, fl);
    }
    if (c == '~') {
      uint32_t sp = mp_node_new(p, MNODE_MSPACE);
      if (sp != 0)
        mp_node_append_attr(p, sp, " width=\"0.25em\"", 15);
      return sp;
    }
    if (c == '*')
      return mp_make_leaf(p, MNODE_MO, "\xE2\x88\x97", 3,
                          MNF_IS_PREFIX_TRIGGER);
    uint32_t fl = 0;
    if (c == '(' || c == '[' || c == ',' || c == ';' || c == ':' || c == '=' ||
        c == '<' || c == '>' || c == '/')
      fl |= MNF_IS_PREFIX_TRIGGER;
    if (c == '(' || c == ')' || c == '[' || c == ']' || c == '|')
      fl |= MNF_FENCE | MNF_STRETCHY_FALSE;
    return mp_make_leaf(p, MNODE_MO, s, t.len, fl);
  }

  if (t.kind != MTOK_CMD)
    return 0;

  /* Consume command token */
  p->pos++;
  const char *cn = mp_tok_str(p, t);
  size_t clen = t.len;

  /* 1. User-defined macro expansion */
  const MathMacro *mac = mp_find_macro(p, cn, clen);
  if (mac != nullptr) {
    if (expand_macro(p, mac)) {
      p->depth++;
      uint32_t res = parse_atom(p, env, out_tag, prev_is_prefix_trigger);
      p->depth--;
      return res;
    }
    return 0;
  }

  /* 2. Grouping commands \bgroup / \begingroup */
  if ((clen == 6 && memcmp(cn, "bgroup", 6) == 0) ||
      (clen == 10 && memcmp(cn, "begingroup", 10) == 0)) {
    p->depth++;
    uint32_t inner = parse_list(p, STOP_RBRACE, env, out_tag);
    p->depth--;
    MathTok nt = mp_peek(p);
    if (nt.kind == MTOK_RBRACE || mp_tok_is_cmd(p, nt, "egroup") ||
        mp_tok_is_cmd(p, nt, "endgroup"))
      p->pos++;
    return inner;
  }

  /* 3. Macro definitions (produce empty node, define in scope) */
  if ((clen == 10 && memcmp(cn, "newcommand", 10) == 0) ||
      (clen == 12 && memcmp(cn, "renewcommand", 12) == 0) ||
      (clen == 14 && memcmp(cn, "providecommand", 14) == 0)) {
    parse_newcommand(p);
    return 0;
  }
  if ((clen == 3 && memcmp(cn, "def", 3) == 0) ||
      (clen == 4 && memcmp(cn, "gdef", 4) == 0) ||
      (clen == 4 && memcmp(cn, "edef", 4) == 0)) {
    parse_def(p);
    return 0;
  }
  if (clen == 3 && memcmp(cn, "let", 3) == 0) {
    parse_let(p);
    return 0;
  }
  if (clen == 19 && memcmp(cn, "DeclareMathOperator", 19) == 0) {
    parse_declare_math_operator(p);
    return 0;
  }
  if ((clen == 14 && memcmp(cn, "newenvironment", 14) == 0) ||
      (clen == 16 && memcmp(cn, "renewenvironment", 16) == 0)) {
    parse_newenvironment(p);
    return 0;
  }

  /* 4. Environments \begin{...} */
  if (clen == 5 && memcmp(cn, "begin", 5) == 0) {
    p->depth++;
    uint32_t res = parse_environment(p, env);
    p->depth--;
    return res;
  }

  /* 5. \left ... \middle ... \right */
  if (clen == 4 && memcmp(cn, "left", 4) == 0) {
    uint32_t ld = parse_delim(p, true, nullptr);
    p->depth++;
    uint32_t body = parse_list(p, STOP_RIGHT, env, out_tag);
    p->depth--;
    uint32_t rd = 0;
    if (mp_tok_is_cmd(p, mp_peek(p), "right")) {
      p->pos++;
      rd = parse_delim(p, true, nullptr);
    }
    uint32_t wrap = mp_node_new(p, MNODE_MROW);
    if (wrap == 0)
      return 0;
    p->nodes[wrap].flags |= MNF_KEEP_MROW;
    if (ld != 0)
      mp_node_append(p, wrap, ld);
    if (body != 0)
      mp_node_append(p, wrap, body);
    if (rd != 0)
      mp_node_append(p, wrap, rd);
    return wrap;
  }
  if (clen == 6 && memcmp(cn, "middle", 6) == 0)
    return parse_delim(p, true, nullptr);

  /* 6. Sized delimiters \big/\Big/\bigg/\Bigg (+ l/r/m variants) */
  if ((clen >= 3 && clen <= 5) &&
      (memcmp(cn, "big", 3) == 0 || memcmp(cn, "Big", 3) == 0)) {
    const char *sz = nullptr;
    if (clen == 3 ||
        (clen == 4 && (cn[3] == 'l' || cn[3] == 'r' || cn[3] == 'm'))) {
      sz = (cn[0] == 'b') ? "1.2em" : "1.8em";
    } else if ((clen == 4 && cn[3] == 'g') ||
               (clen == 5 && cn[3] == 'g' &&
                (cn[4] == 'l' || cn[4] == 'r' || cn[4] == 'm'))) {
      sz = (cn[0] == 'b') ? "2.4em" : "3em";
    }
    if (sz != nullptr)
      return parse_delim(p, true, sz);
  }

  /* 7. Fractions: \frac, \dfrac, \tfrac, \cfrac */
  if ((clen == 4 && memcmp(cn, "frac", 4) == 0) ||
      (clen == 5 &&
       (memcmp(cn, "dfrac", 5) == 0 || memcmp(cn, "tfrac", 5) == 0 ||
        memcmp(cn, "cfrac", 5) == 0))) {
    bool is_d = (clen == 5 && (cn[0] == 'd' || cn[0] == 'c'));
    bool is_t = (clen == 5 && cn[0] == 't');
    if (clen == 5 && cn[0] == 'c') {
      char align_opt[16];
      mp_read_opt_bracket_str(p, align_opt, sizeof(align_opt));
    }
    p->depth++;
    ParseEnv sub_env = env;
    if (is_d)
      sub_env.display = true;
    else if (is_t)
      sub_env.display = false;
    uint32_t num = mp_wrap_mrow_if_null(p, parse_arg(p, sub_env));
    uint32_t den = mp_wrap_mrow_if_null(p, parse_arg(p, sub_env));
    p->depth--;
    uint32_t fr = mp_node_new(p, MNODE_MFRAC);
    if (fr == 0)
      return 0;
    mp_node_append(p, fr, num);
    mp_node_append(p, fr, den);
    if (is_d || is_t) {
      uint32_t st = mp_node_new(p, MNODE_MSTYLE);
      if (st != 0) {
        p->nodes[st].flags |= is_d ? MNF_DISPLAY_TRUE : MNF_DISPLAY_FALSE;
        mp_node_append(p, st, fr);
        return st;
      }
    }
    return fr;
  }

  /* 8. Binomials: \binom, \dbinom, \tbinom */
  if ((clen == 5 && memcmp(cn, "binom", 5) == 0) ||
      (clen == 6 &&
       (memcmp(cn, "dbinom", 6) == 0 || memcmp(cn, "tbinom", 6) == 0))) {
    bool is_d = (clen == 6 && cn[0] == 'd');
    bool is_t = (clen == 6 && cn[0] == 't');
    p->depth++;
    uint32_t num = mp_wrap_mrow_if_null(p, parse_arg(p, env));
    uint32_t den = mp_wrap_mrow_if_null(p, parse_arg(p, env));
    p->depth--;
    uint32_t fr = mp_node_new(p, MNODE_MFRAC);
    if (fr == 0)
      return 0;
    p->nodes[fr].flags |= MNF_LINETHICK_ZERO;
    mp_node_append(p, fr, num);
    mp_node_append(p, fr, den);
    uint32_t wrap = mp_node_new(p, MNODE_MROW);
    p->nodes[wrap].flags |= MNF_KEEP_MROW;
    mp_node_append(p, wrap,
                   mp_make_leaf(p, MNODE_MO, "(", 1,
                                MNF_FENCE | MNF_STRETCHY_TRUE | MNF_SYMMETRIC));
    mp_node_append(p, wrap, fr);
    mp_node_append(p, wrap,
                   mp_make_leaf(p, MNODE_MO, ")", 1,
                                MNF_FENCE | MNF_STRETCHY_TRUE | MNF_SYMMETRIC));
    if (is_d || is_t) {
      uint32_t st = mp_node_new(p, MNODE_MSTYLE);
      p->nodes[st].flags |= is_d ? MNF_DISPLAY_TRUE : MNF_DISPLAY_FALSE;
      mp_node_append(p, st, wrap);
      return st;
    }
    return wrap;
  }

  /* 9. \genfrac{left}{right}{thick}{style}{num}{den} */
  if (clen == 7 && memcmp(cn, "genfrac", 7) == 0) {
    char ld[16], rd[16], thick[32], style_s[16];
    mp_read_raw_braced_str(p, ld, sizeof(ld));
    mp_read_raw_braced_str(p, rd, sizeof(rd));
    mp_read_raw_braced_str(p, thick, sizeof(thick));
    mp_read_raw_braced_str(p, style_s, sizeof(style_s));
    p->depth++;
    uint32_t num = mp_wrap_mrow_if_null(p, parse_arg(p, env));
    uint32_t den = mp_wrap_mrow_if_null(p, parse_arg(p, env));
    p->depth--;
    uint32_t fr = mp_node_new(p, MNODE_MFRAC);
    if (fr == 0)
      return 0;
    if (thick[0] != '\0') {
      char dclean[32];
      if (sanitize_tex_dim(thick, strlen(thick), dclean)) {
        if (strcmp(dclean, "0em") == 0 || strcmp(dclean, "0pt") == 0 ||
            strcmp(dclean, "0px") == 0) {
          p->nodes[fr].flags |= MNF_LINETHICK_ZERO;
        } else {
          char a[64];
          int n = snprintf(a, sizeof(a), " linethickness=\"%s\"", dclean);
          if (n > 0)
            mp_node_append_attr(p, fr, a, (size_t)n);
        }
      }
    }
    mp_node_append(p, fr, num);
    mp_node_append(p, fr, den);
    uint32_t res = fr;
    if (ld[0] != '\0' || rd[0] != '\0') {
      uint32_t wrap = mp_node_new(p, MNODE_MROW);
      p->nodes[wrap].flags |= MNF_KEEP_MROW;
      if (ld[0] != '\0' && strcmp(ld, ".") != 0) {
        const char *g = ld;
        if (ld[0] == '\\') {
          const MathSymEntry *s = lookup_symbol(ld + 1, strlen(ld + 1));
          if (s)
            g = s->utf8;
        }
        mp_node_append(
            p, wrap,
            mp_make_leaf(p, MNODE_MO, g, strlen(g),
                         MNF_FENCE | MNF_STRETCHY_TRUE | MNF_SYMMETRIC));
      }
      mp_node_append(p, wrap, fr);
      if (rd[0] != '\0' && strcmp(rd, ".") != 0) {
        const char *g = rd;
        if (rd[0] == '\\') {
          const MathSymEntry *s = lookup_symbol(rd + 1, strlen(rd + 1));
          if (s)
            g = s->utf8;
        }
        mp_node_append(
            p, wrap,
            mp_make_leaf(p, MNODE_MO, g, strlen(g),
                         MNF_FENCE | MNF_STRETCHY_TRUE | MNF_SYMMETRIC));
      }
      res = wrap;
    }
    if (style_s[0] == '0' || style_s[0] == '1') {
      uint32_t st = mp_node_new(p, MNODE_MSTYLE);
      p->nodes[st].flags |=
          style_s[0] == '0' ? MNF_DISPLAY_TRUE : MNF_DISPLAY_FALSE;
      mp_node_append(p, st, res);
      res = st;
    }
    return res;
  }

  /* 10. Roots: \sqrt[n]{x} and \root n \of x */
  if (clen == 4 && memcmp(cn, "sqrt", 4) == 0) {
    bool has_idx = false;
    p->depth++;
    uint32_t idx = parse_opt_arg(p, env, &has_idx);
    uint32_t rad = mp_wrap_mrow_if_null(p, parse_arg(p, env));
    p->depth--;
    if (has_idx) {
      uint32_t mr = mp_node_new(p, MNODE_MROOT);
      mp_node_append(p, mr, rad);
      mp_node_append(p, mr, mp_wrap_mrow_if_null(p, idx));
      return mr;
    }
    uint32_t ms = mp_node_new(p, MNODE_MSQRT);
    mp_node_append(p, ms, rad);
    return ms;
  }
  if (clen == 4 && memcmp(cn, "root", 4) == 0) {
    /* \root n \of x */
    uint32_t idx_row = mp_node_new(p, MNODE_MROW);
    p->depth++;
    while (p->pos < p->toks_len && mp_peek(p).kind != MTOK_EOF &&
           !mp_tok_is_cmd(p, mp_peek(p), "of")) {
      uint32_t a = parse_atom(p, env, out_tag, false);
      if (a != 0)
        mp_node_append(p, idx_row, a);
      else
        break;
    }
    if (mp_tok_is_cmd(p, mp_peek(p), "of"))
      p->pos++;
    uint32_t rad = mp_wrap_mrow_if_null(p, parse_arg(p, env));
    p->depth--;
    uint32_t mr = mp_node_new(p, MNODE_MROOT);
    mp_node_append(p, mr, rad);
    mp_node_append(p, mr, idx_row);
    return mr;
  }

  /* 11. \overset, \underset, \stackrel, \stackbin, \overunderset, \buildrel */
  if ((clen == 7 && memcmp(cn, "overset", 7) == 0) ||
      (clen == 8 &&
       (memcmp(cn, "stackrel", 8) == 0 || memcmp(cn, "stackbin", 8) == 0))) {
    p->depth++;
    uint32_t over = mp_wrap_mrow_if_null(p, parse_arg(p, env));
    uint32_t base = mp_wrap_mrow_if_null(p, parse_arg(p, env));
    p->depth--;
    uint32_t mo = mp_node_new(p, MNODE_MOVER);
    mp_node_append(p, mo, base);
    mp_node_append(p, mo, over);
    return mo;
  }
  if (clen == 8 && memcmp(cn, "underset", 8) == 0) {
    p->depth++;
    uint32_t under = mp_wrap_mrow_if_null(p, parse_arg(p, env));
    uint32_t base = mp_wrap_mrow_if_null(p, parse_arg(p, env));
    p->depth--;
    uint32_t mu = mp_node_new(p, MNODE_MUNDER);
    mp_node_append(p, mu, base);
    mp_node_append(p, mu, under);
    return mu;
  }
  if (clen == 12 && memcmp(cn, "overunderset", 12) == 0) {
    p->depth++;
    uint32_t over = mp_wrap_mrow_if_null(p, parse_arg(p, env));
    uint32_t under = mp_wrap_mrow_if_null(p, parse_arg(p, env));
    uint32_t base = mp_wrap_mrow_if_null(p, parse_arg(p, env));
    p->depth--;
    uint32_t muo = mp_node_new(p, MNODE_MUNDEROVER);
    mp_node_append(p, muo, base);
    mp_node_append(p, muo, under);
    mp_node_append(p, muo, over);
    return muo;
  }
  if (clen == 8 && memcmp(cn, "buildrel", 8) == 0) {
    uint32_t over_row = mp_node_new(p, MNODE_MROW);
    p->depth++;
    while (p->pos < p->toks_len && mp_peek(p).kind != MTOK_EOF &&
           !mp_tok_is_cmd(p, mp_peek(p), "over")) {
      uint32_t a = parse_atom(p, env, out_tag, false);
      if (a != 0)
        mp_node_append(p, over_row, a);
      else
        break;
    }
    if (mp_tok_is_cmd(p, mp_peek(p), "over"))
      p->pos++;
    uint32_t base = mp_wrap_mrow_if_null(p, parse_arg(p, env));
    p->depth--;
    uint32_t mo = mp_node_new(p, MNODE_MOVER);
    mp_node_append(p, mo, base);
    mp_node_append(p, mo, over_row);
    return mo;
  }

  /* 12. Plain-TeX braced tables: \substack, \matrix, \pmatrix, \array, \cases,
   * \eqalign, \eqalignno, \leqalignno, \displaylines */
  if ((clen == 8 &&
       (memcmp(cn, "substack", 8) == 0 || memcmp(cn, "eqalign", 7) == 0)) ||
      (clen == 7 &&
       (memcmp(cn, "eqalign", 7) == 0 || memcmp(cn, "pmatrix", 7) == 0)) ||
      (clen == 6 && memcmp(cn, "matrix", 6) == 0) ||
      (clen == 5 &&
       (memcmp(cn, "cases", 5) == 0 || memcmp(cn, "array", 5) == 0)) ||
      (clen == 9 && memcmp(cn, "eqalignno", 9) == 0) ||
      (clen == 10 && memcmp(cn, "leqalignno", 10) == 0) ||
      (clen == 12 && memcmp(cn, "displaylines", 12) == 0)) {
    bool is_sub = (clen == 8 && memcmp(cn, "substack", 8) == 0);
    bool is_pmat = (clen == 7 && memcmp(cn, "pmatrix", 7) == 0);
    bool is_cas = (clen == 5 && memcmp(cn, "cases", 5) == 0);
    bool is_eq = (clen >= 7 && memcmp(cn, "eqalign", 7) == 0) ||
                 (clen == 10 && memcmp(cn, "leqalignno", 10) == 0);
    bool is_disp = (clen == 12 && memcmp(cn, "displaylines", 12) == 0);
    if (mp_peek(p).kind == MTOK_LBRACE)
      p->pos++;
    uint32_t tbl = mp_node_new(p, MNODE_MTABLE);
    if (is_sub)
      mp_node_append_attr(p, tbl, " class=\"mmdoc-math-substack\"", 28);
    else if (is_cas)
      mp_node_append_attr(p, tbl, " class=\"mmdoc-math-cases\"", 25);
    else if (is_eq)
      mp_node_append_attr(p, tbl, " class=\"mmdoc-math-align\"", 25);
    if (is_eq || is_disp)
      p->nodes[tbl].flags |= MNF_DISPLAY_TRUE;
    p->depth++;
    while (p->pos < p->toks_len && mp_peek(p).kind != MTOK_EOF &&
           mp_peek(p).kind != MTOK_RBRACE) {
      uint32_t tr = mp_node_new(p, MNODE_MTR);
      size_t col = 0;
      for (;;) {
        MathTok ct = mp_peek(p);
        if (ct.kind == MTOK_EOF || ct.kind == MTOK_RBRACE ||
            mp_tok_is_cmd(p, ct, "\\") || mp_tok_is_cmd(p, ct, "cr"))
          break;
        uint32_t cell = parse_list(p, STOP_CELL, env, nullptr);
        uint32_t td = mp_node_new(p, MNODE_MTD);
        if (is_cas)
          mp_node_append_attr(p, td, " style=\"text-align:left\"", 24);
        else if (is_eq)
          mp_node_append_attr(p, td,
                              (col % 2 == 0) ? " style=\"text-align:right\""
                                             : " style=\"text-align:left\"",
                              (col % 2 == 0) ? 25 : 24);
        mp_node_append(p, td, cell);
        mp_node_append(p, tr, td);
        col++;
        if (mp_peek(p).kind == MTOK_AMP) {
          p->pos++;
          continue;
        }
        break;
      }
      if (p->nodes[tr].first_child != 0)
        mp_node_append(p, tbl, tr);
      if (mp_tok_is_cmd(p, mp_peek(p), "\\") ||
          mp_tok_is_cmd(p, mp_peek(p), "cr")) {
        p->pos++;
        skip_optional_row_spacing(p);
      } else {
        break;
      }
    }
    p->depth--;
    if (mp_peek(p).kind == MTOK_RBRACE)
      p->pos++;
    if (is_pmat || is_cas) {
      uint32_t wrap = mp_node_new(p, MNODE_MROW);
      p->nodes[wrap].flags |= MNF_KEEP_MROW;
      mp_node_append(
          p, wrap,
          mp_make_leaf(p, MNODE_MO, is_pmat ? "(" : "{", 1,
                       MNF_FENCE | MNF_STRETCHY_TRUE | MNF_SYMMETRIC));
      mp_node_append(p, wrap, tbl);
      if (is_pmat)
        mp_node_append(
            p, wrap,
            mp_make_leaf(p, MNODE_MO, ")", 1,
                         MNF_FENCE | MNF_STRETCHY_TRUE | MNF_SYMMETRIC));
      return wrap;
    }
    return tbl;
  }

  /* 13. \sideset{left}{right}{op} and \prescript{sup}{sub}{base} */
  if (clen == 7 && memcmp(cn, "sideset", 7) == 0) {
    p->depth++;
    uint32_t left = parse_arg(p, env);
    uint32_t right = parse_arg(p, env);
    uint32_t base = mp_wrap_mrow_if_null(p, parse_arg(p, env));
    p->depth--;
    uint32_t wrap = mp_node_new(p, MNODE_MROW);
    if (left != 0) {
      /* Match base height with an invisible zero-width phantom strut */
      uint32_t ph = mp_node_new(p, MNODE_MPHANTOM);
      uint32_t pad = mp_node_new(p, MNODE_MPADDED);
      mp_node_append_attr(p, pad, " width=\"0\"", 10);
      mp_node_append(p, ph, mp_make_leaf(p, MNODE_MO, "|", 1, 0));
      mp_node_append(p, pad, ph);
      mp_node_append(p, wrap, pad);
      mp_node_append(p, wrap, left);
    }
    mp_node_append(p, wrap, base);
    if (right != 0)
      mp_node_append(p, wrap, right);
    return wrap;
  }
  if (clen == 9 && memcmp(cn, "prescript", 9) == 0) {
    p->depth++;
    uint32_t psup = mp_wrap_mrow_if_null(p, parse_arg(p, env));
    uint32_t psub = mp_wrap_mrow_if_null(p, parse_arg(p, env));
    uint32_t base = mp_wrap_mrow_if_null(p, parse_arg(p, env));
    p->depth--;
    uint32_t ms = mp_node_new(p, MNODE_MMULTISCRIPTS);
    mp_node_append(p, ms, base);
    mp_node_append(p, ms, mp_node_new(p, MNODE_MPRESCRIPTS));
    mp_node_append(p, ms, psub);
    mp_node_append(p, ms, psup);
    return ms;
  }

  /* 14. Over/under stretchy bars, braces, arrows */
  {
    const char *glyph = nullptr;
    bool is_under = false;
    uint32_t extra_flags = 0;
    if (clen == 8 && memcmp(cn, "overline", 8) == 0)
      glyph = "\xC2\xAF";
    else if (clen == 9 && memcmp(cn, "underline", 9) == 0) {
      glyph = "_";
      is_under = true;
    } else if (clen == 9 && memcmp(cn, "overbrace", 9) == 0) {
      glyph = "\xE2\x8F\x9E";
      extra_flags = MNF_OVER_BRACE;
    } else if (clen == 10 && memcmp(cn, "underbrace", 10) == 0) {
      glyph = "\xE2\x8F\x9F";
      is_under = true;
      extra_flags = MNF_UNDER_BRACE;
    } else if (clen == 11 && memcmp(cn, "overbracket", 11) == 0) {
      glyph = "\xE2\x8E\xB4";
      extra_flags = MNF_OVER_BRACE;
    } else if (clen == 12 && memcmp(cn, "underbracket", 12) == 0) {
      glyph = "\xE2\x8E\xB5";
      is_under = true;
      extra_flags = MNF_UNDER_BRACE;
    } else if (clen == 9 && memcmp(cn, "overparen", 9) == 0) {
      glyph = "\xE2\x8F\x9C";
      extra_flags = MNF_OVER_BRACE;
    } else if (clen == 10 && memcmp(cn, "underparen", 10) == 0) {
      glyph = "\xE2\x8F\x9D";
      is_under = true;
      extra_flags = MNF_UNDER_BRACE;
    } else if (clen == 14 && memcmp(cn, "overrightarrow", 14) == 0) {
      glyph = "\xE2\x86\x92";
    } else if (clen == 13 && memcmp(cn, "overleftarrow", 13) == 0) {
      glyph = "\xE2\x86\x90";
    } else if (clen == 18 && memcmp(cn, "overleftrightarrow", 18) == 0) {
      glyph = "\xE2\x86\x94";
    } else if (clen == 15 && memcmp(cn, "underrightarrow", 15) == 0) {
      glyph = "\xE2\x86\x92";
      is_under = true;
    } else if (clen == 14 && memcmp(cn, "underleftarrow", 14) == 0) {
      glyph = "\xE2\x86\x90";
      is_under = true;
    } else if (clen == 19 && memcmp(cn, "underleftrightarrow", 19) == 0) {
      glyph = "\xE2\x86\x94";
      is_under = true;
    }
    if (glyph != nullptr) {
      p->depth++;
      uint32_t body = mp_wrap_mrow_if_null(p, parse_arg(p, env));
      p->depth--;
      uint32_t node = mp_node_new(p, is_under ? MNODE_MUNDER : MNODE_MOVER);
      p->nodes[node].flags |= MNF_ACCENT | extra_flags;
      mp_node_append(p, node, body);
      mp_node_append(
          p, node,
          mp_make_leaf(p, MNODE_MO, glyph, strlen(glyph), MNF_STRETCHY_TRUE));
      return node;
    }
  }

  /* 15. Extensible arrows \xrightarrow[sub]{sup}, \xleftarrow, etc. */
  if (clen >= 6 && cn[0] == 'x') {
    const char *arrow = nullptr;
    if (clen == 11 && memcmp(cn, "xrightarrow", 11) == 0)
      arrow = "\xE2\x86\x92";
    else if (clen == 10 && memcmp(cn, "xleftarrow", 10) == 0)
      arrow = "\xE2\x86\x90";
    else if (clen == 15 && memcmp(cn, "xleftrightarrow", 15) == 0)
      arrow = "\xE2\x86\x94";
    else if (clen == 11 && memcmp(cn, "xRightarrow", 11) == 0)
      arrow = "\xE2\x87\x92";
    else if (clen == 10 && memcmp(cn, "xLeftarrow", 10) == 0)
      arrow = "\xE2\x87\x90";
    else if (clen == 15 && memcmp(cn, "xLeftrightarrow", 15) == 0)
      arrow = "\xE2\x87\x94";
    else if (clen == 15 && memcmp(cn, "xhookrightarrow", 15) == 0)
      arrow = "\xE2\x86\xAA";
    else if (clen == 14 && memcmp(cn, "xhookleftarrow", 14) == 0)
      arrow = "\xE2\x86\xA9";
    else if (clen == 7 && memcmp(cn, "xmapsto", 7) == 0)
      arrow = "\xE2\x86\xA6";
    else if (clen == 10 && memcmp(cn, "xlongequal", 10) == 0)
      arrow = "=";
    else if (clen == 16 && memcmp(cn, "xrightleftharpoons", 16) == 0)
      arrow = "\xE2\x87\x8C";
    else if (clen == 16 && memcmp(cn, "xleftrightharpoons", 16) == 0)
      arrow = "\xE2\x87\x8B";
    if (arrow != nullptr) {
      bool has_sub = false;
      p->depth++;
      uint32_t sub = parse_opt_arg(p, env, &has_sub);
      uint32_t sup = parse_arg(p, env);
      p->depth--;
      uint32_t arr_mo =
          mp_make_leaf(p, MNODE_MO, arrow, strlen(arrow), MNF_STRETCHY_TRUE);
      if (has_sub && sup != 0) {
        uint32_t n = mp_node_new(p, MNODE_MUNDEROVER);
        mp_node_append(p, n, arr_mo);
        mp_node_append(p, n, mp_wrap_mrow_if_null(p, sub));
        mp_node_append(p, n, sup);
        return n;
      }
      if (has_sub) {
        uint32_t n = mp_node_new(p, MNODE_MUNDER);
        mp_node_append(p, n, arr_mo);
        mp_node_append(p, n, mp_wrap_mrow_if_null(p, sub));
        return n;
      }
      uint32_t n = mp_node_new(p, MNODE_MOVER);
      mp_node_append(p, n, arr_mo);
      mp_node_append(p, n, mp_wrap_mrow_if_null(p, sup));
      return n;
    }
  }

  /* 16. Font style commands (\mathbf, \mathrm, \mathbb, \mathcal, \mathfrak,
   * \sym*, ...) */
  {
    MathVariant fv = MV_DEFAULT;
    bool is_normal_cmd = false;
    if ((clen == 6 &&
         (memcmp(cn, "mathrm", 6) == 0 || memcmp(cn, "mathup", 6) == 0 ||
          memcmp(cn, "symrm", 5) == 0)) ||
        (clen == 5 &&
         (memcmp(cn, "symrm", 5) == 0 || memcmp(cn, "symup", 5) == 0)))
      fv = MV_NORMAL;
    else if ((clen == 6 && memcmp(cn, "mathbf", 6) == 0) ||
             (clen == 8 && memcmp(cn, "mathbfup", 8) == 0) ||
             (clen == 4 && memcmp(cn, "bold", 4) == 0) ||
             (clen == 5 && memcmp(cn, "symbf", 5) == 0) ||
             (clen == 7 && memcmp(cn, "symbfup", 7) == 0))
      fv = MV_BOLD;
    else if ((clen == 6 && memcmp(cn, "mathit", 6) == 0) ||
             (clen == 5 && memcmp(cn, "symit", 5) == 0))
      fv = MV_ITALIC;
    else if ((clen == 10 && memcmp(cn, "boldsymbol", 10) == 0) ||
             (clen == 2 && memcmp(cn, "bm", 2) == 0) ||
             (clen == 3 && memcmp(cn, "pmb", 3) == 0) ||
             (clen == 8 && memcmp(cn, "mathbfit", 8) == 0) ||
             (clen == 7 && memcmp(cn, "symbfit", 7) == 0))
      fv = MV_BOLD_ITALIC;
    else if ((clen == 6 && memcmp(cn, "mathbb", 6) == 0) ||
             (clen == 3 && memcmp(cn, "Bbb", 3) == 0) ||
             (clen == 6 && memcmp(cn, "mathds", 6) == 0) ||
             (clen == 5 && memcmp(cn, "symbb", 5) == 0))
      fv = MV_DOUBLE_STRUCK;
    else if ((clen == 7 && memcmp(cn, "mathcal", 7) == 0) ||
             (clen == 7 && memcmp(cn, "mathscr", 7) == 0) ||
             (clen == 6 &&
              (memcmp(cn, "symcal", 6) == 0 || memcmp(cn, "symscr", 6) == 0)))
      fv = MV_SCRIPT;
    else if ((clen == 9 && (memcmp(cn, "mathbfcal", 9) == 0 ||
                            memcmp(cn, "mathbfscr", 9) == 0)) ||
             (clen == 8 && (memcmp(cn, "symbfcal", 8) == 0 ||
                            memcmp(cn, "symbfscr", 8) == 0)))
      fv = MV_BOLD_SCRIPT;
    else if ((clen == 8 && memcmp(cn, "mathfrak", 8) == 0) ||
             (clen == 4 && memcmp(cn, "frak", 4) == 0) ||
             (clen == 7 && memcmp(cn, "symfrak", 7) == 0))
      fv = MV_FRAKTUR;
    else if ((clen == 10 && memcmp(cn, "mathbffrak", 10) == 0) ||
             (clen == 9 && memcmp(cn, "symbffrak", 9) == 0))
      fv = MV_BOLD_FRAKTUR;
    else if ((clen == 6 && memcmp(cn, "mathsf", 6) == 0) ||
             (clen == 8 && memcmp(cn, "mathsfup", 8) == 0) ||
             (clen == 5 && memcmp(cn, "symsf", 5) == 0) ||
             (clen == 7 && memcmp(cn, "symsfup", 7) == 0))
      fv = MV_SANS;
    else if ((clen == 8 && (memcmp(cn, "mathsfbf", 8) == 0 ||
                            memcmp(cn, "mathbfsf", 8) == 0)) ||
             (clen == 10 && memcmp(cn, "mathbfsfup", 10) == 0) ||
             (clen == 7 && memcmp(cn, "symbfsf", 7) == 0) ||
             (clen == 9 && memcmp(cn, "symbfsfup", 9) == 0))
      fv = MV_BOLD_SANS;
    else if ((clen == 8 && memcmp(cn, "mathsfit", 8) == 0) ||
             (clen == 7 && memcmp(cn, "symsfit", 7) == 0))
      fv = MV_SANS_ITALIC;
    else if ((clen == 10 && (memcmp(cn, "mathsfbfit", 10) == 0 ||
                             memcmp(cn, "mathbfsfit", 10) == 0)) ||
             (clen == 9 && memcmp(cn, "symbfsfit", 9) == 0))
      fv = MV_SANS_BOLD_ITALIC;
    else if ((clen == 6 && memcmp(cn, "mathtt", 6) == 0) ||
             (clen == 5 && memcmp(cn, "symtt", 5) == 0))
      fv = MV_MONO;
    else if ((clen == 10 && memcmp(cn, "mathnormal", 10) == 0) ||
             (clen == 9 && memcmp(cn, "symnormal", 9) == 0))
      is_normal_cmd = true;

    if (fv != MV_DEFAULT || is_normal_cmd) {
      ParseEnv sub_env = env;
      sub_env.variant = fv;
      p->depth++;
      uint32_t inner = parse_arg(p, sub_env);
      p->depth--;
      if (fv != MV_DEFAULT)
        apply_variant_subtree(p, inner, fv, 0);
      return inner;
    }
  }

  /* 17. Text commands (\text, \textrm, \textbf, \textit, \textsf, \texttt,
   * \mbox, \hbox) */
  if ((clen == 4 &&
       (memcmp(cn, "text", 4) == 0 || memcmp(cn, "mbox", 4) == 0 ||
        memcmp(cn, "hbox", 4) == 0 || memcmp(cn, "emph", 4) == 0)) ||
      (clen == 6 &&
       (memcmp(cn, "textrm", 6) == 0 || memcmp(cn, "textbf", 6) == 0 ||
        memcmp(cn, "textit", 6) == 0 || memcmp(cn, "textsf", 6) == 0 ||
        memcmp(cn, "texttt", 6) == 0 || memcmp(cn, "textup", 6) == 0 ||
        memcmp(cn, "textsl", 6) == 0 || memcmp(cn, "textmd", 6) == 0)) ||
      (clen == 10 && memcmp(cn, "textnormal", 10) == 0)) {
    const char *cls = nullptr;
    if (clen == 6 && memcmp(cn, "textbf", 6) == 0)
      cls = " style=\"font-weight:bold\"";
    else if ((clen == 6 &&
              (memcmp(cn, "textit", 6) == 0 || memcmp(cn, "textsl", 6) == 0)) ||
             (clen == 4 && memcmp(cn, "emph", 4) == 0))
      cls = " style=\"font-style:italic\"";
    else if (clen == 6 && memcmp(cn, "texttt", 6) == 0)
      cls = " style=\"font-family:monospace\"";
    else if (clen == 6 && memcmp(cn, "textsf", 6) == 0)
      cls = " style=\"font-family:sans-serif\"";
    p->depth++;
    uint32_t res = parse_text_arg(p, env, cls);
    p->depth--;
    return res;
  }

  /* 17b. \verb<delim>...<delim> */
  if (clen == 4 && memcmp(cn, "verb", 4) == 0) {
    mp_consume_star(p);
    if (p->pos < p->toks_len && p->toks[p->pos].kind != MTOK_EOF) {
      MathTok d = p->toks[p->pos++];
      MmdocBuf vb;
      mmdoc_buf_init(&vb, 32);
      while (p->pos < p->toks_len && p->toks[p->pos].kind != MTOK_EOF) {
        MathTok vt = p->toks[p->pos++];
        if (vt.kind == d.kind && vt.len == d.len &&
            memcmp(p->pool + vt.off, p->pool + d.off, vt.len) == 0)
          break;
        if (vt.kind == MTOK_CMD && mmdoc_buf_reserve(&vb, 1) == 0) {
          vb.data[vb.len++] = '\\';
          vb.data[vb.len] = '\0';
        }
        if (vt.len > 0 && mmdoc_buf_reserve(&vb, vt.len) == 0) {
          memcpy(vb.data + vb.len, p->pool + vt.off, vt.len);
          vb.len += vt.len;
          vb.data[vb.len] = '\0';
        }
      }
      uint32_t mt =
          mp_make_leaf(p, MNODE_MTEXT, vb.data ? vb.data : "", vb.len, 0);
      if (mt != 0)
        mp_node_append_attr(p, mt, " style=\"font-family:monospace\"", 30);
      mmdoc_buf_free(&vb);
      return mt;
    }
    return mp_make_leaf(p, MNODE_MTEXT, "", 0, 0);
  }

  /* 18. \operatorname[*]{name} and \operatornamewithlimits{name} */
  if ((clen == 12 && memcmp(cn, "operatorname", 12) == 0) ||
      (clen == 22 && memcmp(cn, "operatornamewithlimits", 22) == 0)) {
    bool limits = (clen == 22) || mp_consume_star(p);
    char op_text[128];
    size_t olen = mp_read_raw_braced_str(p, op_text, sizeof(op_text));
    /* Replace \, with thin space */
    char clean[128];
    size_t w = 0;
    for (size_t i = 0; i < olen && w + 4 < sizeof(clean);) {
      if (op_text[i] == '\\' && i + 1 < olen && op_text[i + 1] == ',') {
        clean[w++] = (char)0xE2;
        clean[w++] = (char)0x80;
        clean[w++] = (char)0x89;
        i += 2;
      } else if (op_text[i] == '-') {
        clean[w++] = (char)0xE2;
        clean[w++] = (char)0x88;
        clean[w++] = (char)0x92;
        i++;
      } else {
        clean[w++] = op_text[i++];
      }
    }
    uint32_t fl = MNF_NORMAL_VARIANT | MNF_IS_OP_LIKE;
    if (limits)
      fl |= MNF_MOVABLE_LIMITS;
    return mp_make_leaf(p, MNODE_MI, clean, w, fl);
  }

  /* 19. \pmod, \bmod, \pod, \mod */
  if (clen == 4 && memcmp(cn, "bmod", 4) == 0) {
    return mp_make_leaf(p, MNODE_MO, "mod", 3, MNF_IS_PREFIX_TRIGGER);
  }
  if ((clen == 4 && memcmp(cn, "pmod", 4) == 0) ||
      (clen == 3 && (memcmp(cn, "pod", 3) == 0 || memcmp(cn, "mod", 3) == 0))) {
    bool parens = (cn[0] == 'p');
    bool has_mod = (clen == 4 || cn[0] == 'm');
    p->depth++;
    uint32_t arg = mp_wrap_mrow_if_null(p, parse_arg(p, env));
    p->depth--;
    uint32_t row = mp_node_new(p, MNODE_MROW);
    uint32_t sp = mp_node_new(p, MNODE_MSPACE);
    mp_node_append_attr(p, sp, " width=\"0.5em\"", 14);
    mp_node_append(p, row, sp);
    if (parens)
      mp_node_append(p, row, mp_make_leaf(p, MNODE_MO, "(", 1, MNF_FENCE));
    if (has_mod) {
      mp_node_append(p, row,
                     mp_make_leaf(p, MNODE_MI, "mod", 3, MNF_NORMAL_VARIANT));
      uint32_t sp2 = mp_node_new(p, MNODE_MSPACE);
      mp_node_append_attr(p, sp2, " width=\"0.333em\"", 16);
      mp_node_append(p, row, sp2);
    }
    mp_node_append(p, row, arg);
    if (parens)
      mp_node_append(p, row, mp_make_leaf(p, MNODE_MO, ")", 1, MNF_FENCE));
    return row;
  }

  /* 20. \not negation combining */
  if (clen == 3 && memcmp(cn, "not", 3) == 0) {
    p->depth++;
    uint32_t next = parse_atom(p, env, out_tag, prev_is_prefix_trigger);
    p->depth--;
    if (next != 0 &&
        (p->nodes[next].kind == MNODE_MO || p->nodes[next].kind == MNODE_MI)) {
      const char *nt = p->pool + p->nodes[next].text_off;
      size_t nl = p->nodes[next].text_len;
      const char *neg = lookup_not_symbol(nt, nl);
      if (neg != nullptr) {
        mp_node_set_text(p, next, neg, strlen(neg));
        return next;
      }
      /* Fallback: append U+0338 COMBINING LONG SOLIDUS OVERLAY */
      char comb[32];
      if (nl + 2 < sizeof(comb)) {
        memcpy(comb, nt, nl);
        comb[nl] = (char)0xCC;
        comb[nl + 1] = (char)0xB8;
        mp_node_set_text(p, next, comb, nl + 2);
        return next;
      }
    }
    return next != 0 ? next : mp_make_leaf(p, MNODE_MO, "/", 1, 0);
  }

  /* 21. Bra-ket notation: \bra, \ket, \braket, \ketbra, \set (+ capitalized
   * stretchy) */
  if (clen == 6 &&
      (memcmp(cn, "ketbra", 6) == 0 || memcmp(cn, "Ketbra", 6) == 0)) {
    bool stretchy = (cn[0] == 'K');
    uint32_t ffl = MNF_FENCE | MNF_SYMMETRIC |
                   (stretchy ? MNF_STRETCHY_TRUE : MNF_STRETCHY_FALSE);
    p->depth++;
    uint32_t a = parse_arg(p, env);
    uint32_t b = parse_arg(p, env);
    p->depth--;
    uint32_t wrap = mp_node_new(p, MNODE_MROW);
    p->nodes[wrap].flags |= MNF_KEEP_MROW;
    mp_node_append(p, wrap, mp_make_leaf(p, MNODE_MO, "|", 1, ffl));
    if (a != 0)
      mp_node_append(p, wrap, a);
    mp_node_append(p, wrap, mp_make_leaf(p, MNODE_MO, "\xE2\x9F\xA9", 3, ffl));
    mp_node_append(p, wrap, mp_make_leaf(p, MNODE_MO, "\xE2\x9F\xA8", 3, ffl));
    if (b != 0)
      mp_node_append(p, wrap, b);
    mp_node_append(p, wrap, mp_make_leaf(p, MNODE_MO, "|", 1, ffl));
    return wrap;
  }
  if ((clen == 3 && (memcmp(cn, "bra", 3) == 0 || memcmp(cn, "Bra", 3) == 0 ||
                     memcmp(cn, "ket", 3) == 0 || memcmp(cn, "Ket", 3) == 0 ||
                     memcmp(cn, "set", 3) == 0 || memcmp(cn, "Set", 3) == 0)) ||
      (clen == 6 &&
       (memcmp(cn, "braket", 6) == 0 || memcmp(cn, "Braket", 6) == 0))) {
    bool stretchy = isupper((unsigned char)cn[0]);
    uint32_t ffl = MNF_FENCE | MNF_SYMMETRIC |
                   (stretchy ? MNF_STRETCHY_TRUE : MNF_STRETCHY_FALSE);
    p->depth++;
    uint32_t body = parse_arg(p, env);
    p->depth--;
    uint32_t wrap = mp_node_new(p, MNODE_MROW);
    p->nodes[wrap].flags |= MNF_KEEP_MROW;
    const char *lo = "\xE2\x9F\xA8";
    const char *ro = "\xE2\x9F\xA9";
    if (cn[0] == 'b' || cn[0] == 'B') {
      if (clen == 3)
        ro = "|";
    } else if (cn[0] == 'k' || cn[0] == 'K') {
      lo = "|";
    } else {
      lo = "{";
      ro = "}";
    }
    mp_node_append(p, wrap, mp_make_leaf(p, MNODE_MO, lo, strlen(lo), ffl));
    if (body != 0)
      mp_node_append(p, wrap, body);
    mp_node_append(p, wrap, mp_make_leaf(p, MNODE_MO, ro, strlen(ro), ffl));
    return wrap;
  }

  /* 22. Boxes, Cancel, Color, Phantom, Smash, Lap */
  if ((clen == 5 && memcmp(cn, "boxed", 5) == 0) ||
      (clen == 4 && memcmp(cn, "fbox", 4) == 0)) {
    p->depth++;
    uint32_t inner = parse_arg(p, env);
    p->depth--;
    uint32_t box = mp_node_new(p, MNODE_MROW);
    p->nodes[box].flags |= MNF_KEEP_MROW;
    mp_node_append_attr(p, box, " class=\"mmdoc-math-boxed\"", 25);
    mp_node_append(p, box, inner);
    return box;
  }
  if ((clen == 6 && memcmp(cn, "cancel", 6) == 0) ||
      (clen == 7 &&
       (memcmp(cn, "bcancel", 7) == 0 || memcmp(cn, "xcancel", 7) == 0)) ||
      (clen == 4 && memcmp(cn, "sout", 4) == 0)) {
    p->depth++;
    uint32_t inner = parse_arg(p, env);
    p->depth--;
    uint32_t box = mp_node_new(p, MNODE_MROW);
    p->nodes[box].flags |= MNF_KEEP_MROW;
    if (clen == 6)
      mp_node_append_attr(p, box, " class=\"mmdoc-math-cancel\"", 26);
    else if (cn[0] == 'b')
      mp_node_append_attr(p, box, " class=\"mmdoc-math-bcancel\"", 27);
    else if (cn[0] == 'x')
      mp_node_append_attr(p, box, " class=\"mmdoc-math-xcancel\"", 27);
    else
      mp_node_append_attr(p, box, " class=\"mmdoc-math-sout\"", 24);
    mp_node_append(p, box, inner);
    return box;
  }
  if (clen == 8 && memcmp(cn, "cancelto", 8) == 0) {
    p->depth++;
    uint32_t val = mp_wrap_mrow_if_null(p, parse_arg(p, env));
    uint32_t body = parse_arg(p, env);
    p->depth--;
    uint32_t box = mp_node_new(p, MNODE_MROW);
    p->nodes[box].flags |= MNF_KEEP_MROW;
    mp_node_append_attr(p, box, " class=\"mmdoc-math-cancel\"", 26);
    mp_node_append(p, box, body);
    uint32_t sup = mp_node_new(p, MNODE_MSUP);
    mp_node_append(p, sup, box);
    mp_node_append(p, sup, val);
    return sup;
  }
  if (clen == 9 && memcmp(cn, "textcolor", 9) == 0) {
    char col_raw[48], col_safe[32];
    mp_read_raw_braced_str(p, col_raw, sizeof(col_raw));
    p->depth++;
    uint32_t inner = parse_arg(p, env);
    p->depth--;
    if (sanitize_css_color(col_raw, strlen(col_raw), col_safe)) {
      uint32_t st = mp_node_new(p, MNODE_MSTYLE);
      char attr[64];
      int n = snprintf(attr, sizeof(attr), " style=\"color:%s\"", col_safe);
      if (n > 0)
        mp_node_append_attr(p, st, attr, (size_t)n);
      mp_node_append(p, st, inner);
      return st;
    }
    return inner;
  }
  if (clen == 8 && memcmp(cn, "colorbox", 8) == 0) {
    char col_raw[48], col_safe[32];
    mp_read_raw_braced_str(p, col_raw, sizeof(col_raw));
    p->depth++;
    uint32_t inner = parse_text_arg(p, env, nullptr);
    p->depth--;
    uint32_t box = mp_node_new(p, MNODE_MROW);
    p->nodes[box].flags |= MNF_KEEP_MROW;
    if (sanitize_css_color(col_raw, strlen(col_raw), col_safe)) {
      char attr[96];
      int n = snprintf(attr, sizeof(attr),
                       " class=\"mmdoc-math-colorbox\" style=\"background:%s\"",
                       col_safe);
      if (n > 0)
        mp_node_append_attr(p, box, attr, (size_t)n);
    }
    mp_node_append(p, box, inner);
    return box;
  }
  if (clen == 9 && memcmp(cn, "fcolorbox", 9) == 0) {
    char bd_raw[48], bg_raw[48], bd_safe[32], bg_safe[32];
    mp_read_raw_braced_str(p, bd_raw, sizeof(bd_raw));
    mp_read_raw_braced_str(p, bg_raw, sizeof(bg_raw));
    p->depth++;
    uint32_t inner = parse_text_arg(p, env, nullptr);
    p->depth--;
    uint32_t box = mp_node_new(p, MNODE_MROW);
    p->nodes[box].flags |= MNF_KEEP_MROW;
    bool ok_bd = sanitize_css_color(bd_raw, strlen(bd_raw), bd_safe);
    bool ok_bg = sanitize_css_color(bg_raw, strlen(bg_raw), bg_safe);
    if (ok_bd && ok_bg) {
      char attr[128];
      int n = snprintf(attr, sizeof(attr),
                       " class=\"mmdoc-math-fcolorbox\" "
                       "style=\"border-color:%s;background:%s\"",
                       bd_safe, bg_safe);
      if (n > 0)
        mp_node_append_attr(p, box, attr, (size_t)n);
    }
    mp_node_append(p, box, inner);
    return box;
  }
  if (clen == 7 && memcmp(cn, "phantom", 7) == 0) {
    p->depth++;
    uint32_t inner = parse_arg(p, env);
    p->depth--;
    uint32_t ph = mp_node_new(p, MNODE_MPHANTOM);
    mp_node_append(p, ph, inner);
    return ph;
  }
  if (clen == 8 &&
      (memcmp(cn, "hphantom", 8) == 0 || memcmp(cn, "vphantom", 8) == 0)) {
    p->depth++;
    uint32_t inner = parse_arg(p, env);
    p->depth--;
    uint32_t ph = mp_node_new(p, MNODE_MPHANTOM);
    mp_node_append(p, ph, inner);
    uint32_t pad = mp_node_new(p, MNODE_MPADDED);
    if (cn[0] == 'h')
      mp_node_append_attr(p, pad, " height=\"0\" depth=\"0\"", 21);
    else
      mp_node_append_attr(p, pad, " width=\"0\"", 10);
    mp_node_append(p, pad, ph);
    return pad;
  }
  if (clen == 5 && memcmp(cn, "smash", 5) == 0) {
    char opt[16];
    mp_read_opt_bracket_str(p, opt, sizeof(opt));
    p->depth++;
    uint32_t inner = parse_arg(p, env);
    p->depth--;
    uint32_t pad = mp_node_new(p, MNODE_MPADDED);
    if (opt[0] == 't')
      mp_node_append_attr(p, pad, " height=\"0\"", 11);
    else if (opt[0] == 'b')
      mp_node_append_attr(p, pad, " depth=\"0\"", 10);
    else
      mp_node_append_attr(p, pad, " height=\"0\" depth=\"0\"", 21);
    mp_node_append(p, pad, inner);
    return pad;
  }
  if ((clen == 4 &&
       (memcmp(cn, "llap", 4) == 0 || memcmp(cn, "rlap", 4) == 0)) ||
      (clen == 8 &&
       (memcmp(cn, "mathllap", 8) == 0 || memcmp(cn, "mathrlap", 8) == 0 ||
        memcmp(cn, "mathclap", 8) == 0))) {
    p->depth++;
    uint32_t inner = parse_arg(p, env);
    p->depth--;
    uint32_t pad = mp_node_new(p, MNODE_MPADDED);
    mp_node_append_attr(p, pad, " width=\"0\"", 10);
    mp_node_append(p, pad, inner);
    return pad;
  }

  /* 23. Explicit spacing: \kern, \mkern, \hspace, \hskip, \mspace, \mskip */
  if ((clen == 4 && memcmp(cn, "kern", 4) == 0) ||
      (clen == 5 &&
       (memcmp(cn, "mkern", 5) == 0 || memcmp(cn, "hskip", 5) == 0 ||
        memcmp(cn, "mskip", 5) == 0)) ||
      (clen == 6 &&
       (memcmp(cn, "hspace", 6) == 0 || memcmp(cn, "mspace", 6) == 0))) {
    mp_consume_star(p);
    char raw[32] = {};
    if (mp_peek(p).kind == MTOK_LBRACE) {
      mp_read_raw_braced_str(p, raw, sizeof(raw));
    } else {
      /* Read sign + num + 2-letter unit */
      size_t w = 0;
      if (mp_tok_is_char(p, mp_peek(p), '-') ||
          mp_tok_is_char(p, mp_peek(p), '+')) {
        MathTok st = mp_next(p);
        raw[w++] = p->pool[st.off];
      }
      if (mp_peek(p).kind == MTOK_NUM) {
        MathTok nt = mp_next(p);
        size_t cp_l =
            nt.len < sizeof(raw) - 4 - w ? nt.len : sizeof(raw) - 4 - w;
        memcpy(raw + w, p->pool + nt.off, cp_l);
        w += cp_l;
      }
      for (int u = 0;
           u < 2 && mp_peek(p).kind == MTOK_LETTER && w + 1 < sizeof(raw);
           u++) {
        MathTok ut = mp_next(p);
        raw[w++] = p->pool[ut.off];
      }
      raw[w] = '\0';
    }
    char dim[32];
    uint32_t sp = mp_node_new(p, MNODE_MSPACE);
    if (sp != 0 && sanitize_tex_dim(raw, strlen(raw), dim)) {
      char attr[64];
      int n = snprintf(attr, sizeof(attr), " width=\"%s\"", dim);
      if (n > 0)
        mp_node_append_attr(p, sp, attr, (size_t)n);
    }
    return sp;
  }

  /* 24. \rule[raise]{w}{h}, \raisebox{d}{text} */
  if (clen == 4 && memcmp(cn, "rule", 4) == 0) {
    char opt[32], w_s[32], h_s[32], wd[32], hd[32];
    mp_read_opt_bracket_str(p, opt, sizeof(opt));
    mp_read_raw_braced_str(p, w_s, sizeof(w_s));
    mp_read_raw_braced_str(p, h_s, sizeof(h_s));
    uint32_t sp = mp_node_new(p, MNODE_MSPACE);
    if (sp != 0 && sanitize_tex_dim(w_s, strlen(w_s), wd) &&
        sanitize_tex_dim(h_s, strlen(h_s), hd)) {
      char attr[96];
      int n = snprintf(
          attr, sizeof(attr),
          " width=\"%s\" height=\"%s\" style=\"background:currentColor\"", wd,
          hd);
      if (n > 0)
        mp_node_append_attr(p, sp, attr, (size_t)n);
    }
    return sp;
  }
  if (clen == 8 && memcmp(cn, "raisebox", 8) == 0) {
    char d_s[32], dd[32];
    mp_read_raw_braced_str(p, d_s, sizeof(d_s));
    p->depth++;
    uint32_t inner = parse_arg(p, env);
    p->depth--;
    uint32_t pad = mp_node_new(p, MNODE_MPADDED);
    if (pad != 0 && sanitize_tex_dim(d_s, strlen(d_s), dd)) {
      char attr[48];
      int n = snprintf(attr, sizeof(attr), " voffset=\"%s\"", dd);
      if (n > 0)
        mp_node_append_attr(p, pad, attr, (size_t)n);
    }
    mp_node_append(p, pad, inner);
    return pad;
  }

  /* 25. \tag[*]{...}, \label{...}, \eqref{...}, \ref{...} */
  if (clen == 3 && memcmp(cn, "tag", 3) == 0) {
    bool starred = mp_consume_star(p);
    p->depth++;
    uint32_t inner = parse_text_arg(p, env, nullptr);
    p->depth--;
    if (out_tag != nullptr) {
      if (starred) {
        *out_tag = inner;
      } else {
        uint32_t wrap = mp_node_new(p, MNODE_MROW);
        mp_node_append(p, wrap, mp_make_leaf(p, MNODE_MTEXT, "(", 1, 0));
        mp_node_append(p, wrap, inner);
        mp_node_append(p, wrap, mp_make_leaf(p, MNODE_MTEXT, ")", 1, 0));
        *out_tag = wrap;
      }
    }
    return 0;
  }
  if (clen == 5 && memcmp(cn, "label", 5) == 0) {
    char dummy[64];
    mp_read_raw_braced_str(p, dummy, sizeof(dummy));
    return 0;
  }
  if ((clen == 5 && memcmp(cn, "eqref", 5) == 0) ||
      (clen == 3 && memcmp(cn, "ref", 3) == 0)) {
    char ref[64];
    size_t rl = mp_read_raw_braced_str(p, ref, sizeof(ref));
    char out_r[80];
    int n = clen == 5 ? snprintf(out_r, sizeof(out_r), "(%.*s)", (int)rl, ref)
                      : snprintf(out_r, sizeof(out_r), "%.*s", (int)rl, ref);
    return mp_make_leaf(p, MNODE_MTEXT, out_r, n > 0 ? (size_t)n : 0, 0);
  }

  /* 26. Math class overrides (\mathord, \mathop, \mathbin, \mathrel, ...) */
  if (clen >= 6 && memcmp(cn, "math", 4) == 0 &&
      ((clen == 7 &&
        (memcmp(cn + 4, "ord", 3) == 0 || memcmp(cn + 4, "bin", 3) == 0 ||
         memcmp(cn + 4, "rel", 3) == 0)) ||
       (clen == 6 && memcmp(cn + 4, "op", 2) == 0) ||
       (clen == 8 && memcmp(cn + 4, "open", 4) == 0) ||
       (clen == 9 &&
        (memcmp(cn + 4, "close", 5) == 0 || memcmp(cn + 4, "punct", 5) == 0 ||
         memcmp(cn + 4, "inner", 5) == 0)))) {
    p->depth++;
    uint32_t inner = parse_arg(p, env);
    p->depth--;
    if (inner != 0 && clen == 6 && memcmp(cn + 4, "op", 2) == 0)
      p->nodes[inner].flags |= MNF_MOVABLE_LIMITS | MNF_IS_OP_LIKE;
    return inner;
  }
  if (clen == 10 && memcmp(cn, "mathchoice", 10) == 0) {
    p->depth++;
    uint32_t d_arg = parse_arg(p, env);
    uint32_t t_arg = parse_arg(p, env);
    (void)parse_arg(p, env);
    (void)parse_arg(p, env);
    p->depth--;
    return env.display ? d_arg : t_arg;
  }

  /* 27. \unicode{x...}, \char, \href, \mmlToken, \class, \style, \cssId, \bbox
   */
  if (clen == 7 && memcmp(cn, "unicode", 7) == 0) {
    char opt[32], code[32];
    mp_read_opt_bracket_str(p, opt, sizeof(opt));
    mp_read_raw_braced_str(p, code, sizeof(code));
    unsigned long cp = 0;
    if (code[0] == 'x' || code[0] == 'X')
      cp = strtoul(code + 1, nullptr, 16);
    else if (code[0] == '0' && (code[1] == 'x' || code[1] == 'X'))
      cp = strtoul(code + 2, nullptr, 16);
    else
      cp = strtoul(code, nullptr, 10);
    char u8[4];
    size_t ulen = utf8_encode((uint32_t)cp, u8);
    return mp_make_leaf(p, MNODE_MO, u8, ulen, 0);
  }
  if (clen == 4 && memcmp(cn, "href", 4) == 0) {
    char url[256];
    mp_read_raw_braced_str(p, url, sizeof(url));
    p->depth++;
    uint32_t inner = parse_arg(p, env);
    p->depth--;
    /* Only allow safe URL schemes */
    if (strncmp(url, "https://", 8) == 0 || strncmp(url, "http://", 7) == 0 ||
        url[0] == '#' || url[0] == '/') {
      uint32_t row = mp_node_new(p, MNODE_MROW);
      p->nodes[row].flags |= MNF_KEEP_MROW;
      mp_node_append(p, row, inner);
      return row;
    }
    return inner;
  }
  if ((clen == 5 && memcmp(cn, "class", 5) == 0) ||
      (clen == 5 && memcmp(cn, "style", 5) == 0) ||
      (clen == 5 && memcmp(cn, "cssId", 5) == 0) ||
      (clen == 7 && memcmp(cn, "enclose", 7) == 0)) {
    char dummy[64];
    mp_read_raw_braced_str(p, dummy, sizeof(dummy));
    if (clen == 7)
      mp_read_opt_bracket_str(p, dummy, sizeof(dummy));
    p->depth++;
    uint32_t inner = parse_arg(p, env);
    p->depth--;
    return inner;
  }
  if (clen == 4 && memcmp(cn, "bbox", 4) == 0) {
    char opt[64];
    mp_read_opt_bracket_str(p, opt, sizeof(opt));
    p->depth++;
    uint32_t inner = parse_arg(p, env);
    p->depth--;
    return inner;
  }
  if (clen == 8 && memcmp(cn, "mmlToken", 8) == 0) {
    char tag[32], opt[64], txt[128];
    mp_read_raw_braced_str(p, tag, sizeof(tag));
    mp_read_opt_bracket_str(p, opt, sizeof(opt));
    size_t tl = mp_read_raw_braced_str(p, txt, sizeof(txt));
    MathNodeKind k = MNODE_MI;
    if (strcmp(tag, "mo") == 0)
      k = MNODE_MO;
    else if (strcmp(tag, "mn") == 0)
      k = MNODE_MN;
    else if (strcmp(tag, "mtext") == 0)
      k = MNODE_MTEXT;
    return mp_make_leaf(p, k, txt, tl, 0);
  }
  if (clen == 4 && memcmp(cn, "skew", 4) == 0) {
    char dummy[16];
    mp_read_raw_braced_str(p, dummy, sizeof(dummy));
    p->depth++;
    uint32_t acc = parse_arg(p, env);
    uint32_t base = parse_arg(p, env);
    p->depth--;
    uint32_t ov = mp_node_new(p, MNODE_MOVER);
    p->nodes[ov].flags |= MNF_ACCENT;
    mp_node_append(p, ov, mp_wrap_mrow_if_null(p, base));
    mp_node_append(p, ov, mp_wrap_mrow_if_null(p, acc));
    return ov;
  }
  if ((clen == 7 && memcmp(cn, "vcenter", 7) == 0) ||
      (clen == 9 && memcmp(cn, "shoveleft", 9) == 0) ||
      (clen == 10 && memcmp(cn, "shoveright", 10) == 0)) {
    p->depth++;
    uint32_t inner = parse_arg(p, env);
    p->depth--;
    return inner;
  }

  /* 28. Struts, boxes, layout/no-op TeX hints */
  if ((clen == 9 && memcmp(cn, "mathstrut", 9) == 0) ||
      (clen == 5 && memcmp(cn, "strut", 5) == 0)) {
    uint32_t pad = mp_node_new(p, MNODE_MPADDED);
    mp_node_append_attr(p, pad, " width=\"0\"", 10);
    uint32_t ph = mp_node_new(p, MNODE_MPHANTOM);
    mp_node_append(p, ph,
                   mp_make_leaf(p, MNODE_MO, "(", 1, MNF_STRETCHY_FALSE));
    mp_node_append(p, pad, ph);
    return pad;
  }
  if ((clen == 4 && memcmp(cn, "Rule", 4) == 0) ||
      (clen == 5 && memcmp(cn, "Space", 5) == 0)) {
    char w_s[32], h_s[32], d_s[32], wd[32], hd[32];
    mp_read_raw_braced_str(p, w_s, sizeof(w_s));
    mp_read_raw_braced_str(p, h_s, sizeof(h_s));
    mp_read_raw_braced_str(p, d_s, sizeof(d_s));
    uint32_t sp = mp_node_new(p, MNODE_MSPACE);
    if (sp != 0 && sanitize_tex_dim(w_s, strlen(w_s), wd)) {
      char attr[96];
      int n = (clen == 4 && sanitize_tex_dim(h_s, strlen(h_s), hd))
                  ? snprintf(attr, sizeof(attr),
                             " width=\"%s\" height=\"%s\" "
                             "style=\"background:currentColor\"",
                             wd, hd)
                  : snprintf(attr, sizeof(attr), " width=\"%s\"", wd);
      if (n > 0)
        mp_node_append_attr(p, sp, attr, (size_t)n);
    }
    return sp;
  }
  if ((clen == 7 && memcmp(cn, "makebox", 7) == 0) ||
      (clen == 8 && memcmp(cn, "framebox", 8) == 0)) {
    char opt[32];
    mp_read_opt_bracket_str(p, opt, sizeof(opt));
    mp_read_opt_bracket_str(p, opt, sizeof(opt));
    p->depth++;
    uint32_t inner = parse_text_arg(p, env, nullptr);
    p->depth--;
    if (clen == 8) {
      uint32_t box = mp_node_new(p, MNODE_MROW);
      p->nodes[box].flags |= MNF_KEEP_MROW;
      mp_node_append_attr(p, box, " class=\"mmdoc-math-boxed\"", 25);
      mp_node_append(p, box, inner);
      return box;
    }
    return inner;
  }
  if (clen == 6 && memcmp(cn, "parbox", 6) == 0) {
    char opt[32], w_s[32];
    mp_read_opt_bracket_str(p, opt, sizeof(opt));
    mp_read_raw_braced_str(p, w_s, sizeof(w_s));
    p->depth++;
    uint32_t inner = parse_text_arg(p, env, nullptr);
    p->depth--;
    return inner;
  }
  if ((clen == 8 && memcmp(cn, "leftroot", 8) == 0) ||
      (clen == 6 && memcmp(cn, "uproot", 6) == 0)) {
    char dummy[16];
    mp_read_raw_braced_str(p, dummy, sizeof(dummy));
    return 0;
  }
  if (clen == 11 && memcmp(cn, "definecolor", 11) == 0) {
    char d1[32], d2[32], d3[32];
    mp_read_raw_braced_str(p, d1, sizeof(d1));
    mp_read_raw_braced_str(p, d2, sizeof(d2));
    mp_read_raw_braced_str(p, d3, sizeof(d3));
    return 0;
  }
  if ((clen == 5 &&
       (memcmp(cn, "raise", 5) == 0 || memcmp(cn, "lower", 5) == 0)) ||
      (clen == 8 && memcmp(cn, "moveleft", 8) == 0) ||
      (clen == 9 && memcmp(cn, "moveright", 9) == 0)) {
    /* Consume dimen tokens until box/command */
    while (p->pos < p->toks_len && (p->toks[p->pos].kind == MTOK_SPACE ||
                                    p->toks[p->pos].kind == MTOK_NUM ||
                                    mp_tok_is_char(p, p->toks[p->pos], '-') ||
                                    mp_tok_is_char(p, p->toks[p->pos], '+')))
      p->pos++;
    for (int u = 0;
         u < 2 && p->pos < p->toks_len && p->toks[p->pos].kind == MTOK_LETTER;
         u++)
      p->pos++;
    p->depth++;
    uint32_t inner = parse_arg(p, env);
    p->depth--;
    return inner;
  }
  if ((clen == 4 && (memcmp(cn, "hfil", 4) == 0 || memcmp(cn, "tiny", 4) == 0 ||
                     memcmp(cn, "Tiny", 4) == 0 || memcmp(cn, "Huge", 4) == 0 ||
                     memcmp(cn, "huge", 4) == 0 || memcmp(cn, "vbox", 4) == 0 ||
                     memcmp(cn, "vtop", 4) == 0)) ||
      (clen == 5 &&
       (memcmp(cn, "relax", 5) == 0 || memcmp(cn, "notag", 5) == 0 ||
        memcmp(cn, "break", 5) == 0 || memcmp(cn, "hfill", 5) == 0 ||
        memcmp(cn, "large", 5) == 0 || memcmp(cn, "Large", 5) == 0 ||
        memcmp(cn, "LARGE", 5) == 0 || memcmp(cn, "small", 5) == 0)) ||
      (clen == 6 && memcmp(cn, "hfilll", 6) == 0) ||
      (clen == 7 &&
       (memcmp(cn, "protect", 7) == 0 || memcmp(cn, "nobreak", 7) == 0 ||
        memcmp(cn, "newline", 7) == 0)) ||
      (clen == 8 &&
       (memcmp(cn, "nonumber", 8) == 0 || memcmp(cn, "nolimits", 8) == 0 ||
        memcmp(cn, "badbreak", 8) == 0 || memcmp(cn, "oldstyle", 8) == 0)) ||
      (clen == 9 &&
       (memcmp(cn, "goodbreak", 9) == 0 || memcmp(cn, "linebreak", 9) == 0 ||
        memcmp(cn, "nonscript", 9) == 0)) ||
      (clen == 10 && (memcmp(cn, "allowbreak", 10) == 0 ||
                      memcmp(cn, "breakAlign", 10) == 0 ||
                      memcmp(cn, "normalsize", 10) == 0 ||
                      memcmp(cn, "scriptsize", 10) == 0)) ||
      (clen == 12 && memcmp(cn, "footnotesize", 12) == 0)) {
    return 0;
  }

  /* 29. Standard symbol table lookup (648 symbols!) */
  const MathSymEntry *sym = lookup_symbol(cn, clen);
  if (sym != nullptr) {
    switch (sym->kind) {
    case MSYM_MI: {
      uint32_t id = mp_make_leaf(p, MNODE_MI, sym->utf8, strlen(sym->utf8), 0);
      if (env.variant != MV_DEFAULT)
        apply_variant_to_text(p, id, env.variant);
      return id;
    }
    case MSYM_MI_NORMAL: {
      uint32_t id = mp_make_leaf(p, MNODE_MI, sym->utf8, strlen(sym->utf8),
                                 MNF_NORMAL_VARIANT);
      if (env.variant != MV_DEFAULT && env.variant != MV_NORMAL)
        apply_variant_to_text(p, id, env.variant);
      return id;
    }
    case MSYM_MO:
    case MSYM_MO_OPEN:
    case MSYM_MO_CLOSE: {
      uint32_t fl = 0;
      if (sym->kind == MSYM_MO_OPEN || sym->kind == MSYM_MO_CLOSE)
        fl |= MNF_FENCE | MNF_STRETCHY_FALSE;
      if (sym->flags & (MSYM_F_REL | MSYM_F_BIN))
        fl |= MNF_IS_PREFIX_TRIGGER;
      if (sym->kind == MSYM_MO_OPEN)
        fl |= MNF_IS_PREFIX_TRIGGER;
      return mp_make_leaf(p, MNODE_MO, sym->utf8, strlen(sym->utf8), fl);
    }
    case MSYM_MO_BIGOP: {
      uint32_t fl = MNF_LARGEOP | MNF_SYMMETRIC | MNF_MOVABLE_LIMITS |
                    MNF_IS_OP_LIKE | MNF_IS_PREFIX_TRIGGER;
      return mp_make_leaf(p, MNODE_MO, sym->utf8, strlen(sym->utf8), fl);
    }
    case MSYM_MO_INT: {
      uint32_t fl =
          MNF_LARGEOP | MNF_SYMMETRIC | MNF_IS_OP_LIKE | MNF_IS_PREFIX_TRIGGER;
      return mp_make_leaf(p, MNODE_MO, sym->utf8, strlen(sym->utf8), fl);
    }
    case MSYM_OP: {
      return mp_make_leaf(p, MNODE_MI, sym->utf8, strlen(sym->utf8),
                          MNF_NORMAL_VARIANT | MNF_IS_OP_LIKE);
    }
    case MSYM_OP_LIMITS: {
      return mp_make_leaf(p, MNODE_MI, sym->utf8, strlen(sym->utf8),
                          MNF_NORMAL_VARIANT | MNF_MOVABLE_LIMITS |
                              MNF_IS_OP_LIKE);
    }
    case MSYM_ACCENT: {
      p->depth++;
      uint32_t base = mp_wrap_mrow_if_null(p, parse_arg(p, env));
      p->depth--;
      uint32_t ov = mp_node_new(p, MNODE_MOVER);
      p->nodes[ov].flags |= MNF_ACCENT;
      uint32_t afl = (sym->flags & MSYM_F_STRETCHY) ? MNF_STRETCHY_TRUE
                                                    : MNF_STRETCHY_FALSE;
      mp_node_append(p, ov, base);
      mp_node_append(
          p, ov, mp_make_leaf(p, MNODE_MO, sym->utf8, strlen(sym->utf8), afl));
      return ov;
    }
    case MSYM_SPACE: {
      uint32_t sp = mp_node_new(p, MNODE_MSPACE);
      if (sp != 0) {
        char attr[32];
        int n = snprintf(attr, sizeof(attr), " width=\"%s\"", sym->utf8);
        if (n > 0)
          mp_node_append_attr(p, sp, attr, (size_t)n);
      }
      return sp;
    }
    }
  }

  /* 30. Unknown command: degrade gracefully without breaking HTML5/MathML */
  char fallback[64];
  size_t fl = clen < sizeof(fallback) - 2 ? clen : sizeof(fallback) - 2;
  fallback[0] = '\\';
  memcpy(fallback + 1, cn, fl);
  return mp_make_leaf(p, MNODE_MTEXT, fallback, fl + 1, 0);
}

static uint32_t parse_arg(MathParser *p, ParseEnv env) {
  return parse_atom(p, env, nullptr, true);
}

static uint32_t parse_opt_arg(MathParser *p, ParseEnv env, bool *present) {
  *present = false;
  size_t saved = p->pos;
  if (!mp_tok_is_char(p, mp_peek(p), '[')) {
    p->pos = saved;
    return 0;
  }
  p->pos++;
  *present = true;
  uint32_t inner = parse_list(p, STOP_RBRACKET, env, nullptr);
  if (mp_tok_is_char(p, mp_peek(p), ']'))
    p->pos++;
  return inner;
}

/* ---- List parser (handles scripts, primes, limits, infix fractions, switches)
 * ---- */

typedef struct {
  uint32_t *items;
  size_t len;
  size_t cap;
} NodeVec;

static void nv_push(MathParser *p, NodeVec *v, uint32_t id) {
  if (id == 0 || p->oom)
    return;
  if (v->len == v->cap) {
    size_t nc = v->cap == 0 ? 16 : v->cap * 2;
    size_t bytes = 0;
    if (ckd_mul(&bytes, nc, sizeof(*v->items))) {
      p->oom = true;
      return;
    }
    uint32_t *next = realloc(v->items, bytes);
    if (next == nullptr) {
      p->oom = true;
      return;
    }
    v->items = next;
    v->cap = nc;
  }
  v->items[v->len++] = id;
}

static uint32_t nv_to_node(MathParser *p, const NodeVec *v) {
  if (v->len == 0)
    return mp_make_empty_mrow(p);
  if (v->len == 1)
    return v->items[0];
  uint32_t row = mp_node_new(p, MNODE_MROW);
  for (size_t i = 0; i < v->len; i++)
    mp_node_append(p, row, v->items[i]);
  return row;
}

static bool is_infix_frac_cmd(const MathParser *p, MathTok t,
                              const char **out_ld, const char **out_rd,
                              bool *out_zero_thick, bool *out_has_dim,
                              bool *out_read_delims) {
  if (t.kind != MTOK_CMD)
    return false;
  const char *cn = mp_tok_str(p, t);
  size_t cl = t.len;
  *out_ld = nullptr;
  *out_rd = nullptr;
  *out_zero_thick = false;
  *out_has_dim = false;
  *out_read_delims = false;
  if (cl == 4 && memcmp(cn, "over", 4) == 0)
    return true;
  if (cl == 4 && memcmp(cn, "atop", 4) == 0) {
    *out_zero_thick = true;
    return true;
  }
  if (cl == 6 && memcmp(cn, "choose", 6) == 0) {
    *out_ld = "(";
    *out_rd = ")";
    *out_zero_thick = true;
    return true;
  }
  if (cl == 5 && memcmp(cn, "brace", 5) == 0) {
    *out_ld = "{";
    *out_rd = "}";
    *out_zero_thick = true;
    return true;
  }
  if (cl == 5 && memcmp(cn, "brack", 5) == 0) {
    *out_ld = "[";
    *out_rd = "]";
    *out_zero_thick = true;
    return true;
  }
  if (cl == 5 && memcmp(cn, "above", 5) == 0) {
    *out_has_dim = true;
    return true;
  }
  if (cl == 14 && memcmp(cn, "overwithdelims", 14) == 0) {
    *out_read_delims = true;
    return true;
  }
  if (cl == 14 && memcmp(cn, "atopwithdelims", 14) == 0) {
    *out_zero_thick = true;
    *out_read_delims = true;
    return true;
  }
  if (cl == 15 && memcmp(cn, "abovewithdelims", 15) == 0) {
    *out_has_dim = true;
    *out_read_delims = true;
    return true;
  }
  return false;
}

static uint32_t attach_scripts(MathParser *p, uint32_t base, uint32_t sub,
                               uint32_t sup) {
  if (sub == 0 && sup == 0)
    return base;
  if (base == 0)
    base = mp_make_empty_mrow(p);

  uint32_t bf = p->nodes[base].flags;
  bool use_under_over = false;
  if (bf & MNF_FORCE_LIMITS)
    use_under_over = true;
  else if (bf & MNF_FORCE_NOLIMITS)
    use_under_over = false;
  else if ((bf & MNF_MOVABLE_LIMITS) || (bf & MNF_OVER_BRACE) ||
           (bf & MNF_UNDER_BRACE))
    use_under_over = true;

  if (sub != 0 && sup != 0) {
    uint32_t n =
        mp_node_new(p, use_under_over ? MNODE_MUNDEROVER : MNODE_MSUBSUP);
    mp_node_append(p, n, base);
    mp_node_append(p, n, sub);
    mp_node_append(p, n, sup);
    return n;
  }
  if (sub != 0) {
    uint32_t n = mp_node_new(p, use_under_over ? MNODE_MUNDER : MNODE_MSUB);
    mp_node_append(p, n, base);
    mp_node_append(p, n, sub);
    return n;
  }
  uint32_t n = mp_node_new(p, use_under_over ? MNODE_MOVER : MNODE_MSUP);
  mp_node_append(p, n, base);
  mp_node_append(p, n, sup);
  return n;
}

static uint32_t parse_list(MathParser *p, StopMode stop, ParseEnv env,
                           uint32_t *out_tag) {
  NodeVec vec = {};
  bool has_infix = false;
  NodeVec left_vec = {};
  const char *inf_ld = nullptr;
  const char *inf_rd = nullptr;
  char inf_ld_buf[16] = {};
  char inf_rd_buf[16] = {};
  bool inf_zero_thick = false;
  char inf_thick_dim[32] = {};

  /* Group-scoped style wrappers (from \displaystyle, \textstyle, \color{c}) */
  uint32_t style_flags = 0;
  int8_t style_scriptlevel = 0;
  char group_color[32] = {};
  bool prev_prefix_trigger = true;

  while (p->pos < p->toks_len && !p->oom) {
    MathTok t = mp_peek(p);
    if (t.kind == MTOK_EOF)
      break;
    if (stop == STOP_RBRACE &&
        (t.kind == MTOK_RBRACE || mp_tok_is_cmd(p, t, "egroup") ||
         mp_tok_is_cmd(p, t, "endgroup")))
      break;
    if (stop == STOP_RIGHT && mp_tok_is_cmd(p, t, "right"))
      break;
    if (stop == STOP_END_ENV && mp_tok_is_cmd(p, t, "end"))
      break;
    if (stop == STOP_RBRACKET && mp_tok_is_char(p, t, ']'))
      break;
    if (stop == STOP_CELL &&
        (t.kind == MTOK_AMP || mp_tok_is_cmd(p, t, "\\") ||
         mp_tok_is_cmd(p, t, "cr") || mp_tok_is_cmd(p, t, "end") ||
         t.kind == MTOK_RBRACE))
      break;

    /* Stray closing brace outside STOP_RBRACE: ignore safely */
    if (t.kind == MTOK_RBRACE) {
      p->pos++;
      continue;
    }

    /* Group-scoped style & font switches (\rm, \bf, \it, \displaystyle, \color)
     */
    if (t.kind == MTOK_CMD) {
      const char *cn = mp_tok_str(p, t);
      size_t cl = t.len;
      /* Expand user-defined macros first so \let\foo\choose or
       * \def\c{\color{red}} work identically to native commands! */
      const MathMacro *umac = mp_find_macro(p, cn, cl);
      if (umac != nullptr) {
        p->pos++;
        (void)expand_macro(p, umac);
        continue;
      }
      if (cl == 2 && memcmp(cn, "rm", 2) == 0) {
        p->pos++;
        env.variant = MV_NORMAL;
        continue;
      }
      if (cl == 2 && memcmp(cn, "bf", 2) == 0) {
        p->pos++;
        env.variant = MV_BOLD;
        continue;
      }
      if (cl == 2 && memcmp(cn, "it", 2) == 0) {
        p->pos++;
        env.variant = MV_ITALIC;
        continue;
      }
      if (cl == 2 && memcmp(cn, "sf", 2) == 0) {
        p->pos++;
        env.variant = MV_SANS;
        continue;
      }
      if (cl == 2 && memcmp(cn, "tt", 2) == 0) {
        p->pos++;
        env.variant = MV_MONO;
        continue;
      }
      if (cl == 3 && (memcmp(cn, "cal", 3) == 0 || memcmp(cn, "scr", 3) == 0)) {
        p->pos++;
        env.variant = MV_SCRIPT;
        continue;
      }
      if (cl == 3 && memcmp(cn, "mit", 3) == 0) {
        p->pos++;
        env.variant = MV_ITALIC;
        continue;
      }
      if (cl == 12 && memcmp(cn, "displaystyle", 12) == 0) {
        p->pos++;
        env.display = true;
        style_flags = (style_flags & ~MNF_DISPLAY_FALSE) | MNF_DISPLAY_TRUE;
        continue;
      }
      if (cl == 9 && memcmp(cn, "textstyle", 9) == 0) {
        p->pos++;
        env.display = false;
        style_flags = (style_flags & ~MNF_DISPLAY_TRUE) | MNF_DISPLAY_FALSE;
        continue;
      }
      if (cl == 11 && memcmp(cn, "scriptstyle", 11) == 0) {
        p->pos++;
        env.display = false;
        style_flags |= MNF_HAS_SCRIPTLEVEL;
        style_scriptlevel = 1;
        continue;
      }
      if (cl == 17 && memcmp(cn, "scriptscriptstyle", 17) == 0) {
        p->pos++;
        env.display = false;
        style_flags |= MNF_HAS_SCRIPTLEVEL;
        style_scriptlevel = 2;
        continue;
      }
      if (cl == 5 && memcmp(cn, "color", 5) == 0) {
        p->pos++;
        char raw_c[48], safe_c[32];
        mp_read_raw_braced_str(p, raw_c, sizeof(raw_c));
        if (sanitize_css_color(raw_c, strlen(raw_c), safe_c)) {
          /* In MathJax, \color{c} applies to the rest of the current group.
           * Wrap remaining items in an mstyle! */
          if (vec.len == 0) {
            snprintf(group_color, sizeof(group_color), "%s", safe_c);
            continue;
          }
          p->depth++;
          uint32_t rest = parse_list(p, stop, env, out_tag);
          p->depth--;
          uint32_t st = mp_node_new(p, MNODE_MSTYLE);
          char attr[64];
          int n = snprintf(attr, sizeof(attr), " style=\"color:%s\"", safe_c);
          if (n > 0)
            mp_node_append_attr(p, st, attr, (size_t)n);
          mp_node_append(p, st, rest);
          nv_push(p, &vec, st);
          break;
        }
        continue;
      }

      /* Infix fraction commands (\over, \atop, \choose, \brace, \brack,
       * \above...) */
      const char *ld = nullptr, *rd = nullptr;
      bool zt = false, has_dim = false, read_delims = false;
      if (is_infix_frac_cmd(p, t, &ld, &rd, &zt, &has_dim, &read_delims)) {
        p->pos++;
        if (read_delims) {
          size_t ll = 0, rl = 0;
          bool ln = false, rn = false;
          if (read_delimiter_glyph(p, inf_ld_buf, &ll, &ln) && !ln)
            ld = inf_ld_buf;
          if (read_delimiter_glyph(p, inf_rd_buf, &rl, &rn) && !rn)
            rd = inf_rd_buf;
        }
        if (has_dim) {
          /* Read dimension token(s) */
          char raw[32] = {};
          size_t w = 0;
          if (mp_peek(p).kind == MTOK_NUM) {
            MathTok nt = mp_next(p);
            size_t cl2 = nt.len < sizeof(raw) - 4 ? nt.len : sizeof(raw) - 4;
            memcpy(raw, p->pool + nt.off, cl2);
            w = cl2;
          }
          for (int u = 0;
               u < 2 && mp_peek(p).kind == MTOK_LETTER && w + 1 < sizeof(raw);
               u++) {
            MathTok ut = mp_next(p);
            raw[w++] = p->pool[ut.off];
          }
          raw[w] = '\0';
          sanitize_tex_dim(raw, w, inf_thick_dim);
        }
        if (!has_infix) {
          left_vec = vec;
          vec = (NodeVec){};
          has_infix = true;
          inf_ld = ld;
          inf_rd = rd;
          inf_zero_thick = zt;
        }
        prev_prefix_trigger = true;
        continue;
      }

      /* Row break \\ outside an environment (e.g. inside $$ a \\ b $$) */
      if (stop == STOP_EOF &&
          (mp_tok_is_cmd(p, t, "\\") || mp_tok_is_cmd(p, t, "cr"))) {
        p->pos++;
        skip_optional_row_spacing(p);
        uint32_t br = mp_node_new(p, MNODE_MSPACE);
        mp_node_append_attr(p, br, " linebreak=\"newline\"", 20);
        nv_push(p, &vec, br);
        prev_prefix_trigger = true;
        continue;
      }
    }

    /* Leading subscript / superscript / prime with empty base (e.g. ^2 or
     * _2F_3) */
    uint32_t atom = 0;
    if (t.kind == MTOK_SUB || t.kind == MTOK_SUP || t.kind == MTOK_PRIME) {
      atom = mp_make_empty_mrow(p);
    } else {
      atom = parse_atom(p, env, out_tag, prev_prefix_trigger);
      if (atom == 0) {
        /* Either a no-op command (like \relax, \tag, \newcommand) or unknown
         * token */
        if (mp_peek(p).kind == t.kind && mp_peek(p).off == t.off &&
            t.kind != MTOK_CMD) {
          p->pos++; /* guarantee forward progress */
        }
        continue;
      }
    }

    /* Postfix modifiers: \limits, \nolimits, primes ', subscript _, superscript
     * ^ */
    uint32_t sub = 0;
    uint32_t sup = 0;
    size_t primes = 0;

    for (;;) {
      MathTok nt = mp_peek(p);
      if (mp_tok_is_cmd(p, nt, "limits")) {
        p->pos++;
        p->nodes[atom].flags |= MNF_FORCE_LIMITS;
        p->nodes[atom].flags &= ~MNF_FORCE_NOLIMITS;
        continue;
      }
      if (mp_tok_is_cmd(p, nt, "nolimits")) {
        p->pos++;
        p->nodes[atom].flags |= MNF_FORCE_NOLIMITS;
        p->nodes[atom].flags &= ~MNF_FORCE_LIMITS;
        continue;
      }
      if (nt.kind == MTOK_PRIME) {
        p->pos++;
        primes++;
        continue;
      }
      if (nt.kind == MTOK_SUB) {
        p->pos++;
        p->depth++;
        ParseEnv senv = env;
        senv.display = false;
        uint32_t s = mp_wrap_mrow_if_null(p, parse_arg(p, senv));
        p->depth--;
        if (sub == 0) {
          sub = s;
        } else {
          /* Double subscript graceful recovery: attach to combined node */
          atom = attach_scripts(p, atom, sub, sup);
          sub = s;
          sup = 0;
        }
        continue;
      }
      if (nt.kind == MTOK_SUP) {
        p->pos++;
        p->depth++;
        ParseEnv senv = env;
        senv.display = false;
        uint32_t s = mp_wrap_mrow_if_null(p, parse_arg(p, senv));
        p->depth--;
        if (sup == 0) {
          sup = s;
        } else {
          atom = attach_scripts(p, atom, sub, sup);
          sup = s;
          sub = 0;
        }
        continue;
      }
      break;
    }

    if (primes > 0) {
      const char *pg = "\xE2\x80\xB2"; /* ′ */
      if (primes == 2)
        pg = "\xE2\x80\xB3"; /* ″ */
      else if (primes == 3)
        pg = "\xE2\x80\xB4"; /* ‴ */
      else if (primes >= 4)
        pg = "\xE2\x81\x97"; /* ⁗ */
      uint32_t pmo = mp_make_leaf(p, MNODE_MO, pg, strlen(pg), 0);
      if (sup == 0) {
        sup = pmo;
      } else {
        uint32_t comb = mp_node_new(p, MNODE_MROW);
        mp_node_append(p, comb, pmo);
        mp_node_append(p, comb, sup);
        sup = comb;
      }
    }

    uint32_t final_atom = attach_scripts(p, atom, sub, sup);
    prev_prefix_trigger =
        (p->nodes[final_atom].flags & MNF_IS_PREFIX_TRIGGER) != 0;
    nv_push(p, &vec, final_atom);
  }

  uint32_t result = 0;
  if (has_infix) {
    uint32_t num = nv_to_node(p, &left_vec);
    uint32_t den = nv_to_node(p, &vec);
    uint32_t fr = mp_node_new(p, MNODE_MFRAC);
    if (inf_zero_thick)
      p->nodes[fr].flags |= MNF_LINETHICK_ZERO;
    else if (inf_thick_dim[0] != '\0') {
      if (strcmp(inf_thick_dim, "0em") == 0 ||
          strcmp(inf_thick_dim, "0pt") == 0 ||
          strcmp(inf_thick_dim, "0px") == 0) {
        p->nodes[fr].flags |= MNF_LINETHICK_ZERO;
      } else {
        char a[64];
        int n = snprintf(a, sizeof(a), " linethickness=\"%s\"", inf_thick_dim);
        if (n > 0)
          mp_node_append_attr(p, fr, a, (size_t)n);
      }
    }
    mp_node_append(p, fr, num);
    mp_node_append(p, fr, den);
    if (inf_ld != nullptr || inf_rd != nullptr) {
      uint32_t wrap = mp_node_new(p, MNODE_MROW);
      p->nodes[wrap].flags |= MNF_KEEP_MROW;
      if (inf_ld != nullptr)
        mp_node_append(
            p, wrap,
            mp_make_leaf(p, MNODE_MO, inf_ld, strlen(inf_ld),
                         MNF_FENCE | MNF_STRETCHY_TRUE | MNF_SYMMETRIC));
      mp_node_append(p, wrap, fr);
      if (inf_rd != nullptr)
        mp_node_append(
            p, wrap,
            mp_make_leaf(p, MNODE_MO, inf_rd, strlen(inf_rd),
                         MNF_FENCE | MNF_STRETCHY_TRUE | MNF_SYMMETRIC));
      result = wrap;
    } else {
      result = fr;
    }
    free(left_vec.items);
  } else {
    result = nv_to_node(p, &vec);
  }
  free(vec.items);

  if (style_flags != 0 || group_color[0] != '\0') {
    uint32_t st = mp_node_new(p, MNODE_MSTYLE);
    p->nodes[st].flags |= style_flags;
    p->nodes[st].scriptlevel = style_scriptlevel;
    if (group_color[0] != '\0') {
      char attr[64];
      int n = snprintf(attr, sizeof(attr), " style=\"color:%s\"", group_color);
      if (n > 0)
        mp_node_append_attr(p, st, attr, (size_t)n);
    }
    mp_node_append(p, st, result);
    result = st;
  }

  return result;
}

/* ---- MathML Core Serializer ---- */

static int mbuf_append(MmdocBuf *out, const char *s, size_t len) {
  if (len == 0)
    return 0;
  if (out->len + len >= out->cap && mmdoc_buf_reserve(out, len) != 0)
    return -1;
  memcpy(out->data + out->len, s, len);
  out->len += len;
  out->data[out->len] = '\0';
  return 0;
}

static int mbuf_append_escaped(MmdocBuf *out, const char *s, size_t len) {
  size_t run = 0;
  for (size_t i = 0; i < len; i++) {
    const char *ent = nullptr;
    size_t el = 0;
    switch (s[i]) {
    case '&':
      ent = "&amp;";
      el = 5;
      break;
    case '<':
      ent = "&lt;";
      el = 4;
      break;
    case '>':
      ent = "&gt;";
      el = 4;
      break;
    case '"':
      ent = "&quot;";
      el = 6;
      break;
    default:
      break;
    }
    if (ent != nullptr) {
      if (i > run && mbuf_append(out, s + run, i - run) != 0)
        return -1;
      if (mbuf_append(out, ent, el) != 0)
        return -1;
      run = i + 1;
    }
  }
  if (len > run && mbuf_append(out, s + run, len - run) != 0)
    return -1;
  return 0;
}

static const char *node_tag_name(MathNodeKind k) {
  switch (k) {
  case MNODE_MROW:
    return "mrow";
  case MNODE_MI:
    return "mi";
  case MNODE_MN:
    return "mn";
  case MNODE_MO:
    return "mo";
  case MNODE_MTEXT:
    return "mtext";
  case MNODE_MSPACE:
    return "mspace";
  case MNODE_MFRAC:
    return "mfrac";
  case MNODE_MSQRT:
    return "msqrt";
  case MNODE_MROOT:
    return "mroot";
  case MNODE_MSUB:
    return "msub";
  case MNODE_MSUP:
    return "msup";
  case MNODE_MSUBSUP:
    return "msubsup";
  case MNODE_MUNDER:
    return "munder";
  case MNODE_MOVER:
    return "mover";
  case MNODE_MUNDEROVER:
    return "munderover";
  case MNODE_MMULTISCRIPTS:
    return "mmultiscripts";
  case MNODE_MPRESCRIPTS:
    return "mprescripts";
  case MNODE_MTABLE:
    return "mtable";
  case MNODE_MTR:
    return "mtr";
  case MNODE_MTD:
    return "mtd";
  case MNODE_MSTYLE:
    return "mstyle";
  case MNODE_MPADDED:
    return "mpadded";
  case MNODE_MPHANTOM:
    return "mphantom";
  case MNODE_MERROR:
    return "merror";
  default:
    return "mrow";
  }
}

static int serialize_node(const MathParser *p, uint32_t id, MmdocBuf *out,
                          size_t depth) {
  if (id == 0 || depth > MATH_MAX_DEPTH + 16)
    return 0;
  const MathNode *n = &p->nodes[id];

  /* Unwrap redundant single-child plain <mrow> */
  if (n->kind == MNODE_MROW && n->attr_len == 0 &&
      !(n->flags & MNF_KEEP_MROW) && n->first_child != 0 &&
      p->nodes[n->first_child].next_sibling == 0) {
    return serialize_node(p, n->first_child, out, depth + 1);
  }

  const char *tag = node_tag_name(n->kind);
  size_t tlen = strlen(tag);
  if (mbuf_append(out, "<", 1) != 0 || mbuf_append(out, tag, tlen) != 0)
    return -1;

  /* Emit structured attributes */
  if ((n->flags & MNF_NORMAL_VARIANT) && n->kind == MNODE_MI) {
    /* MathML Core only needs mathvariant="normal" on single-char <mi>,
     * multi-char <mi> is already normal upright by spec */
    size_t step = 0;
    if (n->text_len > 0)
      utf8_decode(p->pool + n->text_off, n->text_len, &step);
    if (step == n->text_len &&
        mbuf_append(out, " mathvariant=\"normal\"", 21) != 0)
      return -1;
  }
  if (n->flags & MNF_STRETCHY_TRUE) {
    if (mbuf_append(out, " stretchy=\"true\"", 16) != 0)
      return -1;
  } else if (n->flags & MNF_STRETCHY_FALSE) {
    if (mbuf_append(out, " stretchy=\"false\"", 17) != 0)
      return -1;
  }
  if ((n->flags & MNF_SYMMETRIC) && n->kind == MNODE_MO) {
    if (mbuf_append(out, " symmetric=\"true\"", 17) != 0)
      return -1;
  }
  if ((n->flags & MNF_LARGEOP) && n->kind == MNODE_MO) {
    if (mbuf_append(out, " largeop=\"true\"", 15) != 0)
      return -1;
  }
  if ((n->flags & MNF_MOVABLE_LIMITS) && !(n->flags & MNF_FORCE_LIMITS) &&
      !(n->flags & MNF_FORCE_NOLIMITS) &&
      (n->kind == MNODE_MO || n->kind == MNODE_MI)) {
    if (mbuf_append(out, " movablelimits=\"true\"", 21) != 0)
      return -1;
  }
  if ((n->flags & MNF_FORM_PREFIX) && n->kind == MNODE_MO) {
    if (mbuf_append(out, " form=\"prefix\"", 14) != 0)
      return -1;
  }
  if ((n->flags & MNF_ACCENT) && n->kind == MNODE_MOVER) {
    if (mbuf_append(out, " accent=\"true\"", 14) != 0)
      return -1;
  }
  if ((n->flags & MNF_ACCENT) && n->kind == MNODE_MUNDER) {
    if (mbuf_append(out, " accentunder=\"true\"", 19) != 0)
      return -1;
  }
  if (n->flags & MNF_LINETHICK_ZERO) {
    if (mbuf_append(out, " linethickness=\"0\"", 18) != 0)
      return -1;
  }
  if (n->flags & MNF_DISPLAY_TRUE) {
    if (mbuf_append(out, " displaystyle=\"true\"", 20) != 0)
      return -1;
  } else if (n->flags & MNF_DISPLAY_FALSE) {
    if (mbuf_append(out, " displaystyle=\"false\"", 21) != 0)
      return -1;
  }
  if (n->flags & MNF_HAS_SCRIPTLEVEL) {
    char sl[32];
    int sn =
        snprintf(sl, sizeof(sl), " scriptlevel=\"%d\"", (int)n->scriptlevel);
    if (sn > 0 && mbuf_append(out, sl, (size_t)sn) != 0)
      return -1;
  }
  if (n->attr_len > 0 &&
      mbuf_append(out, p->pool + n->attr_off, n->attr_len) != 0)
    return -1;

  /* Empty elements (mspace, mprescripts) -> explicit close tag for HTML5
   * compatibility */
  if (mbuf_append(out, ">", 1) != 0)
    return -1;

  if (n->text_len > 0) {
    if (mbuf_append_escaped(out, p->pool + n->text_off, n->text_len) != 0)
      return -1;
  } else {
    for (uint32_t c = n->first_child; c != 0; c = p->nodes[c].next_sibling) {
      if (serialize_node(p, c, out, depth + 1) != 0)
        return -1;
    }
  }

  if (mbuf_append(out, "</", 2) != 0 || mbuf_append(out, tag, tlen) != 0 ||
      mbuf_append(out, ">", 1) != 0)
    return -1;
  return 0;
}

/* ---- Public API ---- */

int mmdoc_render_math(MmdocBuf *out, const char *tex, size_t tex_len,
                      bool display) {
  MathParser p = {.display = display};
  /* Node 0 is null sentinel */
  (void)mp_node_new(&p, MNODE_NONE);
  if (p.oom) {
    free(p.pool);
    free(p.nodes);
    return -1;
  }

  mp_tokenize(&p, tex, tex_len);

  uint32_t root = 0;
  uint32_t tag = 0;
  if (!p.oom) {
    ParseEnv env = {
        .variant = MV_DEFAULT, .in_text = false, .display = display};
    root = parse_list(&p, STOP_EOF, env, &tag);
    if (tag != 0 && root != 0) {
      uint32_t tbl = mp_node_new(&p, MNODE_MTABLE);
      mp_node_append_attr(&p, tbl, " class=\"mmdoc-math-tagged\"", 26);
      uint32_t tr = mp_node_new(&p, MNODE_MTR);
      uint32_t td1 = mp_node_new(&p, MNODE_MTD);
      mp_node_append(&p, td1, root);
      uint32_t td2 = mp_node_new(&p, MNODE_MTD);
      mp_node_append_attr(&p, td2, " class=\"mmdoc-math-tag\"", 23);
      mp_node_append(&p, td2, tag);
      mp_node_append(&p, tr, td1);
      mp_node_append(&p, tr, td2);
      mp_node_append(&p, tbl, tr);
      root = tbl;
    }
  }

  int rc = 0;
  if (p.oom) {
    rc = -1;
  } else {
    const char *open = display ? "<math display=\"block\">" : "<math>";
    if (mbuf_append(out, open, strlen(open)) != 0)
      rc = -1;
    /* Emit children directly if root is a plain mrow */
    if (rc == 0 && root != 0) {
      const MathNode *rn = &p.nodes[root];
      if (rn->kind == MNODE_MROW && rn->attr_len == 0 &&
          !(rn->flags & MNF_KEEP_MROW)) {
        for (uint32_t c = rn->first_child; c != 0 && rc == 0;
             c = p.nodes[c].next_sibling) {
          rc = serialize_node(&p, c, out, 0);
        }
      } else {
        rc = serialize_node(&p, root, out, 0);
      }
    }
    if (rc == 0 && mbuf_append(out, "</math>", 7) != 0)
      rc = -1;
  }

  free(p.pool);
  free(p.nodes);
  free(p.toks);
  free(p.mtoks);
  return rc;
}
