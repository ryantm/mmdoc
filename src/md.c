/* SPDX-License-Identifier: CC0-1.0 */
#include "md.h"
#include "fast_scan.h"
#include "md_tables.h"
#include <ctype.h>
#include <stdckdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* ---- Portable helpers (zero GNU-only dependencies) ---- */

static inline bool is_ascii_punct(unsigned char c) {
  return (c >= '!' && c <= '/') || (c >= ':' && c <= '@') ||
         (c >= '[' && c <= '`') || (c >= '{' && c <= '~');
}

static inline bool is_ws(unsigned char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' ||
         c == '\v';
}

static const char *md_memmem(const char *hay, size_t hlen, const char *needle,
                             size_t nlen) {
  if (nlen == 0)
    return hay;
  if (hlen < nlen)
    return nullptr;
  const char *p = hay;
  const char *end = hay + hlen - nlen + 1;
  while (p < end) {
    const char *hit = memchr(p, needle[0], (size_t)(end - p));
    if (hit == nullptr)
      return nullptr;
    if (memcmp(hit, needle, nlen) == 0)
      return hit;
    p = hit + 1;
  }
  return nullptr;
}

static int md_strncasecmp(const char *a, const char *b, size_t n) {
  for (size_t i = 0; i < n; i++) {
    unsigned char ca = (unsigned char)a[i];
    unsigned char cb = (unsigned char)b[i];
    if (ca >= 'A' && ca <= 'Z')
      ca = (unsigned char)(ca - 'A' + 'a');
    if (cb >= 'A' && cb <= 'Z')
      cb = (unsigned char)(cb - 'A' + 'a');
    if (ca != cb)
      return (int)ca - (int)cb;
  }
  return 0;
}

/* ---- Bump allocators ---- */

static uint32_t pool_alloc(MdDoc *doc, size_t len) {
  size_t need = 0;
  if (ckd_add(&need, doc->pool_len, len) || ckd_add(&need, need, 1) ||
      need > UINT32_MAX) {
    doc->parse_error = true;
    return UINT32_MAX;
  }
  if (need > doc->pool_cap) {
    size_t nc = doc->pool_cap == 0 ? 1024 : doc->pool_cap;
    while (nc < need) {
      if (ckd_mul(&nc, nc, 2)) {
        nc = need;
        break;
      }
    }
    char *next = realloc(doc->pool, nc);
    if (next == nullptr) {
      doc->parse_error = true;
      return UINT32_MAX;
    }
    doc->pool = next;
    doc->pool_cap = nc;
  }
  uint32_t off = (uint32_t)doc->pool_len;
  doc->pool_len += len + 1;
  doc->pool[off + len] = '\0';
  return off;
}

static uint32_t pool_copy(MdDoc *doc, const char *s, size_t len) {
  bool from_pool =
      (doc->pool != nullptr && s >= doc->pool && s < doc->pool + doc->pool_cap);
  size_t rel = from_pool ? (size_t)(s - doc->pool) : 0;
  uint32_t off = pool_alloc(doc, len);
  if (off == UINT32_MAX)
    return UINT32_MAX;
  if (from_pool)
    s = doc->pool + rel;
  if (len > 0)
    memcpy(doc->pool + off, s, len);
  return off;
}

static uint32_t node_new(MdDoc *doc, MdNodeType type) {
  if (doc->nodes_len == doc->nodes_cap) {
    uint32_t nc = 128;
    if (doc->nodes_cap != 0 && ckd_mul(&nc, doc->nodes_cap, 2)) {
      doc->parse_error = true;
      return 0;
    }
    size_t bytes = 0;
    if (ckd_mul(&bytes, (size_t)nc, sizeof(*doc->nodes))) {
      doc->parse_error = true;
      return 0;
    }
    MdNode *next = realloc(doc->nodes, bytes);
    if (next == nullptr) {
      doc->parse_error = true;
      return 0;
    }
    doc->nodes = next;
    doc->nodes_cap = nc;
  }
  uint32_t id = doc->nodes_len++;
  doc->nodes[id] = (MdNode){.type = type};
  return id;
}

static inline void node_append(MdDoc *doc, uint32_t parent, uint32_t child) {
  MdNode *p = &doc->nodes[parent];
  doc->nodes[child].next_sibling = 0;
  if (p->last_child == 0) {
    p->first_child = child;
    p->last_child = child;
  } else {
    doc->nodes[p->last_child].next_sibling = child;
    p->last_child = child;
  }
}

static int add_extra(MdDoc *doc, uint32_t node_id, uint32_t str_off,
                     uint32_t str_len, bool str_in_pool, int32_t num) {
  if (doc->extras_len == doc->extras_cap) {
    uint32_t nc = 16;
    if (doc->extras_cap != 0 && ckd_mul(&nc, doc->extras_cap, 2)) {
      doc->parse_error = true;
      return -1;
    }
    size_t bytes = 0;
    if (ckd_mul(&bytes, (size_t)nc, sizeof(*doc->extras))) {
      doc->parse_error = true;
      return -1;
    }
    MdExtra *next = realloc(doc->extras, bytes);
    if (next == nullptr) {
      doc->parse_error = true;
      return -1;
    }
    doc->extras = next;
    doc->extras_cap = nc;
  }
  MdExtra *e = &doc->extras[doc->extras_len++];
  e->node_id = node_id;
  e->str_off = str_off;
  e->str_len = str_len;
  e->str_in_pool = str_in_pool;
  e->num = num;
  doc->nodes[node_id].flags |= MD_F_HAS_EXTRA;
  return 0;
}

const MdExtra *md_find_extra(const MdDoc *doc, uint32_t node_id) {
  if (doc == nullptr || doc->nodes == nullptr || node_id >= doc->nodes_len)
    return nullptr;
  if (!(doc->nodes[node_id].flags & MD_F_HAS_EXTRA))
    return nullptr;
  for (uint32_t i = 0; i < doc->extras_len; i++) {
    if (doc->extras[i].node_id == node_id)
      return &doc->extras[i];
  }
  return nullptr;
}

static constexpr size_t MAX_ANCHOR_LEN = 1024;

static int record_anchor(MdDoc *doc, const char *hash_anchor, size_t len,
                         const char *file_path) {
  if (len <= 1)
    return 0;
  if (len >= MAX_ANCHOR_LEN) {
    fprintf(stderr, "Anchor in %s exceeds %zu bytes.\n",
            file_path ? file_path : "<input>", MAX_ANCHOR_LEN - 1);
    doc->anchor_overflow = true;
    return -1;
  }
  if (doc->anchors.used == doc->anchors.size) {
    size_t ns = 16;
    if (doc->anchors.size != 0 && ckd_mul(&ns, doc->anchors.size, 2)) {
      doc->parse_error = true;
      return -1;
    }
    size_t bytes = 0;
    if (ckd_mul(&bytes, ns, sizeof(*doc->anchors.array))) {
      doc->parse_error = true;
      return -1;
    }
    char **next = realloc(doc->anchors.array, bytes);
    if (next == nullptr) {
      doc->parse_error = true;
      return -1;
    }
    doc->anchors.array = next;
    doc->anchors.size = ns;
  }
  char *copy = strndup(hash_anchor, len);
  if (copy == nullptr) {
    doc->parse_error = true;
    return -1;
  }
  doc->anchors.array[doc->anchors.used++] = copy;
  return 0;
}

/* ---- UTF-8, Unicode classification & full case folding ---- */

static size_t encode_utf8(uint32_t cp, char out[4]) {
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

static uint32_t decode_utf8_next(const char *p, const char *end,
                                 size_t *step_out) {
  if (p >= end) {
    if (step_out)
      *step_out = 0;
    return ' ';
  }
  unsigned char b0 = (unsigned char)p[0];
  if (b0 < 0x80) {
    if (step_out)
      *step_out = 1;
    return b0;
  }
  if ((b0 & 0xE0) == 0xC0 && p + 1 < end &&
      ((unsigned char)p[1] & 0xC0) == 0x80) {
    if (step_out)
      *step_out = 2;
    return ((uint32_t)(b0 & 0x1F) << 6) | ((uint32_t)p[1] & 0x3F);
  }
  if ((b0 & 0xF0) == 0xE0 && p + 2 < end &&
      ((unsigned char)p[1] & 0xC0) == 0x80 &&
      ((unsigned char)p[2] & 0xC0) == 0x80) {
    if (step_out)
      *step_out = 3;
    return ((uint32_t)(b0 & 0x0F) << 12) | (((uint32_t)p[1] & 0x3F) << 6) |
           ((uint32_t)p[2] & 0x3F);
  }
  if ((b0 & 0xF8) == 0xF0 && p + 3 < end &&
      ((unsigned char)p[1] & 0xC0) == 0x80 &&
      ((unsigned char)p[2] & 0xC0) == 0x80 &&
      ((unsigned char)p[3] & 0xC0) == 0x80) {
    if (step_out)
      *step_out = 4;
    return ((uint32_t)(b0 & 0x07) << 18) | (((uint32_t)p[1] & 0x3F) << 12) |
           (((uint32_t)p[2] & 0x3F) << 6) | ((uint32_t)p[3] & 0x3F);
  }
  if (step_out)
    *step_out = 1;
  return 0xFFFD;
}

static uint32_t decode_utf8_prev(const char *start, const char *p) {
  if (p <= start)
    return ' ';
  const char *q = p - 1;
  if ((unsigned char)*q < 0x80)
    return (unsigned char)*q;
  size_t back = 0;
  while (q > start && ((unsigned char)*q & 0xC0) == 0x80 && back < 3) {
    q--;
    back++;
  }
  size_t step = 0;
  uint32_t cp = decode_utf8_next(q, p, &step);
  return (q + step == p) ? cp : 0xFFFD;
}

static bool is_unicode_ws(uint32_t cp) {
  if (cp < 0x80)
    return is_ws((unsigned char)cp);
  return cp == 0x00A0 || cp == 0x1680 || (cp >= 0x2000 && cp <= 0x200A) ||
         cp == 0x202F || cp == 0x205F || cp == 0x3000;
}

static bool is_unicode_punct(uint32_t cp) {
  if (cp < 0x80)
    return is_ascii_punct((unsigned char)cp);
  size_t lo = 0;
  size_t hi = sizeof(unicode_ps_ranges) / sizeof(unicode_ps_ranges[0]);
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (cp < unicode_ps_ranges[mid].lo)
      hi = mid;
    else if (cp > unicode_ps_ranges[mid].hi)
      lo = mid + 1;
    else
      return true;
  }
  return false;
}

static size_t casefold_cp_utf8(uint32_t cp, char out[12]) {
  if (cp < 0x80) {
    if (cp >= 'A' && cp <= 'Z')
      cp = cp - 'A' + 'a';
    out[0] = (char)cp;
    return 1;
  }
  size_t lo = 0;
  size_t hi = sizeof(unicode_cf_ranges) / sizeof(unicode_cf_ranges[0]);
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (cp < unicode_cf_ranges[mid].lo)
      hi = mid;
    else if (cp > unicode_cf_ranges[mid].hi)
      lo = mid + 1;
    else {
      if ((cp - unicode_cf_ranges[mid].lo) % unicode_cf_ranges[mid].step == 0)
        cp = (uint32_t)((int32_t)cp + unicode_cf_ranges[mid].delta);
      return encode_utf8(cp, out);
    }
  }
  lo = 0;
  hi = sizeof(unicode_cf_multi) / sizeof(unicode_cf_multi[0]);
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (cp < unicode_cf_multi[mid].cp)
      hi = mid;
    else if (cp > unicode_cf_multi[mid].cp)
      lo = mid + 1;
    else {
      size_t ulen = strlen(unicode_cf_multi[mid].utf8);
      memcpy(out, unicode_cf_multi[mid].utf8, ulen);
      return ulen;
    }
  }
  return encode_utf8(cp, out);
}

/* ---- Link reference definition table ---- */

static constexpr uint64_t FNV1A_OFFSET = UINT64_C(1469598103934665603);
static constexpr uint64_t FNV1A_PRIME = UINT64_C(1099511628211);

static uint64_t fnv1a_norm(const char *s, size_t len) {
  uint64_t h = FNV1A_OFFSET;
  size_t i = 0;
  while (i < len && is_ws((unsigned char)s[i]))
    i++;
  size_t end = len;
  while (end > i && is_ws((unsigned char)s[end - 1]))
    end--;
  bool in_ws = false;
  while (i < end) {
    unsigned char c = (unsigned char)s[i];
    if (is_ws(c)) {
      if (!in_ws) {
        h ^= ' ';
        h *= FNV1A_PRIME;
        in_ws = true;
      }
      i++;
    } else if (c < 0x80) {
      if (c >= 'A' && c <= 'Z')
        c = (unsigned char)(c - 'A' + 'a');
      h ^= c;
      h *= FNV1A_PRIME;
      in_ws = false;
      i++;
    } else {
      size_t step = 0;
      uint32_t cp = decode_utf8_next(s + i, s + end, &step);
      char fbuf[12];
      size_t flen = casefold_cp_utf8(cp, fbuf);
      for (size_t k = 0; k < flen; k++) {
        h ^= (unsigned char)fbuf[k];
        h *= FNV1A_PRIME;
      }
      in_ws = false;
      i += step;
    }
  }
  return h;
}

static uint32_t normalize_label_to_pool(MdDoc *doc, const char *s, size_t len,
                                        uint32_t *out_len) {
  size_t i = 0;
  while (i < len && is_ws((unsigned char)s[i]))
    i++;
  size_t end = len;
  while (end > i && is_ws((unsigned char)s[end - 1]))
    end--;
  if (i >= end) {
    *out_len = 0;
    return 0;
  }
  bool has_non_ascii = false;
  for (size_t k = i; k < end; k++) {
    if ((unsigned char)s[k] >= 0x80) {
      has_non_ascii = true;
      break;
    }
  }
  size_t alloc_len = has_non_ascii ? (end - i) * 3 : (end - i);
  uint32_t off = pool_alloc(doc, alloc_len);
  if (off == UINT32_MAX)
    return UINT32_MAX;
  char *dst = doc->pool + off;
  size_t w = 0;
  bool in_ws = false;
  while (i < end) {
    unsigned char c = (unsigned char)s[i];
    if (is_ws(c)) {
      if (!in_ws) {
        dst[w++] = ' ';
        in_ws = true;
      }
      i++;
    } else if (c < 0x80) {
      if (c >= 'A' && c <= 'Z')
        c = (unsigned char)(c - 'A' + 'a');
      dst[w++] = (char)c;
      in_ws = false;
      i++;
    } else {
      size_t step = 0;
      uint32_t cp = decode_utf8_next(s + i, s + end, &step);
      char fbuf[12];
      size_t flen = casefold_cp_utf8(cp, fbuf);
      memcpy(dst + w, fbuf, flen);
      w += flen;
      in_ws = false;
      i += step;
    }
  }
  dst[w] = '\0';
  *out_len = (uint32_t)w;
  return off;
}

static bool ref_label_eq_norm(const char *norm, size_t nlen, const char *raw,
                              size_t rlen) {
  size_t i = 0;
  while (i < rlen && is_ws((unsigned char)raw[i]))
    i++;
  size_t end = rlen;
  while (end > i && is_ws((unsigned char)raw[end - 1]))
    end--;
  size_t ni = 0;
  bool in_ws = false;
  while (i < end) {
    unsigned char c = (unsigned char)raw[i];
    if (is_ws(c)) {
      if (!in_ws) {
        if (ni >= nlen || norm[ni++] != ' ')
          return false;
        in_ws = true;
      }
      i++;
    } else if (c < 0x80) {
      if (c >= 'A' && c <= 'Z')
        c = (unsigned char)(c - 'A' + 'a');
      if (ni >= nlen || (unsigned char)norm[ni++] != c)
        return false;
      in_ws = false;
      i++;
    } else {
      size_t step = 0;
      uint32_t cp = decode_utf8_next(raw + i, raw + end, &step);
      char fbuf[12];
      size_t flen = casefold_cp_utf8(cp, fbuf);
      if (ni + flen > nlen || memcmp(norm + ni, fbuf, flen) != 0)
        return false;
      ni += flen;
      in_ws = false;
      i += step;
    }
  }
  return ni == nlen;
}

static int ref_table_grow(MdDoc *doc) {
  uint32_t nc = 32;
  if (doc->refs_cap != 0 && ckd_mul(&nc, doc->refs_cap, 2))
    return -1;
  MdRefDef *nt = calloc(nc, sizeof(*nt));
  if (nt == nullptr)
    return -1;
  uint32_t mask = nc - 1;
  for (uint32_t i = 0; i < doc->refs_cap; i++) {
    if (doc->refs[i].label_len == 0)
      continue;
    uint32_t slot = (uint32_t)(doc->refs[i].hash & mask);
    while (nt[slot].label_len != 0)
      slot = (slot + 1) & mask;
    nt[slot] = doc->refs[i];
  }
  free(doc->refs);
  doc->refs = nt;
  doc->refs_cap = nc;
  return 0;
}

static void ref_table_insert(MdDoc *doc, const char *label, size_t label_len,
                             uint32_t url_off, uint32_t url_len,
                             bool url_in_pool, uint32_t title_off,
                             uint32_t title_len, bool title_in_pool) {
  if (doc->refs_cap == 0 || (doc->refs_used + 1) * 2 >= doc->refs_cap) {
    if (ref_table_grow(doc) != 0) {
      doc->parse_error = true;
      return;
    }
  }
  uint64_t h = fnv1a_norm(label, label_len);
  uint32_t mask = doc->refs_cap - 1;
  uint32_t slot = (uint32_t)(h & mask);
  while (doc->refs[slot].label_len != 0) {
    if (doc->refs[slot].hash == h &&
        ref_label_eq_norm(doc->pool + doc->refs[slot].label_off,
                          doc->refs[slot].label_len, label, label_len)) {
      return; /* First definition wins per CommonMark. */
    }
    slot = (slot + 1) & mask;
  }
  uint32_t norm_len = 0;
  uint32_t norm_off = normalize_label_to_pool(doc, label, label_len, &norm_len);
  if (norm_off == UINT32_MAX) {
    doc->parse_error = true;
    return;
  }
  if (norm_len == 0)
    return;
  doc->refs[slot].label_off = norm_off;
  doc->refs[slot].label_len = norm_len;
  doc->refs[slot].url_off = url_off;
  doc->refs[slot].url_len = url_len;
  doc->refs[slot].url_in_pool = url_in_pool;
  doc->refs[slot].title_off = title_off;
  doc->refs[slot].title_len = title_len;
  doc->refs[slot].title_in_pool = title_in_pool;
  doc->refs[slot].hash = h;
  doc->refs_used++;
}

static const MdRefDef *ref_table_find(const MdDoc *doc, const char *label,
                                      size_t label_len) {
  if (doc->refs_used == 0 || label_len == 0 || label_len > 999)
    return nullptr;
  uint64_t h = fnv1a_norm(label, label_len);
  uint32_t mask = doc->refs_cap - 1;
  uint32_t slot = (uint32_t)(h & mask);
  while (doc->refs[slot].label_len != 0) {
    if (doc->refs[slot].hash == h &&
        ref_label_eq_norm(doc->pool + doc->refs[slot].label_off,
                          doc->refs[slot].label_len, label, label_len)) {
      return &doc->refs[slot];
    }
    slot = (slot + 1) & mask;
  }
  return nullptr;
}

/* ---- HTML5 named/numeric entity decoding ---- */

static size_t decode_entity(const char *s, size_t len, char out[8],
                            size_t *out_len) {
  if (len < 3 || s[0] != '&')
    return 0;
  if (s[1] == '#') {
    size_t i = 2;
    uint32_t cp = 0;
    if (i < len && (s[i] == 'x' || s[i] == 'X')) {
      i++;
      size_t digits = 0;
      while (i < len && isxdigit((unsigned char)s[i]) && digits < 7) {
        unsigned char c = (unsigned char)s[i++];
        uint32_t v = (c >= '0' && c <= '9')   ? (uint32_t)(c - '0')
                     : (c >= 'a' && c <= 'f') ? (uint32_t)(c - 'a' + 10)
                                              : (uint32_t)(c - 'A' + 10);
        cp = (cp << 4) | v;
        digits++;
      }
      if (digits == 0 || digits > 6 || i >= len || s[i] != ';')
        return 0;
      *out_len = encode_utf8(cp, out);
      return i + 1;
    } else {
      size_t digits = 0;
      while (i < len && isdigit((unsigned char)s[i]) && digits < 8) {
        cp = cp * 10 + (uint32_t)(s[i++] - '0');
        digits++;
      }
      if (digits == 0 || digits > 7 || i >= len || s[i] != ';')
        return 0;
      *out_len = encode_utf8(cp, out);
      return i + 1;
    }
  }
  size_t i = 1;
  while (i < len && i < 32 && isalnum((unsigned char)s[i]))
    i++;
  if (i <= 1 || i >= len || s[i] != ';')
    return 0;
  size_t nlen = i - 1;
  size_t lo = 0;
  size_t hi = sizeof(named_entities) / sizeof(named_entities[0]);
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    const char *en = named_entities[mid].name;
    size_t el = strlen(en);
    size_t ml = nlen < el ? nlen : el;
    int cmp = memcmp(s + 1, en, ml);
    if (cmp == 0) {
      if (nlen == el) {
        size_t ulen = strlen(named_entities[mid].utf8);
        memcpy(out, named_entities[mid].utf8, ulen);
        *out_len = ulen;
        return i + 1;
      }
      cmp = nlen < el ? -1 : 1;
    }
    if (cmp < 0)
      hi = mid;
    else
      lo = mid + 1;
  }
  return 0;
}

static uint32_t unescape_slice(MdDoc *doc, const char *s, size_t len,
                               uint32_t *out_len, bool *in_pool) {
  if (!mmdoc_has_unescape_special(s, len)) {
    if (s >= doc->src && s <= doc->src + doc->src_len) {
      *out_len = (uint32_t)len;
      *in_pool = false;
      return (uint32_t)(s - doc->src);
    }
    uint32_t off = pool_copy(doc, s, len);
    if (off == UINT32_MAX) {
      *out_len = 0;
      *in_pool = true;
      return 0;
    }
    *out_len = (uint32_t)len;
    *in_pool = true;
    return off;
  }
  bool from_pool =
      (doc->pool != nullptr && s >= doc->pool && s < doc->pool + doc->pool_cap);
  size_t rel = from_pool ? (size_t)(s - doc->pool) : 0;
  uint32_t off = pool_alloc(doc, len);
  if (off == UINT32_MAX) {
    *out_len = 0;
    *in_pool = true;
    return 0;
  }
  if (from_pool)
    s = doc->pool + rel;
  char *dst = doc->pool + off;
  size_t w = 0;
  for (size_t i = 0; i < len;) {
    if (s[i] == '\\' && i + 1 < len &&
        is_ascii_punct((unsigned char)s[i + 1])) {
      dst[w++] = s[i + 1];
      i += 2;
    } else if (s[i] == '&') {
      char ubuf[8];
      size_t ulen = 0;
      size_t consumed = decode_entity(s + i, len - i, ubuf, &ulen);
      if (consumed > 0) {
        memcpy(dst + w, ubuf, ulen);
        w += ulen;
        i += consumed;
      } else {
        dst[w++] = s[i++];
      }
    } else {
      dst[w++] = s[i++];
    }
  }
  dst[w] = '\0';
  *out_len = (uint32_t)w;
  *in_pool = true;
  return off;
}

/* ---- Inline Parser (strictly O(n) with bracket & delimiter stacks) ---- */

static const char *parse_inline_link_dest(MdDoc *doc, const char *p,
                                          const char *end, uint32_t *url_off,
                                          uint32_t *url_len, bool *url_in_pool,
                                          uint32_t *title_off,
                                          uint32_t *title_len,
                                          bool *title_in_pool) {
  *url_off = 0;
  *url_len = 0;
  *url_in_pool = false;
  *title_off = 0;
  *title_len = 0;
  *title_in_pool = false;

  while (p < end && is_ws((unsigned char)*p))
    p++;
  if (p >= end)
    return nullptr;

  const char *u_start = p;
  const char *u_end = p;
  if (*p == ')') {
    return p + 1;
  } else if (*p == '<') {
    p++;
    u_start = p;
    while (p < end && *p != '>' && *p != '\n' && *p != '\r') {
      if (*p == '\\' && p + 1 < end && p[1] != '\n' && p[1] != '\r')
        p += 2;
      else if (*p == '<')
        return nullptr;
      else
        p++;
    }
    if (p >= end || *p != '>')
      return nullptr;
    u_end = p;
    p++;
  } else {
    int parens = 0;
    u_start = p;
    while (p < end && !is_ws((unsigned char)*p)) {
      if (*p == '\\' && p + 1 < end && is_ascii_punct((unsigned char)p[1])) {
        p += 2;
      } else if (*p == '(') {
        parens++;
        if (parens > 32)
          return nullptr;
        p++;
      } else if (*p == ')') {
        if (parens == 0)
          break;
        parens--;
        p++;
      } else if ((unsigned char)*p < 0x20 || *p == 0x7f) {
        return nullptr;
      } else {
        p++;
      }
    }
    if (parens != 0)
      return nullptr;
    u_end = p;
  }

  const char *ws_start = p;
  while (p < end && is_ws((unsigned char)*p))
    p++;
  const char *t_start = nullptr, *t_end = nullptr;
  if (p < end && *p != ')') {
    if (p == ws_start)
      return nullptr;
    char quote = *p;
    char close_q = (quote == '"')    ? '"'
                   : (quote == '\'') ? '\''
                   : (quote == '(')  ? ')'
                                     : 0;
    if (close_q == 0)
      return nullptr;
    p++;
    t_start = p;
    while (p < end && *p != close_q) {
      if (*p == '\\' && p + 1 < end)
        p += 2;
      else if (quote == '(' && *p == '(')
        return nullptr;
      else
        p++;
    }
    if (p >= end || *p != close_q)
      return nullptr;
    t_end = p;
    p++;
    while (p < end && is_ws((unsigned char)*p))
      p++;
  }
  if (p >= end || *p != ')')
    return nullptr;

  *url_off = unescape_slice(doc, u_start, (size_t)(u_end - u_start), url_len,
                            url_in_pool);
  if (t_start != nullptr) {
    *title_off = unescape_slice(doc, t_start, (size_t)(t_end - t_start),
                                title_len, title_in_pool);
  }
  return p + 1;
}

static size_t match_inline_html(const char *s, size_t len) {
  if (len < 3 || s[0] != '<')
    return 0;
  if (len >= 5 && memcmp(s, "<!--", 4) == 0) {
    if (s[4] == '>')
      return 5;
    if (len >= 6 && s[4] == '-' && s[5] == '>')
      return 6;
    if (len >= 7) {
      const char *cl = md_memmem(s + 4, len - 4, "-->", 3);
      if (cl != nullptr)
        return (size_t)(cl + 3 - s);
    }
    return 0;
  }
  if (len >= 4 && s[1] == '?') {
    const char *cl = md_memmem(s + 2, len - 2, "?>", 2);
    if (cl != nullptr)
      return (size_t)(cl + 2 - s);
    return 0;
  }
  if (len >= 12 && memcmp(s, "<![CDATA[", 9) == 0) {
    const char *cl = md_memmem(s + 9, len - 9, "]]>", 3);
    if (cl != nullptr)
      return (size_t)(cl + 3 - s);
    return 0;
  }
  if (s[1] == '!' && isalpha((unsigned char)s[2])) {
    size_t i = 3;
    while (i < len && isalpha((unsigned char)s[i]))
      i++;
    if (i >= len || !is_ws((unsigned char)s[i]))
      return 0;
    const char *gt = memchr(s + i + 1, '>', len - (i + 1));
    if (gt != nullptr)
      return (size_t)(gt + 1 - s);
    return 0;
  }
  if (s[1] == '/') {
    size_t i = 2;
    if (i >= len || !isalpha((unsigned char)s[i]))
      return 0;
    while (i < len && (isalnum((unsigned char)s[i]) || s[i] == '-'))
      i++;
    while (i < len && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n'))
      i++;
    return (i < len && s[i] == '>') ? i + 1 : 0;
  }
  if (isalpha((unsigned char)s[1])) {
    size_t i = 2;
    while (i < len && (isalnum((unsigned char)s[i]) || s[i] == '-'))
      i++;
    while (i < len) {
      if (s[i] == '>')
        return i + 1;
      if (s[i] == '/' && i + 1 < len && s[i + 1] == '>')
        return i + 2;
      if (!is_ws((unsigned char)s[i]))
        return 0;
      while (i < len && is_ws((unsigned char)s[i]))
        i++;
      if (i < len &&
          (s[i] == '>' || (s[i] == '/' && i + 1 < len && s[i + 1] == '>')))
        continue;
      if (i >= len ||
          !(isalpha((unsigned char)s[i]) || s[i] == '_' || s[i] == ':'))
        return 0;
      while (i < len && (isalnum((unsigned char)s[i]) || s[i] == '_' ||
                         s[i] == '.' || s[i] == ':' || s[i] == '-'))
        i++;
      size_t sp = i;
      while (sp < len && is_ws((unsigned char)s[sp]))
        sp++;
      if (sp < len && s[sp] == '=') {
        i = sp + 1;
        while (i < len && is_ws((unsigned char)s[i]))
          i++;
        if (i >= len)
          return 0;
        if (s[i] == '"' || s[i] == '\'') {
          char q = s[i++];
          while (i < len && s[i] != q)
            i++;
          if (i >= len)
            return 0;
          i++;
        } else {
          size_t vs = i;
          while (i < len && !is_ws((unsigned char)s[i]) && s[i] != '"' &&
                 s[i] != '\'' && s[i] != '=' && s[i] != '<' && s[i] != '>' &&
                 s[i] != '`')
            i++;
          if (i == vs)
            return 0;
        }
      }
    }
  }
  return 0;
}

static size_t match_autolink(const char *s, size_t len, int *is_email) {
  *is_email = 0;
  if (len < 4 || s[0] != '<')
    return 0;
  const char *gt = memchr(s + 1, '>', len - 1);
  if (gt == nullptr)
    return 0;
  size_t inner = (size_t)(gt - (s + 1));
  if (inner < 3)
    return 0;
  for (size_t i = 0; i < inner; i++) {
    unsigned char c = (unsigned char)s[1 + i];
    if (c <= 0x20 || c == '<' || c == '>')
      return 0;
  }
  if (isalpha((unsigned char)s[1])) {
    size_t i = 1;
    while (i < inner && i < 32 &&
           (isalnum((unsigned char)s[1 + i]) || s[1 + i] == '+' ||
            s[1 + i] == '.' || s[1 + i] == '-'))
      i++;
    if (i >= 2 && i < inner && s[1 + i] == ':')
      return inner + 2;
  }
  const char *at = memchr(s + 1, '@', inner);
  if (at != nullptr && at > s + 1 && at < gt - 1) {
    for (const char *q = s + 1; q < at; q++) {
      unsigned char ch = (unsigned char)*q;
      if (!isalnum(ch) && strchr(".!#$%&'*+/=?^_`{|}~-", ch) == nullptr)
        return 0;
    }
    const char *d = at + 1;
    while (d < gt) {
      const char *ls = d;
      while (d < gt && *d != '.') {
        unsigned char ch = (unsigned char)*d;
        if (!isalnum(ch) && ch != '-')
          return 0;
        d++;
      }
      size_t llen = (size_t)(d - ls);
      if (llen == 0 || llen > 63 || ls[0] == '-' || d[-1] == '-')
        return 0;
      if (d < gt) {
        d++; /* skip '.' */
        if (d == gt)
          return 0;
      }
    }
    *is_email = 1;
    return inner + 2;
  }
  return 0;
}

static uint32_t append_text_node(MdDoc *doc, uint32_t parent, const char *s,
                                 size_t len, int in_pool) {
  if (len == 0)
    return 0;
  uint32_t last = doc->nodes[parent].last_child;
  if (last != 0 && doc->nodes[last].type == MD_TEXT &&
      doc->nodes[last].info == 0) {
    MdNode *ln = &doc->nodes[last];
    int last_pool = (ln->flags & MD_F_TEXT_POOL) != 0;
    if (!last_pool && !in_pool && s == doc->src + ln->text_off + ln->text_len) {
      ln->text_len += (uint32_t)len;
      return last;
    }
    if (last_pool && in_pool && s == doc->pool + ln->text_off + ln->text_len) {
      ln->text_len += (uint32_t)len;
      return last;
    }
  }
  uint32_t id = node_new(doc, MD_TEXT);
  if (id == 0)
    return 0;
  if (in_pool) {
    doc->nodes[id].text_off = (uint32_t)(s - doc->pool);
    doc->nodes[id].flags |= MD_F_TEXT_POOL;
  } else if (s >= doc->src && s <= doc->src + doc->src_len) {
    doc->nodes[id].text_off = (uint32_t)(s - doc->src);
  } else {
    uint32_t off = pool_copy(doc, s, len);
    if (off == UINT32_MAX)
      return 0;
    doc->nodes[id].text_off = off;
    doc->nodes[id].flags |= MD_F_TEXT_POOL;
  }
  doc->nodes[id].text_len = (uint32_t)len;
  node_append(doc, parent, id);
  return id;
}

static const char *match_brace_id(const char *p, const char *end,
                                  const char **id_start, size_t *id_len) {
  if (p + 3 >= end || p[0] != '{' || p[1] != '#')
    return nullptr;
  const char *q = p + 2;
  while (q < end && *q != '}' && !is_ws((unsigned char)*q) && *q != '[')
    q++;
  if (q >= end || *q != '}' || q == p + 2)
    return nullptr;
  *id_start = p + 2;
  *id_len = (size_t)(q - (p + 2));
  return q + 1;
}

typedef struct {
  uint32_t node_id;
  char ch;
  uint32_t count;
  uint32_t orig_count;
  uint8_t can_open;
  uint8_t can_close;
} EmphDelim;

typedef struct {
  uint32_t node_id;      /* literal '[' or '![' MD_TEXT node in parent */
  size_t delim_bottom;   /* delimiter stack index when opener was pushed */
  const char *label_pos; /* pointer right after '[' for ref-link lookup */
  uint8_t is_img;
  uint8_t active;
} BracketOpener;

static void wrap_node_range(MdDoc *doc, uint32_t parent, uint32_t prev_of_first,
                            uint32_t first, uint32_t last, uint32_t wrapper) {
  uint32_t after_last = doc->nodes[last].next_sibling;
  doc->nodes[wrapper].first_child = first;
  doc->nodes[wrapper].last_child = last;
  doc->nodes[last].next_sibling = 0;
  doc->nodes[wrapper].next_sibling = after_last;
  if (prev_of_first == 0)
    doc->nodes[parent].first_child = wrapper;
  else
    doc->nodes[prev_of_first].next_sibling = wrapper;
  if (doc->nodes[parent].last_child == last)
    doc->nodes[parent].last_child = wrapper;
}

/* Strictly O(n) CommonMark emphasis resolution from stack_bottom..ndelims. */
static void process_emph_delims(MdDoc *doc, uint32_t parent, EmphDelim *delims,
                                size_t *ndelims_ptr, size_t stack_bottom,
                                uint32_t start_cleanup_after) {
  size_t ndelims = *ndelims_ptr;
  if (ndelims <= stack_bottom + 1) {
    *ndelims_ptr = stack_bottom;
    return;
  }

  /* CommonMark Appendix A openers_bottom[char_idx][orig_len%3][can_open] */
  size_t openers_bottom[2][3][2];
  for (int a = 0; a < 2; a++)
    for (int b = 0; b < 3; b++)
      for (int c = 0; c < 2; c++)
        openers_bottom[a][b][c] = stack_bottom;

  for (size_t ci = stack_bottom + 1; ci < ndelims; ci++) {
    if (!delims[ci].can_close || delims[ci].count == 0)
      continue;
    int ch_idx = delims[ci].ch == '_' ? 1 : 0;
    int mod3 = (int)(delims[ci].orig_count % 3);
    int c_open = delims[ci].can_open ? 1 : 0;

    while (delims[ci].count > 0) {
      size_t bot = openers_bottom[ch_idx][mod3][c_open];
      size_t oi = ci;
      int found = 0;
      while (oi > bot) {
        oi--;
        if (!delims[oi].can_open || delims[oi].count == 0 ||
            delims[oi].ch != delims[ci].ch)
          continue;
        if ((delims[oi].can_close || delims[ci].can_open) &&
            (delims[ci].orig_count % 3 != 0) &&
            ((delims[oi].orig_count + delims[ci].orig_count) % 3 == 0))
          continue;
        found = 1;
        break;
      }
      if (!found) {
        openers_bottom[ch_idx][mod3][c_open] = ci;
        if (!delims[ci].can_open)
          delims[ci].count = 0;
        break;
      }
      uint32_t use = (delims[oi].count >= 2 && delims[ci].count >= 2) ? 2 : 1;
      uint32_t onode = delims[oi].node_id;
      uint32_t cnode = delims[ci].node_id;
      doc->nodes[onode].text_len -= use;
      doc->nodes[cnode].text_off += use;
      doc->nodes[cnode].text_len -= use;
      delims[oi].count -= use;
      delims[ci].count -= use;

      uint32_t first_in = doc->nodes[onode].next_sibling;
      if (first_in != 0 && first_in != cnode) {
        uint32_t last_in = first_in;
        while (doc->nodes[last_in].next_sibling != cnode &&
               doc->nodes[last_in].next_sibling != 0) {
          last_in = doc->nodes[last_in].next_sibling;
        }
        if (doc->nodes[last_in].next_sibling == cnode) {
          uint32_t wrap = node_new(doc, use == 2 ? MD_STRONG : MD_EMPH);
          if (wrap != 0)
            wrap_node_range(doc, parent, onode, first_in, last_in, wrap);
        }
      }
      for (size_t k = oi + 1; k < ci; k++)
        delims[k].count = 0;
    }
  }

  /* Unlink emptied delimiter nodes strictly after start_cleanup_after */
  uint32_t prev = start_cleanup_after;
  uint32_t cur = start_cleanup_after == 0
                     ? doc->nodes[parent].first_child
                     : doc->nodes[start_cleanup_after].next_sibling;
  while (cur != 0) {
    uint32_t nxt = doc->nodes[cur].next_sibling;
    if (doc->nodes[cur].type == MD_TEXT && doc->nodes[cur].text_len == 0) {
      if (prev == 0)
        doc->nodes[parent].first_child = nxt;
      else
        doc->nodes[prev].next_sibling = nxt;
      if (doc->nodes[parent].last_child == cur)
        doc->nodes[parent].last_child = prev;
    } else {
      prev = cur;
    }
    cur = nxt;
  }
  *ndelims_ptr = stack_bottom;
}

static void parse_inlines_range(MdDoc *doc, uint32_t parent, const char *start,
                                const char *end, const char *file_path,
                                bool collect_meta) {
  EmphDelim stack_delims[64];
  EmphDelim *delims = stack_delims;
  size_t ndelims = 0, cap_delims = 64;

  BracketOpener stack_brackets[32];
  BracketOpener *brackets = stack_brackets;
  size_t nbrackets = 0, cap_brackets = 32;

  /* Memoize backtick run lengths (1..63) and math delimiters with no closer. */
  uint8_t failed_bt[64];
  memset(failed_bt, 0, sizeof(failed_bt));
  uint8_t failed_ddollar = 0;
  uint8_t failed_bt_dollar = 0;
  uint8_t failed_esc_paren = 0;
  uint8_t failed_esc_bracket = 0;

  const char *p = start;
  while (p < end && !doc->parse_error) {
    const char *run = p;
    while (p < end && !mmdoc_lut_inline[(unsigned char)*p])
      p++;
    if (p > run)
      append_text_node(doc, parent, run, (size_t)(p - run), 0);
    if (p >= end || doc->parse_error)
      break;

    char c = *p;
    if (c == '\r') {
      p++;
      continue;
    }
    if (c == '\n') {
      int hard = 0;
      uint32_t last = doc->nodes[parent].last_child;
      if (last != 0 && doc->nodes[last].type == MD_TEXT &&
          doc->nodes[last].info == 0) {
        MdNode *ln = &doc->nodes[last];
        const char *tp = md_text_ptr(doc, ln);
        size_t sp = 0;
        while (sp < ln->text_len && tp[ln->text_len - 1 - sp] == ' ')
          sp++;
        if (sp >= 2)
          hard = 1;
        while (sp < ln->text_len && (tp[ln->text_len - 1 - sp] == ' ' ||
                                     tp[ln->text_len - 1 - sp] == '\t'))
          sp++;
        ln->text_len -= (uint32_t)sp;
      }
      p++;
      while (p < end && *p == ' ')
        p++;
      uint32_t br = node_new(doc, hard ? MD_LINEBREAK : MD_SOFTBREAK);
      if (br != 0)
        node_append(doc, parent, br);
      continue;
    }

    if (c == '\\') {
      if (p + 1 < end && p[1] == '\n') {
        uint32_t br = node_new(doc, MD_LINEBREAK);
        if (br != 0)
          node_append(doc, parent, br);
        p += 2;
        while (p < end && *p == ' ')
          p++;
        continue;
      }
      /* MathJax escaped-backslash delimiters: \\(...\\) and \\[...\\] */
      if (p + 2 < end && p[1] == '\\' && (p[2] == '(' || p[2] == '[')) {
        bool is_disp = (p[2] == '[');
        uint8_t *failed_flag =
            is_disp ? &failed_esc_bracket : &failed_esc_paren;
        if (!*failed_flag) {
          char close_ch = is_disp ? ']' : ')';
          const char *ms = p + 3;
          const char *q = ms;
          const char *me = nullptr;
          while (q + 2 < end) {
            if (q[0] == '\\' && q[1] == '\\' && q[2] == close_ch) {
              me = q;
              break;
            }
            q++;
          }
          if (me != nullptr && me > ms) {
            uint32_t mid = node_new(doc, MD_MATH_INLINE);
            if (mid != 0) {
              doc->nodes[mid].info = is_disp ? 1 : 0;
              size_t mlen = (size_t)(me - ms);
              if (ms >= doc->src && ms <= doc->src + doc->src_len) {
                doc->nodes[mid].text_off = (uint32_t)(ms - doc->src);
                doc->nodes[mid].text_len = (uint32_t)mlen;
              } else {
                uint32_t moff = pool_copy(doc, ms, mlen);
                if (moff != UINT32_MAX) {
                  doc->nodes[mid].text_off = moff;
                  doc->nodes[mid].text_len = (uint32_t)mlen;
                  doc->nodes[mid].flags |= MD_F_TEXT_POOL;
                }
              }
              node_append(doc, parent, mid);
            }
            p = me + 3;
            continue;
          }
          *failed_flag = 1;
        }
      }
      if (p + 1 < end && is_ascii_punct((unsigned char)p[1])) {
        append_text_node(doc, parent, p + 1, 1, 0);
        p += 2;
        continue;
      }
      append_text_node(doc, parent, p, 1, 0);
      p++;
      continue;
    }

    if (c == '$') {
      /* Inline display math: $$ ... $$ */
      if (p + 1 < end && p[1] == '$') {
        if (!failed_ddollar) {
          const char *ms = p + 2;
          const char *q = ms;
          const char *me = nullptr;
          while (q + 1 < end) {
            if (*q == '\\' && q + 1 < end) {
              q += 2;
              continue;
            }
            if (q[0] == '$' && q[1] == '$') {
              me = q;
              break;
            }
            q++;
          }
          if (me != nullptr) {
            const char *ts = ms;
            const char *te = me;
            while (ts < te && (*ts == ' ' || *ts == '\t'))
              ts++;
            while (te > ts && (te[-1] == ' ' || te[-1] == '\t'))
              te--;
            if (te > ts) {
              uint32_t mid = node_new(doc, MD_MATH_INLINE);
              if (mid != 0) {
                doc->nodes[mid].info = 1; /* display */
                size_t mlen = (size_t)(te - ts);
                if (ts >= doc->src && ts <= doc->src + doc->src_len) {
                  doc->nodes[mid].text_off = (uint32_t)(ts - doc->src);
                  doc->nodes[mid].text_len = (uint32_t)mlen;
                } else {
                  uint32_t moff = pool_copy(doc, ts, mlen);
                  if (moff != UINT32_MAX) {
                    doc->nodes[mid].text_off = moff;
                    doc->nodes[mid].text_len = (uint32_t)mlen;
                    doc->nodes[mid].flags |= MD_F_TEXT_POOL;
                  }
                }
                node_append(doc, parent, mid);
              }
              p = me + 2;
              continue;
            }
          } else {
            failed_ddollar = 1;
          }
        }
        append_text_node(doc, parent, p, 2, 0);
        p += 2;
        continue;
      }

      /* GitHub backtick inline math: $`...`$ */
      if (p + 1 < end && p[1] == '`') {
        if (!failed_bt_dollar) {
          const char *ms = p + 2;
          const char *q = ms;
          const char *me = nullptr;
          while (q + 1 < end) {
            if (q[0] == '`' && q[1] == '$') {
              me = q;
              break;
            }
            q++;
          }
          if (me != nullptr && me > ms) {
            uint32_t mid = node_new(doc, MD_MATH_INLINE);
            if (mid != 0) {
              doc->nodes[mid].info = 0;
              size_t mlen = (size_t)(me - ms);
              if (ms >= doc->src && ms <= doc->src + doc->src_len) {
                doc->nodes[mid].text_off = (uint32_t)(ms - doc->src);
                doc->nodes[mid].text_len = (uint32_t)mlen;
              } else {
                uint32_t moff = pool_copy(doc, ms, mlen);
                if (moff != UINT32_MAX) {
                  doc->nodes[mid].text_off = moff;
                  doc->nodes[mid].text_len = (uint32_t)mlen;
                  doc->nodes[mid].flags |= MD_F_TEXT_POOL;
                }
              }
              node_append(doc, parent, mid);
            }
            p = me + 2;
            continue;
          }
          failed_bt_dollar = 1;
        }
        append_text_node(doc, parent, p, 1, 0);
        p++;
        continue;
      }

      /* Standard inline math: $...$ (Pandoc / GitHub currency-safe rules, O(N))
       */
      if (p + 1 < end && p[1] != ' ' && p[1] != '\t' && p[1] != '\n' &&
          p[1] != '\r') {
        const char *ms = p + 1;
        const char *q = ms;
        const char *me = nullptr;
        while (q < end) {
          if (*q == '\\' && q + 1 < end) {
            q += 2;
            continue;
          }
          if (*q == '$') {
            if (q > ms && q[-1] != ' ' && q[-1] != '\t' && q[-1] != '\n' &&
                q[-1] != '\r' &&
                (q + 1 >= end || !isdigit((unsigned char)q[1]))) {
              me = q;
            }
            break;
          }
          q++;
        }
        if (me != nullptr) {
          uint32_t mid = node_new(doc, MD_MATH_INLINE);
          if (mid != 0) {
            doc->nodes[mid].info = 0;
            size_t mlen = (size_t)(me - ms);
            if (ms >= doc->src && ms <= doc->src + doc->src_len) {
              doc->nodes[mid].text_off = (uint32_t)(ms - doc->src);
              doc->nodes[mid].text_len = (uint32_t)mlen;
            } else {
              uint32_t moff = pool_copy(doc, ms, mlen);
              if (moff != UINT32_MAX) {
                doc->nodes[mid].text_off = moff;
                doc->nodes[mid].text_len = (uint32_t)mlen;
                doc->nodes[mid].flags |= MD_F_TEXT_POOL;
              }
            }
            node_append(doc, parent, mid);
          }
          p = me + 1;
          continue;
        }
      }
      append_text_node(doc, parent, p, 1, 0);
      p++;
      continue;
    }

    if (c == '`') {
      const char *tick_start = p;
      size_t ticks = 0;
      while (p < end && *p == '`') {
        ticks++;
        p++;
      }
      if (ticks < 64 && failed_bt[ticks]) {
        append_text_node(doc, parent, tick_start, ticks, 0);
        continue;
      }
      const char *cs = p;
      const char *q = p;
      const char *ce = nullptr;
      while (q < end) {
        q = memchr(q, '`', (size_t)(end - q));
        if (q == nullptr)
          break;
        const char *cand_end = q;
        size_t ct = 0;
        while (q < end && *q == '`') {
          ct++;
          q++;
        }
        if (ct == ticks) {
          ce = cand_end;
          p = q;
          break;
        }
      }
      if (ce == nullptr) {
        if (ticks < 64)
          failed_bt[ticks] = 1;
        append_text_node(doc, parent, tick_start, ticks, 0);
        continue;
      }
      size_t clen = (size_t)(ce - cs);
      int has_nl = memchr(cs, '\n', clen) != nullptr ||
                   memchr(cs, '\r', clen) != nullptr;
      uint32_t cid = node_new(doc, MD_CODE);
      if (cid != 0) {
        if (!has_nl) {
          if (clen >= 2 && cs[0] == ' ' && cs[clen - 1] == ' ') {
            int all_sp = 1;
            for (size_t k = 0; k < clen; k++) {
              if (cs[k] != ' ') {
                all_sp = 0;
                break;
              }
            }
            if (!all_sp) {
              cs++;
              clen -= 2;
            }
          }
          if (cs >= doc->src && cs <= doc->src + doc->src_len) {
            doc->nodes[cid].text_off = (uint32_t)(cs - doc->src);
            doc->nodes[cid].text_len = (uint32_t)clen;
          } else {
            uint32_t off = pool_copy(doc, cs, clen);
            if (off != UINT32_MAX) {
              doc->nodes[cid].text_off = off;
              doc->nodes[cid].text_len = (uint32_t)clen;
              doc->nodes[cid].flags |= MD_F_TEXT_POOL;
            }
          }
        } else {
          uint32_t off = pool_alloc(doc, clen);
          if (off != UINT32_MAX) {
            char *dst = doc->pool + off;
            size_t w = 0;
            for (size_t k = 0; k < clen; k++) {
              if (cs[k] == '\r')
                continue;
              dst[w++] = (cs[k] == '\n') ? ' ' : cs[k];
            }
            size_t s0 = 0;
            if (w >= 2 && dst[0] == ' ' && dst[w - 1] == ' ') {
              int all_sp = 1;
              for (size_t k = 0; k < w; k++) {
                if (dst[k] != ' ') {
                  all_sp = 0;
                  break;
                }
              }
              if (!all_sp) {
                s0 = 1;
                w -= 2;
              }
            }
            doc->nodes[cid].text_off = off + (uint32_t)s0;
            doc->nodes[cid].text_len = (uint32_t)w;
            doc->nodes[cid].flags |= MD_F_TEXT_POOL;
          }
        }
        node_append(doc, parent, cid);
      }
      continue;
    }

    if (c == '&') {
      char ubuf[8];
      size_t ulen = 0;
      size_t consumed = decode_entity(p, (size_t)(end - p), ubuf, &ulen);
      if (consumed > 0) {
        uint32_t off = pool_copy(doc, ubuf, ulen);
        if (off != UINT32_MAX)
          append_text_node(doc, parent, doc->pool + off, ulen, 1);
        p += consumed;
        continue;
      }
      append_text_node(doc, parent, p, 1, 0);
      p++;
      continue;
    }

    if (c == '<') {
      int is_email = 0;
      size_t alen = match_autolink(p, (size_t)(end - p), &is_email);
      if (alen > 0) {
        uint32_t lid = node_new(doc, MD_LINK);
        if (lid != 0) {
          const char *inner = p + 1;
          size_t ilen = alen - 2;
          doc->nodes[lid].flags |= MD_F_AUTOLINK;
          if (is_email) {
            uint32_t uoff = pool_alloc(doc, 7 + ilen);
            if (uoff != UINT32_MAX) {
              memcpy(doc->pool + uoff, "mailto:", 7);
              memcpy(doc->pool + uoff + 7, inner, ilen);
              doc->nodes[lid].aux_off = uoff;
              doc->nodes[lid].aux_len = (uint32_t)(7 + ilen);
              doc->nodes[lid].flags |= MD_F_AUX_POOL;
            }
          } else if (inner >= doc->src && inner <= doc->src + doc->src_len) {
            doc->nodes[lid].aux_off = (uint32_t)(inner - doc->src);
            doc->nodes[lid].aux_len = (uint32_t)ilen;
          } else {
            uint32_t uoff = pool_copy(doc, inner, ilen);
            if (uoff != UINT32_MAX) {
              doc->nodes[lid].aux_off = uoff;
              doc->nodes[lid].aux_len = (uint32_t)ilen;
              doc->nodes[lid].flags |= MD_F_AUX_POOL;
            }
          }
          append_text_node(doc, lid, inner, ilen, 0);
          node_append(doc, parent, lid);
          /* Links cannot contain links: deactivate earlier non-image openers */
          for (size_t k = 0; k < nbrackets; k++) {
            if (!brackets[k].is_img)
              brackets[k].active = 0;
          }
        }
        p += alen;
        continue;
      }
      size_t hlen = match_inline_html(p, (size_t)(end - p));
      if (hlen > 0) {
        uint32_t hid = node_new(doc, MD_HTML_INLINE);
        if (hid != 0) {
          if (p >= doc->src && p <= doc->src + doc->src_len) {
            doc->nodes[hid].text_off = (uint32_t)(p - doc->src);
            doc->nodes[hid].text_len = (uint32_t)hlen;
          } else {
            uint32_t hoff = pool_copy(doc, p, hlen);
            if (hoff != UINT32_MAX) {
              doc->nodes[hid].text_off = hoff;
              doc->nodes[hid].text_len = (uint32_t)hlen;
              doc->nodes[hid].flags |= MD_F_TEXT_POOL;
            }
          }
          node_append(doc, parent, hid);
        }
        p += hlen;
        continue;
      }
      append_text_node(doc, parent, p, 1, 0);
      p++;
      continue;
    }

    if (c == '*' || c == '_') {
      const char *dstart = p;
      while (p < end && *p == c)
        p++;
      size_t cnt = (size_t)(p - dstart);
      uint32_t before = decode_utf8_prev(start, dstart);
      uint32_t after = decode_utf8_next(p, end, nullptr);
      bool b_ws = is_unicode_ws(before);
      bool a_ws = is_unicode_ws(after);
      bool b_punct = is_unicode_punct(before);
      bool a_punct = is_unicode_punct(after);
      bool left_flank = !a_ws && (!a_punct || b_ws || b_punct);
      bool right_flank = !b_ws && (!b_punct || a_ws || a_punct);
      bool can_open =
          (c == '*') ? left_flank : (left_flank && (!right_flank || b_punct));
      bool can_close =
          (c == '*') ? right_flank : (right_flank && (!left_flank || a_punct));
      uint32_t tid = node_new(doc, MD_TEXT);
      if (tid != 0) {
        doc->nodes[tid].info = 1; /* delimiter run: do not coalesce */
        if (dstart >= doc->src && dstart <= doc->src + doc->src_len) {
          doc->nodes[tid].text_off = (uint32_t)(dstart - doc->src);
          doc->nodes[tid].text_len = (uint32_t)cnt;
        } else {
          uint32_t doff = pool_copy(doc, dstart, cnt);
          if (doff != UINT32_MAX) {
            doc->nodes[tid].text_off = doff;
            doc->nodes[tid].text_len = (uint32_t)cnt;
            doc->nodes[tid].flags |= MD_F_TEXT_POOL;
          }
        }
        node_append(doc, parent, tid);
        if (!doc->parse_error && (can_open || can_close)) {
          if (ndelims == cap_delims) {
            size_t nc = 0;
            size_t bytes = 0;
            EmphDelim *nd = nullptr;
            if (!ckd_mul(&nc, cap_delims, 2) &&
                !ckd_mul(&bytes, nc, sizeof(*nd))) {
              nd = (delims == stack_delims) ? malloc(bytes)
                                            : realloc(delims, bytes);
            }
            if (nd != nullptr) {
              if (delims == stack_delims)
                memcpy(nd, stack_delims, ndelims * sizeof(*nd));
              delims = nd;
              cap_delims = nc;
            } else {
              doc->parse_error = true;
            }
          }
          if (ndelims < cap_delims) {
            delims[ndelims++] = (EmphDelim){
                .node_id = tid,
                .ch = c,
                .count = (uint32_t)cnt,
                .orig_count = (uint32_t)cnt,
                .can_open = (uint8_t)can_open,
                .can_close = (uint8_t)can_close,
            };
          }
        }
      }
      continue;
    }

    /* Push '[' or '![' onto bracket opener stack (strictly O(1)!) */
    if (c == '[' || (c == '!' && p + 1 < end && p[1] == '[')) {
      int is_img = (c == '!');
      size_t mlen = is_img ? 2 : 1;
      uint32_t tid = node_new(doc, MD_TEXT);
      if (tid != 0) {
        doc->nodes[tid].info = 1; /* bracket marker: do not coalesce */
        if (p >= doc->src && p <= doc->src + doc->src_len) {
          doc->nodes[tid].text_off = (uint32_t)(p - doc->src);
          doc->nodes[tid].text_len = (uint32_t)mlen;
        } else {
          uint32_t boff = pool_copy(doc, p, mlen);
          if (boff != UINT32_MAX) {
            doc->nodes[tid].text_off = boff;
            doc->nodes[tid].text_len = (uint32_t)mlen;
            doc->nodes[tid].flags |= MD_F_TEXT_POOL;
          }
        }
        node_append(doc, parent, tid);
        if (!doc->parse_error) {
          if (nbrackets == cap_brackets) {
            size_t nc = 0;
            size_t bytes = 0;
            BracketOpener *nb = nullptr;
            if (!ckd_mul(&nc, cap_brackets, 2) &&
                !ckd_mul(&bytes, nc, sizeof(*nb))) {
              nb = (brackets == stack_brackets) ? malloc(bytes)
                                                : realloc(brackets, bytes);
            }
            if (nb != nullptr) {
              if (brackets == stack_brackets)
                memcpy(nb, stack_brackets, nbrackets * sizeof(*nb));
              brackets = nb;
              cap_brackets = nc;
            } else {
              doc->parse_error = true;
            }
          }
          if (nbrackets < cap_brackets) {
            brackets[nbrackets++] = (BracketOpener){
                .node_id = tid,
                .delim_bottom = ndelims,
                .label_pos = p + mlen,
                .is_img = (uint8_t)is_img,
                .active = 1,
            };
          }
        }
      }
      p += mlen;
      continue;
    }

    /* Close ']' using top of bracket opener stack (strictly O(1)!) */
    if (c == ']' && nbrackets > 0) {
      BracketOpener op = brackets[--nbrackets];

      const char *after = p + 1;
      MdNodeType matched_type = MD_NONE;
      uint32_t aux_off = 0, aux_len = 0;
      bool aux_in_pool = false;
      uint32_t title_off = 0, title_len = 0;
      bool title_in_pool = false;
      const char *next_p = nullptr;
      const char *span_id_s = nullptr;
      size_t span_id_l = 0;

      /* 1. Native mmdoc bracketed span: [content]{#id} (allowed even if an
       * inner link deactivated op.active, since <span> may contain <a>). */
      if (!op.is_img && after < end && *after == '{') {
        const char *ab = match_brace_id(after, end, &span_id_s, &span_id_l);
        if (ab != nullptr) {
          matched_type = MD_SPAN;
          aux_off =
              unescape_slice(doc, span_id_s, span_id_l, &aux_len, &aux_in_pool);
          next_p = ab;
        }
      }

      if (matched_type == MD_NONE && !op.active) {
        append_text_node(doc, parent, p, 1, 0);
        p++;
        continue;
      }

      /* 2. Inline link or image: [content](url "title") */
      if (matched_type == MD_NONE && after < end && *after == '(') {
        const char *alp = parse_inline_link_dest(
            doc, after + 1, end, &aux_off, &aux_len, &aux_in_pool, &title_off,
            &title_len, &title_in_pool);
        if (alp != nullptr) {
          matched_type = op.is_img ? MD_IMAGE : MD_LINK;
          next_p = alp;
        }
      }

      /* 3. Reference link or image: [text][ref], [ref][], [ref] */
      if (matched_type == MD_NONE && doc->refs_used > 0) {
        const char *ref_s = op.label_pos;
        size_t ref_l = (size_t)(p - op.label_pos);
        const char *after_ref = after;
        if (after < end && *after == '[') {
          const char *q = after + 1;
          bool has_non_ws = false;
          while (q < end && *q != ']' && *q != '[') {
            if (*q == '\\' && q + 1 < end) {
              has_non_ws = true;
              q += 2;
            } else {
              if (!is_ws((unsigned char)*q))
                has_non_ws = true;
              q++;
            }
          }
          if (q < end && *q == ']') {
            size_t cand_l = (size_t)(q - (after + 1));
            if (cand_l == 0) {
              after_ref = q + 1;
            } else if (cand_l <= 999 && has_non_ws) {
              ref_s = after + 1;
              ref_l = cand_l;
              after_ref = q + 1;
            }
          }
        }
        const MdRefDef *rd = ref_table_find(doc, ref_s, ref_l);
        if (rd != nullptr) {
          matched_type = op.is_img ? MD_IMAGE : MD_LINK;
          aux_off = rd->url_off;
          aux_len = rd->url_len;
          aux_in_pool = rd->url_in_pool;
          title_off = rd->title_off;
          title_len = rd->title_len;
          title_in_pool = rd->title_in_pool;
          next_p = after_ref;
        }
      }

      if (matched_type != MD_NONE) {
        /* Resolve emphasis strictly inside the bracketed children first */
        process_emph_delims(doc, parent, delims, &ndelims, op.delim_bottom,
                            op.node_id);

        /* Mutate op.node_id in place into the wrapper (O(1), zero unlink!) */
        uint32_t first_in = doc->nodes[op.node_id].next_sibling;
        uint32_t last_in = first_in ? doc->nodes[parent].last_child : 0;
        MdNode *wn = &doc->nodes[op.node_id];
        *wn = (MdNode){
            .type = matched_type,
            .first_child = first_in,
            .last_child = last_in,
            .aux_off = aux_off,
            .aux_len = aux_len,
            .flags = aux_in_pool ? MD_F_AUX_POOL : 0,
        };
        doc->nodes[parent].last_child = op.node_id;

        if (title_len > 0)
          add_extra(doc, op.node_id, title_off, title_len, title_in_pool, 0);

        if (matched_type == MD_SPAN && collect_meta && aux_len > 0) {
          char stack_a[256];
          char *ab =
              aux_len + 2 <= sizeof(stack_a) ? stack_a : malloc(aux_len + 2);
          if (ab != nullptr) {
            ab[0] = '#';
            memcpy(ab + 1,
                   aux_in_pool ? (doc->pool + aux_off) : (doc->src + aux_off),
                   aux_len);
            ab[aux_len + 1] = '\0';
            record_anchor(doc, ab, aux_len + 1, file_path);
            if (ab != stack_a)
              free(ab);
          } else {
            doc->parse_error = true;
          }
        }

        /* Links cannot contain links: deactivate earlier non-image openers */
        if (matched_type == MD_LINK) {
          for (size_t k = 0; k < nbrackets; k++) {
            if (!brackets[k].is_img)
              brackets[k].active = 0;
          }
        }
        p = next_p;
        continue;
      }

      append_text_node(doc, parent, p, 1, 0);
      p++;
      continue;
    }

    append_text_node(doc, parent, p, 1, 0);
    p++;
  }

  process_emph_delims(doc, parent, delims, &ndelims, 0, 0);
  if (delims != stack_delims)
    free(delims);
  if (brackets != stack_brackets)
    free(brackets);
}

/* ---- Heading attribute extraction & title collection ---- */

static void extract_plain_title(MdDoc *doc, uint32_t root_id, char **buf,
                                size_t *len, size_t *cap) {
  uint32_t stack_buf[128];
  uint32_t *stack = stack_buf;
  size_t sp = 0;
  size_t scap = sizeof(stack_buf) / sizeof(stack_buf[0]);

  if (doc->nodes[root_id].first_child != 0)
    stack[sp++] = doc->nodes[root_id].first_child;

  while (sp > 0 && !doc->parse_error) {
    uint32_t c = stack[--sp];
    uint32_t next = doc->nodes[c].next_sibling;
    if (next != 0) {
      if (sp == scap) {
        size_t nc = 0;
        size_t bytes = 0;
        uint32_t *ns = nullptr;
        if (!ckd_mul(&nc, scap, 2) && !ckd_mul(&bytes, nc, sizeof(*stack))) {
          ns = (stack == stack_buf) ? malloc(bytes) : realloc(stack, bytes);
        }
        if (ns == nullptr) {
          doc->parse_error = true;
          break;
        }
        if (stack == stack_buf)
          memcpy(ns, stack_buf, sp * sizeof(*stack));
        stack = ns;
        scap = nc;
      }
      stack[sp++] = next;
    }

    const MdNode *n = &doc->nodes[c];
    if (n->type == MD_TEXT || n->type == MD_CODE || n->type == MD_MATH_INLINE) {
      if (n->text_len > 0) {
        size_t need = 0;
        if (ckd_add(&need, *len, n->text_len) || ckd_add(&need, need, 1)) {
          doc->parse_error = true;
          break;
        }
        if (need > *cap) {
          size_t nc = *cap == 0 ? 128 : *cap;
          while (nc < need) {
            if (ckd_mul(&nc, nc, 2)) {
              nc = need;
              break;
            }
          }
          char *nb = realloc(*buf, nc);
          if (nb == nullptr) {
            doc->parse_error = true;
            break;
          }
          *buf = nb;
          *cap = nc;
        }
        memcpy(*buf + *len, md_text_ptr(doc, n), n->text_len);
        *len += n->text_len;
        (*buf)[*len] = '\0';
      }
    } else if (n->first_child != 0) {
      if (sp == scap) {
        size_t nc = 0;
        size_t bytes = 0;
        uint32_t *ns = nullptr;
        if (!ckd_mul(&nc, scap, 2) && !ckd_mul(&bytes, nc, sizeof(*stack))) {
          ns = (stack == stack_buf) ? malloc(bytes) : realloc(stack, bytes);
        }
        if (ns == nullptr) {
          doc->parse_error = true;
          break;
        }
        if (stack == stack_buf)
          memcpy(ns, stack_buf, sp * sizeof(*stack));
        stack = ns;
        scap = nc;
      }
      stack[sp++] = n->first_child;
    }
  }

  if (stack != stack_buf)
    free(stack);
}

static void set_heading_anchor(MdDoc *doc, uint32_t hid, const char *id_s,
                               size_t id_l, const char *file_path,
                               bool collect_meta) {
  uint32_t ulen = 0;
  bool uip = false;
  uint32_t uoff = unescape_slice(doc, id_s, id_l, &ulen, &uip);
  doc->nodes[hid].aux_off = uoff;
  doc->nodes[hid].aux_len = ulen;
  if (uip)
    doc->nodes[hid].flags |= MD_F_AUX_POOL;
  if (collect_meta && ulen > 0) {
    char stack_a[256];
    char *ab = ulen + 2 <= sizeof(stack_a) ? stack_a : malloc(ulen + 2);
    if (ab != nullptr) {
      ab[0] = '#';
      memcpy(ab + 1, uip ? (doc->pool + uoff) : (doc->src + uoff), ulen);
      ab[ulen + 1] = '\0';
      record_anchor(doc, ab, ulen + 1, file_path);
      if (ab != stack_a)
        free(ab);
    } else {
      doc->parse_error = true;
    }
  }
}

static size_t strip_heading_id(const char *s, size_t len, const char **id_s,
                               size_t *id_l) {
  *id_s = nullptr;
  *id_l = 0;
  if (len < 4 || s[len - 1] != '}')
    return len;
  size_t i = len - 1;
  while (i > 0 && s[i - 1] != '{' && !is_ws((unsigned char)s[i - 1]))
    i--;
  if (i == 0 || s[i - 1] != '{' || s[i] != '#' || i + 1 >= len - 1)
    return len;
  size_t brace = i - 1;
  if (brace == 0 || s[brace - 1] != ' ')
    return len;
  size_t trim = brace;
  while (trim > 0 && s[trim - 1] == ' ')
    trim--;
  *id_s = s + i + 1;
  *id_l = (len - 1) - (i + 1);
  return trim;
}

/* ---- Block Helpers ---- */

static int is_blank_line(const char *s, size_t len) {
  for (size_t i = 0; i < len; i++) {
    if (s[i] != ' ' && s[i] != '\t' && s[i] != '\r')
      return 0;
  }
  return 1;
}

static size_t count_indent_at(const char *s, size_t len, size_t col0,
                              size_t *bytes_out) {
  size_t col = col0, i = 0;
  while (i < len) {
    if (s[i] == ' ') {
      col++;
      i++;
    } else if (s[i] == '\t') {
      col += 4 - (col % 4);
      i++;
    } else {
      break;
    }
  }
  if (bytes_out)
    *bytes_out = i;
  return col - col0;
}

static size_t count_indent(const char *s, size_t len, size_t *bytes_out) {
  return count_indent_at(s, len, 0, bytes_out);
}

static int is_thematic_break(const char *s, size_t len) {
  if (len < 3)
    return 0;
  char ch = s[0];
  if (ch != '-' && ch != '*' && ch != '_')
    return 0;
  size_t cnt = 0;
  for (size_t i = 0; i < len; i++) {
    if (s[i] == ch)
      cnt++;
    else if (s[i] != ' ' && s[i] != '\t' && s[i] != '\r')
      return 0;
  }
  return cnt >= 3;
}

static int is_setext_underline(const char *s, size_t len) {
  if (len == 0 || (s[0] != '=' && s[0] != '-'))
    return 0;
  char ch = s[0];
  size_t i = 0;
  while (i < len && s[i] == ch)
    i++;
  while (i < len && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r'))
    i++;
  if (i != len)
    return 0;
  return ch == '=' ? 1 : 2;
}

static int parse_atx_heading(const char *s, size_t len, int *level_out,
                             const char **txt_s, size_t *txt_l) {
  if (len == 0 || s[0] != '#')
    return 0;
  int lvl = 0;
  while (lvl < (int)len && lvl < 7 && s[lvl] == '#')
    lvl++;
  if (lvl < 1 || lvl > 6)
    return 0;
  size_t i = (size_t)lvl;
  if (i < len && s[i] != ' ' && s[i] != '\t' && s[i] != '\r')
    return 0;
  while (i < len && (s[i] == ' ' || s[i] == '\t'))
    i++;
  size_t e = len;
  while (e > i && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r'))
    e--;
  size_t h = e;
  while (h > i && s[h - 1] == '#')
    h--;
  if (h < e && (h == i || s[h - 1] == ' ' || s[h - 1] == '\t')) {
    e = h;
    while (e > i && (s[e - 1] == ' ' || s[e - 1] == '\t'))
      e--;
  }
  *level_out = lvl;
  *txt_s = s + i;
  *txt_l = e - i;
  return 1;
}

static int parse_fence_open(const char *s, size_t len, char *fch, size_t *flen,
                            const char **info_s, size_t *info_l) {
  if (len < 3 || (s[0] != '`' && s[0] != '~'))
    return 0;
  char ch = s[0];
  size_t n = 0;
  while (n < len && s[n] == ch)
    n++;
  if (n < 3)
    return 0;
  size_t i = n;
  while (i < len && (s[i] == ' ' || s[i] == '\t'))
    i++;
  size_t e = len;
  while (e > i && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r'))
    e--;
  if (ch == '`' && memchr(s + i, '`', e - i) != nullptr)
    return 0;
  *fch = ch;
  *flen = n;
  *info_s = s + i;
  *info_l = e - i;
  return 1;
}

static int is_fence_close(const char *s, size_t len, char fch, size_t flen) {
  size_t n = 0;
  while (n < len && s[n] == fch)
    n++;
  if (n < flen)
    return 0;
  for (size_t i = n; i < len; i++) {
    if (s[i] != ' ' && s[i] != '\t' && s[i] != '\r')
      return 0;
  }
  return 1;
}

/* Pandoc fenced divs / admonitions: :::+, optional {.type #anchor} or type */
static int parse_admon_open(const char *s, size_t len, size_t *colons_out,
                            const char **type_s, size_t *type_l,
                            const char **anc_s, size_t *anc_l) {
  size_t colons = 0;
  while (colons < len && s[colons] == ':')
    colons++;
  if (colons < 3 || colons >= len)
    return 0;
  size_t i = colons;
  while (i < len && (s[i] == ' ' || s[i] == '\t'))
    i++;
  if (i >= len || s[i] == '\r')
    return 0;
  int braced = 0;
  if (s[i] == '{') {
    braced = 1;
    i++;
    while (i < len && (s[i] == ' ' || s[i] == '\t' || s[i] == '.'))
      i++;
  }
  if (i >= len || s[i] == '}')
    return 0;
  size_t ts = i;
  while (i < len && s[i] != ' ' && s[i] != '}' && s[i] != '\r' && s[i] != '\t')
    i++;
  if (i == ts)
    return 0;
  *colons_out = colons;
  *type_s = s + ts;
  *type_l = i - ts;
  *anc_s = nullptr;
  *anc_l = 0;
  while (i < len && (s[i] == ' ' || s[i] == '\t'))
    i++;
  if (i < len && s[i] == '#') {
    i++;
    size_t as = i;
    while (i < len && s[i] != ' ' && s[i] != '}' && s[i] != '\r' &&
           s[i] != '\t')
      i++;
    if (i > as) {
      *anc_s = s + as;
      *anc_l = i - as;
    }
  }
  if (braced) {
    while (i < len && s[i] != '}')
      i++;
    if (i >= len)
      return 0;
  }
  return 1;
}

static size_t count_admon_close_colons(const char *s, size_t len) {
  size_t i = 0;
  while (i < len && s[i] == ':')
    i++;
  if (i < 3)
    return 0;
  size_t j = i;
  while (j < len && (s[j] == ' ' || s[j] == '\t' || s[j] == '\r'))
    j++;
  return j == len ? i : 0;
}

static int parse_list_marker(const char *s, size_t len, size_t indent_col,
                             int *ordered, char *delim, int *start_num,
                             size_t *marker_cols, size_t *marker_bytes) {
  if (len == 0)
    return 0;
  if (s[0] == '-' || s[0] == '*' || s[0] == '+') {
    if (len == 1 || s[1] == ' ' || s[1] == '\t' || s[1] == '\r') {
      *ordered = 0;
      *delim = s[0];
      *start_num = 1;
      size_t i = 1;
      size_t sp = 0;
      while (i < len && (s[i] == ' ' || s[i] == '\t')) {
        size_t col = indent_col + 1 + sp;
        sp += (s[i] == '\t') ? (4 - (col % 4)) : 1;
        i++;
      }
      if (i == len || s[i] == '\r') {
        *marker_cols = 2;
        *marker_bytes = i;
      } else if (sp > 4) {
        *marker_cols = 2;
        *marker_bytes = 2;
      } else {
        *marker_cols = 1 + sp;
        *marker_bytes = i;
      }
      return 1;
    }
    return 0;
  }
  if (isdigit((unsigned char)s[0])) {
    size_t d = 0;
    int num = 0;
    while (d < len && d < 9 && isdigit((unsigned char)s[d])) {
      num = num * 10 + (s[d] - '0');
      d++;
    }
    if (d < len && (s[d] == '.' || s[d] == ')') &&
        (d + 1 == len || s[d + 1] == ' ' || s[d + 1] == '\t' ||
         s[d + 1] == '\r')) {
      *ordered = 1;
      *delim = s[d];
      *start_num = num;
      size_t i = d + 1;
      size_t sp = 0;
      while (i < len && (s[i] == ' ' || s[i] == '\t')) {
        size_t col = indent_col + d + 1 + sp;
        sp += (s[i] == '\t') ? (4 - (col % 4)) : 1;
        i++;
      }
      if (i == len || s[i] == '\r') {
        *marker_cols = d + 2;
        *marker_bytes = i;
      } else if (sp > 4) {
        *marker_cols = d + 2;
        *marker_bytes = d + 2;
      } else {
        *marker_cols = d + 1 + sp;
        *marker_bytes = i;
      }
      return 1;
    }
  }
  return 0;
}

static int detect_html_block_type(const char *s, size_t len) {
  if (len < 3 || s[0] != '<')
    return 0;
  if (len >= 4 && memcmp(s, "<!--", 4) == 0)
    return 2;
  if (s[1] == '?')
    return 3;
  if (len >= 9 && memcmp(s, "<![CDATA[", 9) == 0)
    return 5;
  if (s[1] == '!' && len >= 3 && isupper((unsigned char)s[2]))
    return 4;

  size_t i = (s[1] == '/') ? 2 : 1;
  size_t ts = i;
  while (i < len && isalpha((unsigned char)s[i]))
    i++;
  size_t tl = i - ts;
  if (tl == 0)
    return 0;
  char tag[16];
  if (tl < sizeof(tag)) {
    for (size_t k = 0; k < tl; k++)
      tag[k] = (char)tolower((unsigned char)s[ts + k]);
    tag[tl] = '\0';
    int boundary =
        (i == len || s[i] == ' ' || s[i] == '\t' || s[i] == '>' ||
         s[i] == '\r' || (s[i] == '/' && i + 1 < len && s[i + 1] == '>'));
    if (boundary) {
      if (s[1] != '/' &&
          (strcmp(tag, "pre") == 0 || strcmp(tag, "script") == 0 ||
           strcmp(tag, "style") == 0 || strcmp(tag, "textarea") == 0))
        return 1;
      static const char *const type6[] = {
          "address",    "article",  "aside",   "base",     "basefont",
          "blockquote", "body",     "caption", "center",   "col",
          "colgroup",   "dd",       "details", "dialog",   "dir",
          "div",        "dl",       "dt",      "fieldset", "figcaption",
          "figure",     "footer",   "form",    "frame",    "frameset",
          "h1",         "h2",       "h3",      "h4",       "h5",
          "h6",         "head",     "header",  "hr",       "html",
          "iframe",     "legend",   "li",      "link",     "main",
          "menu",       "menuitem", "nav",     "noframes", "ol",
          "optgroup",   "option",   "p",       "param",    "search",
          "section",    "summary",  "table",   "tbody",    "td",
          "tfoot",      "th",       "thead",   "title",    "tr",
          "track",      "ul",       nullptr};
      for (size_t k = 0; type6[k] != nullptr; k++) {
        if (strcmp(tag, type6[k]) == 0)
          return 6;
      }
    }
  }
  size_t hlen = match_inline_html(s, len);
  if (hlen > 0) {
    size_t j = hlen;
    while (j < len && (s[j] == ' ' || s[j] == '\t' || s[j] == '\r'))
      j++;
    if (j == len)
      return 7;
  }
  return 0;
}

static int html_block_ends_on_line(int htype, const char *s, size_t len) {
  if (htype == 2)
    return md_memmem(s, len, "-->", 3) != nullptr;
  if (htype == 3)
    return md_memmem(s, len, "?>", 2) != nullptr;
  if (htype == 4)
    return memchr(s, '>', len) != nullptr;
  if (htype == 5)
    return md_memmem(s, len, "]]>", 3) != nullptr;
  if (htype == 1) {
    for (size_t i = 0; i + 5 < len; i++) {
      if (s[i] == '<' && s[i + 1] == '/') {
        if (i + 6 <= len && md_strncasecmp(s + i, "</pre>", 6) == 0)
          return 1;
        if (i + 9 <= len && md_strncasecmp(s + i, "</script>", 9) == 0)
          return 1;
        if (i + 8 <= len && md_strncasecmp(s + i, "</style>", 8) == 0)
          return 1;
        if (i + 11 <= len && md_strncasecmp(s + i, "</textarea>", 11) == 0)
          return 1;
      }
    }
  }
  return 0;
}

/* ---- GFM Pipe Table helpers ---- */

static int parse_table_delim_row(const char *s, size_t len, uint8_t *aligns,
                                 size_t max_cols, size_t *ncols_out) {
  if (memchr(s, '-', len) == nullptr)
    return 0;
  size_t i = 0;
  while (i < len && (s[i] == ' ' || s[i] == '\t'))
    i++;
  size_t e = len;
  while (e > i && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r'))
    e--;
  if (i >= e || memchr(s + i, '|', e - i) == nullptr)
    return 0;
  if (s[i] == '-' && i + 1 < e && (s[i + 1] == ' ' || s[i + 1] == '\t'))
    return 0;
  if (s[i] == '|')
    i++;
  if (e > i && s[e - 1] == '|')
    e--;
  size_t cols = 0;
  while (i <= e) {
    const char *bar = memchr(s + i, '|', e - i);
    size_t ce = bar ? (size_t)(bar - s) : e;
    size_t cs = i;
    while (cs < ce && (s[cs] == ' ' || s[cs] == '\t'))
      cs++;
    while (ce > cs && (s[ce - 1] == ' ' || s[ce - 1] == '\t'))
      ce--;
    if (cs >= ce)
      return 0;
    int left = 0, right = 0;
    if (s[cs] == ':') {
      left = 1;
      cs++;
    }
    if (ce > cs && s[ce - 1] == ':') {
      right = 1;
      ce--;
    }
    if (cs >= ce)
      return 0;
    for (size_t k = cs; k < ce; k++) {
      if (s[k] != '-')
        return 0;
    }
    if (cols < max_cols) {
      aligns[cols] = (left && right) ? MD_ALIGN_CENTER
                     : left          ? MD_ALIGN_LEFT
                     : right         ? MD_ALIGN_RIGHT
                                     : MD_ALIGN_NONE;
    }
    cols++;
    if (!bar)
      break;
    i = (size_t)(bar - s) + 1;
  }
  if (cols == 0)
    return 0;
  *ncols_out = cols;
  return 1;
}

static void set_table_cell_text(MdDoc *doc, uint32_t cell, const char *s,
                                size_t len) {
  if (len == 0)
    return;
  int has_esc_pipe = 0;
  for (size_t k = 0; k + 1 < len; k++) {
    if (s[k] == '\\' && s[k + 1] == '|') {
      has_esc_pipe = 1;
      break;
    }
  }
  if (!has_esc_pipe) {
    if (s >= doc->src && s <= doc->src + doc->src_len) {
      doc->nodes[cell].text_off = (uint32_t)(s - doc->src);
      doc->nodes[cell].text_len = (uint32_t)len;
    } else {
      uint32_t off = pool_copy(doc, s, len);
      if (off != UINT32_MAX) {
        doc->nodes[cell].text_off = off;
        doc->nodes[cell].text_len = (uint32_t)len;
        doc->nodes[cell].flags |= MD_F_TEXT_POOL;
      }
    }
    return;
  }
  int from_pool =
      (doc->pool != nullptr && s >= doc->pool && s < doc->pool + doc->pool_cap);
  size_t rel = from_pool ? (size_t)(s - doc->pool) : 0;
  uint32_t off = pool_alloc(doc, len);
  if (off == UINT32_MAX)
    return;
  if (from_pool)
    s = doc->pool + rel;
  char *dst = doc->pool + off;
  size_t w = 0;
  for (size_t k = 0; k < len;) {
    if (s[k] == '\\' && k + 1 < len && s[k + 1] == '|') {
      dst[w++] = '|';
      k += 2;
    } else {
      dst[w++] = s[k++];
    }
  }
  dst[w] = '\0';
  doc->nodes[cell].text_off = off;
  doc->nodes[cell].text_len = (uint32_t)w;
  doc->nodes[cell].flags |= MD_F_TEXT_POOL;
}

static size_t split_table_cells(const char *s, size_t len, const char **starts,
                                size_t *lens, size_t max_cols) {
  size_t i = 0;
  while (i < len && (s[i] == ' ' || s[i] == '\t'))
    i++;
  size_t e = len;
  while (e > i && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r'))
    e--;
  if (i < e && s[i] == '|')
    i++;
  if (e > i && s[e - 1] == '|' && !(e >= i + 2 && s[e - 2] == '\\'))
    e--;
  size_t cols = 0;
  while (i <= e && cols < max_cols) {
    size_t cs = i;
    size_t p = i;
    while (p < e) {
      if (s[p] == '\\' && p + 1 < e) {
        p += 2;
      } else if (s[p] == '|') {
        break;
      } else {
        p++;
      }
    }
    size_t ce = p;
    while (cs < ce && (s[cs] == ' ' || s[cs] == '\t'))
      cs++;
    while (ce > cs && (s[ce - 1] == ' ' || s[ce - 1] == '\t'))
      ce--;
    starts[cols] = s + cs;
    lens[cols] = ce - cs;
    cols++;
    if (p >= e)
      break;
    i = p + 1;
  }
  return cols;
}

/* ---- Link reference definitions at start of paragraph ---- */

static size_t try_consume_ref_defs(MdDoc *doc, const char *s, size_t len) {
  size_t pos = 0;
  while (pos < len) {
    size_t i = pos;
    while (i < len && s[i] == ' ' && i - pos < 3)
      i++;
    if (i >= len || s[i] != '[')
      break;
    i++;
    size_t ls = i;
    bool has_non_ws = false;
    while (i < len && s[i] != ']') {
      if (s[i] == '\\' && i + 1 < len) {
        has_non_ws = true;
        i += 2;
      } else if (s[i] == '[') {
        goto done;
      } else {
        if (!is_ws((unsigned char)s[i]))
          has_non_ws = true;
        i++;
      }
    }
    if (i >= len || s[i] != ']' || !has_non_ws || i - ls > 999 ||
        i + 1 >= len || s[i + 1] != ':')
      break;
    size_t ll = i - ls;
    i += 2;
    while (i < len && (s[i] == ' ' || s[i] == '\t'))
      i++;
    if (i < len && s[i] == '\n') {
      i++;
      while (i < len && (s[i] == ' ' || s[i] == '\t'))
        i++;
    }
    if (i >= len)
      break;
    size_t us = i, ue = i;
    bool angle_dest = false;
    if (s[i] == '<') {
      angle_dest = true;
      i++;
      us = i;
      while (i < len && s[i] != '>' && s[i] != '\n' && s[i] != '<') {
        if (s[i] == '\\' && i + 1 < len && s[i + 1] != '\n')
          i += 2;
        else
          i++;
      }
      if (i >= len || s[i] != '>')
        break;
      ue = i;
      i++;
    } else {
      us = i;
      int parens = 0;
      while (i < len && !is_ws((unsigned char)s[i]) &&
             (unsigned char)s[i] >= 0x20 && (unsigned char)s[i] != 0x7F) {
        if (s[i] == '\\' && i + 1 < len &&
            is_ascii_punct((unsigned char)s[i + 1])) {
          i += 2;
        } else if (s[i] == '(') {
          parens++;
          if (parens > 32)
            goto done;
          i++;
        } else if (s[i] == ')') {
          if (parens == 0)
            break;
          parens--;
          i++;
        } else {
          i++;
        }
      }
      if (parens != 0)
        break;
      ue = i;
    }
    if (!angle_dest && ue == us)
      break;

    size_t after_url = i;
    while (i < len && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r'))
      i++;
    bool had_ws = i > after_url;
    size_t url_line_end = i;
    bool url_ends_line = (i == len || s[i] == '\n');
    if (i < len && s[i] == '\n') {
      url_line_end = i + 1;
      had_ws = true;
      i++;
      while (i < len && (s[i] == ' ' || s[i] == '\t'))
        i++;
    }

    size_t ts = 0, te = 0;
    bool has_title = false;
    size_t line_end = 0;
    if (had_ws && i < len && (s[i] == '"' || s[i] == '\'' || s[i] == '(')) {
      char q = s[i];
      char cq = (q == '(') ? ')' : q;
      size_t j = i + 1;
      size_t cand_ts = j;
      bool title_ok = true;
      while (j < len && s[j] != cq) {
        if (s[j] == '\\' && j + 1 < len) {
          j += 2;
        } else if (q == '(' && s[j] == '(') {
          title_ok = false;
          break;
        } else if (s[j] == '\n') {
          /* Blank line inside title is forbidden. */
          size_t nl_next = j + 1;
          while (nl_next < len && (s[nl_next] == ' ' || s[nl_next] == '\t' ||
                                   s[nl_next] == '\r'))
            nl_next++;
          if (nl_next < len && s[nl_next] == '\n') {
            title_ok = false;
            break;
          }
          j++;
        } else {
          j++;
        }
      }
      if (title_ok && j < len && s[j] == cq) {
        size_t k = j + 1;
        while (k < len && (s[k] == ' ' || s[k] == '\t' || s[k] == '\r'))
          k++;
        if (k == len || s[k] == '\n') {
          ts = cand_ts;
          te = j;
          has_title = true;
          line_end = (k < len && s[k] == '\n') ? k + 1 : k;
        }
      }
    }

    if (!has_title) {
      if (!url_ends_line)
        break;
      line_end = url_line_end;
    }

    uint32_t uoff = 0, ulen = 0, toff = 0, tlen = 0;
    bool uip = false, tip = false;
    if (ue > us)
      uoff = unescape_slice(doc, s + us, ue - us, &ulen, &uip);
    if (has_title && te > ts)
      toff = unescape_slice(doc, s + ts, te - ts, &tlen, &tip);
    ref_table_insert(doc, s + ls, ll, uoff, ulen, uip, toff, tlen, tip);
    pos = line_end;
  }
done:
  return pos;
}

/* ---- Block Parser ---- */

typedef struct {
  char *data;
  size_t len;
  size_t cap;
  bool failed;
} ScratchBuf;

static void sbuf_append(ScratchBuf *b, const char *s, size_t n) {
  if (n == 0 || b->failed)
    return;
  size_t need = 0;
  if (ckd_add(&need, b->len, n) || ckd_add(&need, need, 1)) {
    b->failed = true;
    return;
  }
  if (need > b->cap) {
    size_t nc = b->cap == 0 ? 512 : b->cap;
    while (nc < need) {
      if (ckd_mul(&nc, nc, 2)) {
        nc = need;
        break;
      }
    }
    char *nd = realloc(b->data, nc);
    if (nd == nullptr) {
      b->failed = true;
      return;
    }
    b->data = nd;
    b->cap = nc;
  }
  memcpy(b->data + b->len, s, n);
  b->len += n;
  b->data[b->len] = '\0';
}

static void sbuf_append_char(ScratchBuf *b, char c) { sbuf_append(b, &c, 1); }

typedef struct {
  const char *s;
  size_t len;
  uint8_t lazy;
  uint8_t col_mod4;
} LineView;

static size_t count_indent_lv(LineView lv, size_t *bytes_out) {
  return count_indent_at(lv.s, lv.len, lv.col_mod4, bytes_out);
}

static void parse_blocks(MdDoc *doc, uint32_t parent, const LineView *lines,
                         size_t nlines, uint8_t base_col, const char *file_path,
                         bool collect_meta, int depth,
                         int *had_direct_blank_out);

static bool is_math_fence_open(const char *s, size_t len, int *kind_out,
                               const char **inline_s, size_t *inline_l) {
  /* kind 1: $$ ... $$ (single-line) or $$ (multi-line)
   * kind 2: \\[ ... \\] (single-line) or \\[ (multi-line) */
  *inline_s = nullptr;
  *inline_l = 0;
  size_t end = len;
  while (end > 0 && (s[end - 1] == ' ' || s[end - 1] == '\t'))
    end--;
  if (end >= 2 && s[0] == '$' && s[1] == '$') {
    if (end == 2) {
      *kind_out = 1;
      return true;
    }
    if (end >= 4 && s[end - 2] == '$' && s[end - 1] == '$') {
      const char *cs = s + 2;
      size_t cl = end - 4;
      /* Ensure no unescaped $$ inside */
      bool inner_dd = false;
      for (size_t k = 0; k + 1 < cl; k++) {
        if (cs[k] == '\\' && k + 1 < cl) {
          k++;
          continue;
        }
        if (cs[k] == '$' && cs[k + 1] == '$') {
          inner_dd = true;
          break;
        }
      }
      if (!inner_dd) {
        while (cl > 0 && (*cs == ' ' || *cs == '\t')) {
          cs++;
          cl--;
        }
        while (cl > 0 && (cs[cl - 1] == ' ' || cs[cl - 1] == '\t'))
          cl--;
        *kind_out = 1;
        *inline_s = cs;
        *inline_l = cl;
        return true;
      }
    }
  }
  if (end >= 3 && s[0] == '\\' && s[1] == '\\' && s[2] == '[') {
    if (end == 3) {
      *kind_out = 2;
      return true;
    }
    if (end >= 6 && s[end - 3] == '\\' && s[end - 2] == '\\' &&
        s[end - 1] == ']') {
      const char *cs = s + 3;
      size_t cl = end - 6;
      while (cl > 0 && (*cs == ' ' || *cs == '\t')) {
        cs++;
        cl--;
      }
      while (cl > 0 && (cs[cl - 1] == ' ' || cs[cl - 1] == '\t'))
        cl--;
      *kind_out = 2;
      *inline_s = cs;
      *inline_l = cl;
      return true;
    }
  }
  return false;
}

static bool is_math_fence_close(const char *s, size_t len, int kind) {
  size_t end = len;
  while (end > 0 && (s[end - 1] == ' ' || s[end - 1] == '\t'))
    end--;
  if (kind == 1)
    return end == 2 && s[0] == '$' && s[1] == '$';
  if (kind == 2)
    return end == 3 && s[0] == '\\' && s[1] == '\\' && s[2] == ']';
  return false;
}

static int line_breaks_lazy(LineView lv) {
  size_t b = 0;
  size_t ind = count_indent(lv.s, lv.len, &b);
  if (ind >= 4 || b >= lv.len)
    return 0;
  const char *t = lv.s + b;
  size_t tl = lv.len - b;
  int hl = 0, ord = 0, snum = 1, mkind = 0;
  char fc = 0, ldel = 0;
  size_t fl = 0, il = 0, hsl = 0, mc = 0, mb = 0, ac = 0, atl = 0, aal = 0,
         ml = 0;
  const char *hs = nullptr, *is = nullptr, *ats = nullptr, *aas = nullptr,
             *ms = nullptr;
  if (t[0] == '>' || is_thematic_break(t, tl) ||
      parse_atx_heading(t, tl, &hl, &hs, &hsl) ||
      parse_fence_open(t, tl, &fc, &fl, &is, &il) ||
      is_math_fence_open(t, tl, &mkind, &ms, &ml) ||
      parse_admon_open(t, tl, &ac, &ats, &atl, &aas, &aal) ||
      count_admon_close_colons(t, tl) >= 3 ||
      detect_html_block_type(t, tl) > 0 ||
      parse_list_marker(t, tl, ind, &ord, &ldel, &snum, &mc, &mb))
    return 1;
  return 0;
}

static int line_can_lazy_continue(LineView lv, int depth) {
  if (depth > 16 || is_blank_line(lv.s, lv.len))
    return 0;
  size_t b = 0;
  size_t ind = count_indent(lv.s, lv.len, &b);
  if (ind >= 4 || b >= lv.len)
    return 0;
  const char *t = lv.s + b;
  size_t tl = lv.len - b;
  int hl = 0, ord = 0, snum = 1;
  char fc = 0, ldel = 0;
  size_t fl = 0, il = 0, hsl = 0, mc = 0, mb = 0, ac = 0, atl = 0, aal = 0;
  const char *hs = nullptr, *is = nullptr, *ats = nullptr, *aas = nullptr;
  if (is_thematic_break(t, tl) || parse_atx_heading(t, tl, &hl, &hs, &hsl) ||
      parse_fence_open(t, tl, &fc, &fl, &is, &il) ||
      parse_admon_open(t, tl, &ac, &ats, &atl, &aas, &aal) ||
      count_admon_close_colons(t, tl) >= 3 || detect_html_block_type(t, tl) > 0)
    return 0;
  if (t[0] == '>') {
    size_t skip = 1;
    if (skip < tl && t[skip] == ' ')
      skip++;
    return line_can_lazy_continue((LineView){t + skip, tl - skip, 0, 0},
                                  depth + 1);
  }
  if (parse_list_marker(t, tl, ind, &ord, &ldel, &snum, &mc, &mb)) {
    return line_can_lazy_continue((LineView){t + mb, tl - mb, 0, 0}, depth + 1);
  }
  return 1;
}

static bool push_alloc_ptr(MdDoc *doc, char ***allocs, size_t *an, size_t *acap,
                           char *ptr) {
  if (*an == *acap) {
    size_t nc = *acap == 0 ? 8 : 0;
    size_t bytes = 0;
    if ((*acap != 0 && ckd_mul(&nc, *acap, 2)) ||
        ckd_mul(&bytes, nc, sizeof(**allocs))) {
      doc->parse_error = true;
      return false;
    }
    char **na = realloc(*allocs, bytes);
    if (na == nullptr) {
      doc->parse_error = true;
      return false;
    }
    *allocs = na;
    *acap = nc;
  }
  (*allocs)[(*an)++] = ptr;
  return true;
}

static bool push_line_view(MdDoc *doc, LineView **arr, size_t *n, size_t *cap,
                           LineView lv) {
  if (*n == *cap) {
    size_t nc = *cap == 0 ? 16 : 0;
    size_t bytes = 0;
    if ((*cap != 0 && ckd_mul(&nc, *cap, 2)) ||
        ckd_mul(&bytes, nc, sizeof(**arr))) {
      doc->parse_error = true;
      return false;
    }
    LineView *na = realloc(*arr, bytes);
    if (na == nullptr) {
      doc->parse_error = true;
      return false;
    }
    *arr = na;
    *cap = nc;
  }
  (*arr)[(*n)++] = lv;
  return true;
}

static LineView strip_columns_alloc(MdDoc *doc, LineView lv, size_t cols,
                                    char ***allocs, size_t *an, size_t *acap) {
  size_t i = 0;
  size_t c = lv.col_mod4;
  size_t target = lv.col_mod4 + cols;
  uint8_t out_mod4 = (uint8_t)(target & 3);
  while (i < lv.len && c < target) {
    if (lv.s[i] == ' ') {
      c++;
      i++;
    } else if (lv.s[i] == '\t') {
      size_t adv = 4 - (c % 4);
      if (c + adv > target) {
        size_t rem_sp = c + adv - target;
        size_t rest_len = lv.len - (i + 1);
        char *eb = malloc(rem_sp + rest_len + 1);
        if (eb == nullptr) {
          doc->parse_error = true;
          return (LineView){"", 0, 0, out_mod4};
        }
        memset(eb, ' ', rem_sp);
        if (rest_len > 0)
          memcpy(eb + rem_sp, lv.s + i + 1, rest_len);
        eb[rem_sp + rest_len] = '\0';
        if (!push_alloc_ptr(doc, allocs, an, acap, eb)) {
          free(eb);
          return (LineView){"", 0, 0, out_mod4};
        }
        return (LineView){eb, rem_sp + rest_len, 0, out_mod4};
      }
      c += adv;
      i++;
    } else {
      break;
    }
  }
  return (LineView){lv.s + i, lv.len - i, 0, (uint8_t)(c & 3)};
}

static void sbuf_append_strip_cols(ScratchBuf *b, LineView lv, size_t cols) {
  size_t i = 0;
  size_t c = lv.col_mod4;
  size_t target = lv.col_mod4 + cols;
  while (i < lv.len && c < target) {
    if (lv.s[i] == ' ') {
      c++;
      i++;
    } else if (lv.s[i] == '\t') {
      size_t adv = 4 - (c % 4);
      if (c + adv > target) {
        size_t rem_sp = c + adv - target;
        for (size_t s = 0; s < rem_sp; s++)
          sbuf_append_char(b, ' ');
        i++;
        break;
      }
      c += adv;
      i++;
    } else {
      break;
    }
  }
  sbuf_append(b, lv.s + i, lv.len - i);
}

static LineView strip_columns(LineView lv, size_t cols) {
  size_t i = 0;
  size_t c = lv.col_mod4;
  size_t target = lv.col_mod4 + cols;
  while (i < lv.len && c < target) {
    if (lv.s[i] == ' ') {
      c++;
      i++;
    } else if (lv.s[i] == '\t') {
      size_t adv = 4 - (c % 4);
      if (c + adv > target)
        break;
      c += adv;
      i++;
    } else {
      break;
    }
  }
  return (LineView){lv.s + i, lv.len - i, 0, (uint8_t)(c & 3)};
}

static uint32_t finalize_paragraph(MdDoc *doc, uint32_t parent,
                                   const char *raw_s, size_t raw_len,
                                   int raw_in_src, uint8_t col) {
  if (raw_len == 0)
    return 0;
  size_t consumed = try_consume_ref_defs(doc, raw_s, raw_len);
  if (consumed >= raw_len)
    return 0;
  raw_s += consumed;
  raw_len -= consumed;
  while (raw_len > 0 &&
         (raw_s[0] == ' ' || raw_s[0] == '\t' || raw_s[0] == '\n')) {
    raw_s++;
    raw_len--;
  }
  while (raw_len > 0 &&
         (raw_s[raw_len - 1] == ' ' || raw_s[raw_len - 1] == '\t' ||
          raw_s[raw_len - 1] == '\n' || raw_s[raw_len - 1] == '\r'))
    raw_len--;
  if (raw_len == 0)
    return 0;

  uint32_t pid = node_new(doc, MD_PARAGRAPH);
  if (pid == 0)
    return 0;
  doc->nodes[pid].col = col;
  if (raw_in_src && raw_s >= doc->src && raw_s <= doc->src + doc->src_len) {
    doc->nodes[pid].text_off = (uint32_t)(raw_s - doc->src);
    doc->nodes[pid].text_len = (uint32_t)raw_len;
  } else {
    uint32_t off = pool_copy(doc, raw_s, raw_len);
    if (off == UINT32_MAX)
      return 0;
    doc->nodes[pid].text_off = off;
    doc->nodes[pid].text_len = (uint32_t)raw_len;
    doc->nodes[pid].flags |= MD_F_TEXT_POOL;
  }
  node_append(doc, parent, pid);
  return pid;
}

static void parse_blocks(MdDoc *doc, uint32_t parent, const LineView *lines,
                         size_t nlines, uint8_t base_col, const char *file_path,
                         bool collect_meta, int depth,
                         int *had_direct_blank_out) {
  if (had_direct_blank_out != nullptr)
    *had_direct_blank_out = 0;
  if (doc->parse_error)
    return;
  ScratchBuf pbuf = {};
  const char *p_src_start = nullptr;
  const char *p_src_end = nullptr;
  int p_contiguous = 0;
  uint8_t p_col = base_col;
  int saw_blank_after_child = 0;

  size_t i = 0;
  while (i < nlines && !doc->parse_error) {
    LineView lv = lines[i];
    if (is_blank_line(lv.s, lv.len)) {
      if (pbuf.len > 0 || p_contiguous) {
        if (p_contiguous)
          finalize_paragraph(doc, parent, p_src_start,
                             (size_t)(p_src_end - p_src_start), 1, p_col);
        else
          finalize_paragraph(doc, parent, pbuf.data, pbuf.len, 0, p_col);
        pbuf.len = 0;
        p_contiguous = 0;
      }
      if (doc->nodes[parent].first_child != 0)
        saw_blank_after_child = 1;
      i++;
      continue;
    }

    if (saw_blank_after_child) {
      if (had_direct_blank_out != nullptr)
        *had_direct_blank_out = 1;
      saw_blank_after_child = 0;
    }

    size_t ind_bytes = 0;
    size_t indent = count_indent_lv(lv, &ind_bytes);
    const char *trimmed = lv.s + ind_bytes;
    size_t tlen = lv.len - ind_bytes;
    uint8_t cur_col = (uint8_t)(base_col + (indent < 200 ? indent : 200));

    int in_para = (pbuf.len > 0 || p_contiguous);

    /* 1. Indented code block (>= 4 spaces, only outside paragraph) */
    if (!in_para && indent >= 4) {
      if (doc->meta_only) {
        size_t j = i;
        size_t last_nonblank = i;
        while (j < nlines) {
          if (is_blank_line(lines[j].s, lines[j].len)) {
            j++;
            continue;
          }
          size_t jb = 0;
          if (count_indent_lv(lines[j], &jb) < 4)
            break;
          last_nonblank = j + 1;
          j++;
        }
        uint32_t cid = node_new(doc, MD_CODE_BLOCK);
        if (cid != 0) {
          doc->nodes[cid].col = cur_col;
          node_append(doc, parent, cid);
        }
        i = last_nonblank;
        continue;
      }
      ScratchBuf cbuf = {};
      size_t j = i;
      size_t last_nonblank = i;
      size_t last_nonblank_len = 0;
      while (j < nlines) {
        if (is_blank_line(lines[j].s, lines[j].len)) {
          sbuf_append_strip_cols(&cbuf, lines[j], 4);
          sbuf_append_char(&cbuf, '\n');
          j++;
          continue;
        }
        size_t jb = 0;
        size_t jind = count_indent_lv(lines[j], &jb);
        if (jind < 4)
          break;
        sbuf_append_strip_cols(&cbuf, lines[j], 4);
        sbuf_append_char(&cbuf, '\n');
        last_nonblank = j + 1;
        last_nonblank_len = cbuf.len;
        j++;
      }
      cbuf.len = last_nonblank_len;
      if (cbuf.failed) {
        doc->parse_error = true;
      } else {
        uint32_t cid = node_new(doc, MD_CODE_BLOCK);
        if (cid != 0) {
          doc->nodes[cid].col = cur_col;
          uint32_t coff = pool_copy(doc, cbuf.data ? cbuf.data : "", cbuf.len);
          if (coff != UINT32_MAX) {
            doc->nodes[cid].text_off = coff;
            doc->nodes[cid].text_len = (uint32_t)cbuf.len;
            doc->nodes[cid].flags |= MD_F_TEXT_POOL;
            node_append(doc, parent, cid);
          }
        }
      }
      free(cbuf.data);
      i = last_nonblank;
      continue;
    }

    /* 2. Setext heading underline (when in paragraph; never on lazy line) */
    if (!lv.lazy && in_para && indent < 4) {
      int slevel = is_setext_underline(trimmed, tlen);
      if (slevel > 0) {
        const char *ps = p_contiguous ? p_src_start : pbuf.data;
        size_t pl = p_contiguous ? (size_t)(p_src_end - p_src_start) : pbuf.len;
        size_t consumed = try_consume_ref_defs(doc, ps, pl);
        if (consumed < pl) {
          ps += consumed;
          pl -= consumed;
          while (pl > 0 && is_ws((unsigned char)ps[0])) {
            ps++;
            pl--;
          }
          while (pl > 0 && is_ws((unsigned char)ps[pl - 1]))
            pl--;
          const char *id_s = nullptr;
          size_t id_l = 0;
          pl = strip_heading_id(ps, pl, &id_s, &id_l);
          uint32_t hid = node_new(doc, MD_HEADING);
          if (hid != 0) {
            doc->nodes[hid].info = (uint8_t)slevel;
            doc->nodes[hid].col = p_col;
            if (p_contiguous && ps >= doc->src &&
                ps <= doc->src + doc->src_len) {
              doc->nodes[hid].text_off = (uint32_t)(ps - doc->src);
              doc->nodes[hid].text_len = (uint32_t)pl;
            } else {
              uint32_t hoff = pool_copy(doc, ps, pl);
              if (hoff != UINT32_MAX) {
                doc->nodes[hid].text_off = hoff;
                doc->nodes[hid].text_len = (uint32_t)pl;
                doc->nodes[hid].flags |= MD_F_TEXT_POOL;
              }
            }
            if (id_s != nullptr)
              set_heading_anchor(doc, hid, id_s, id_l, file_path, collect_meta);
            node_append(doc, parent, hid);
          }
          pbuf.len = 0;
          p_contiguous = 0;
          i++;
          continue;
        }
      }
    }

    /* 3. GFM Pipe Table (check last line of open paragraph against delim row;
     * never on a lazy continuation line) */
    if (!lv.lazy && in_para && indent < 4) {
      uint8_t aligns[64];
      size_t ncols = 0;
      if (parse_table_delim_row(trimmed, tlen, aligns, 64, &ncols)) {
        const char *ps = p_contiguous ? p_src_start : pbuf.data;
        size_t pl = p_contiguous ? (size_t)(p_src_end - p_src_start) : pbuf.len;
        /* Isolate last line of paragraph as candidate header row */
        const char *hdr_s = ps;
        size_t hdr_l = pl;
        const char *last_nl = nullptr;
        for (size_t k = pl; k > 0; k--) {
          if (ps[k - 1] == '\n') {
            last_nl = ps + k - 1;
            break;
          }
        }
        if (last_nl != nullptr) {
          hdr_s = last_nl + 1;
          hdr_l = pl - (size_t)(hdr_s - ps);
        }
        if (memchr(hdr_s, '|', hdr_l) != nullptr) {
          const char *hstarts[64];
          size_t hlens[64];
          size_t hcols = split_table_cells(hdr_s, hdr_l, hstarts, hlens, 64);
          if (hcols == ncols) {
            /* Emit any earlier lines before the table header as a paragraph */
            if (last_nl != nullptr) {
              finalize_paragraph(doc, parent, ps, (size_t)(last_nl - ps),
                                 p_contiguous, p_col);
            }
            uint32_t tid = node_new(doc, MD_TABLE);
            uint32_t thead = node_new(doc, MD_TABLE_HEAD);
            uint32_t hrow = node_new(doc, MD_TABLE_ROW);
            if (tid && thead && hrow) {
              doc->nodes[tid].col = p_col;
              node_append(doc, parent, tid);
              node_append(doc, tid, thead);
              node_append(doc, thead, hrow);
              for (size_t c = 0; c < ncols; c++) {
                uint32_t cell = node_new(doc, MD_TABLE_CELL);
                if (cell) {
                  doc->nodes[cell].flags |= MD_F_TABLE_TH;
                  doc->nodes[cell].info = aligns[c];
                  set_table_cell_text(doc, cell, hstarts[c], hlens[c]);
                  node_append(doc, hrow, cell);
                }
              }
              pbuf.len = 0;
              p_contiguous = 0;
              i++;
              uint32_t tbody = 0;
              while (i < nlines && !is_blank_line(lines[i].s, lines[i].len)) {
                size_t rb = 0;
                size_t rind = count_indent(lines[i].s, lines[i].len, &rb);
                const char *rs = lines[i].s + rb;
                size_t rl = lines[i].len - rb;
                if (rind >= 4 || line_breaks_lazy(lines[i]))
                  break;
                if (tbody == 0) {
                  tbody = node_new(doc, MD_TABLE_BODY);
                  if (tbody)
                    node_append(doc, tid, tbody);
                }
                uint32_t brow = node_new(doc, MD_TABLE_ROW);
                if (brow && tbody) {
                  node_append(doc, tbody, brow);
                  const char *cstarts[64];
                  size_t clens[64];
                  size_t cc = split_table_cells(rs, rl, cstarts, clens, 64);
                  for (size_t c = 0; c < ncols; c++) {
                    uint32_t cell = node_new(doc, MD_TABLE_CELL);
                    if (cell) {
                      doc->nodes[cell].info = aligns[c];
                      if (c < cc && clens[c] > 0)
                        set_table_cell_text(doc, cell, cstarts[c], clens[c]);
                      node_append(doc, brow, cell);
                    }
                  }
                }
                i++;
              }
              continue;
            }
          }
        }
      }
    }

    /* 4. Block-interrupting constructs (when indent < 4 and not lazy) */
    if (!lv.lazy && indent < 4) {
      /* 4a. ATX Heading */
      int hlevel = 0;
      const char *hs = nullptr;
      size_t hl = 0;
      if (parse_atx_heading(trimmed, tlen, &hlevel, &hs, &hl)) {
        if (in_para) {
          if (p_contiguous)
            finalize_paragraph(doc, parent, p_src_start,
                               (size_t)(p_src_end - p_src_start), 1, p_col);
          else
            finalize_paragraph(doc, parent, pbuf.data, pbuf.len, 0, p_col);
          pbuf.len = 0;
          p_contiguous = 0;
        }
        const char *id_s = nullptr;
        size_t id_l = 0;
        hl = strip_heading_id(hs, hl, &id_s, &id_l);
        uint32_t hid = node_new(doc, MD_HEADING);
        if (hid != 0) {
          doc->nodes[hid].info = (uint8_t)hlevel;
          doc->nodes[hid].col = cur_col;
          if (hs >= doc->src && hs <= doc->src + doc->src_len) {
            doc->nodes[hid].text_off = (uint32_t)(hs - doc->src);
            doc->nodes[hid].text_len = (uint32_t)hl;
          } else {
            uint32_t hoff = pool_copy(doc, hs, hl);
            if (hoff != UINT32_MAX) {
              doc->nodes[hid].text_off = hoff;
              doc->nodes[hid].text_len = (uint32_t)hl;
              doc->nodes[hid].flags |= MD_F_TEXT_POOL;
            }
          }
          if (id_s != nullptr)
            set_heading_anchor(doc, hid, id_s, id_l, file_path, collect_meta);
          node_append(doc, parent, hid);
        }
        i++;
        continue;
      }

      /* 4b. Fenced Code Block */
      char fch = 0;
      size_t flen = 0;
      const char *info_s = nullptr;
      size_t info_l = 0;
      if (parse_fence_open(trimmed, tlen, &fch, &flen, &info_s, &info_l)) {
        if (in_para) {
          if (p_contiguous)
            finalize_paragraph(doc, parent, p_src_start,
                               (size_t)(p_src_end - p_src_start), 1, p_col);
          else
            finalize_paragraph(doc, parent, pbuf.data, pbuf.len, 0, p_col);
          pbuf.len = 0;
          p_contiguous = 0;
        }
        size_t j = i + 1;
        if (doc->meta_only) {
          while (j < nlines) {
            size_t jb = 0;
            size_t jind = count_indent(lines[j].s, lines[j].len, &jb);
            if (jind < 4 &&
                is_fence_close(lines[j].s + jb, lines[j].len - jb, fch, flen)) {
              j++;
              break;
            }
            j++;
          }
          uint32_t cid = node_new(doc, MD_CODE_BLOCK);
          if (cid != 0) {
            doc->nodes[cid].col = cur_col;
            doc->nodes[cid].flags |= MD_F_FENCED;
            node_append(doc, parent, cid);
          }
          i = j;
          continue;
        }
        int can_zero_copy =
            (indent == 0 && j < nlines && lines[j].s >= doc->src &&
             lines[j].s <= doc->src + doc->src_len);
        const char *zc_start = can_zero_copy ? lines[j].s : nullptr;
        const char *zc_end = zc_start;
        ScratchBuf cbuf = {};
        while (j < nlines) {
          size_t jb = 0;
          size_t jind = count_indent(lines[j].s, lines[j].len, &jb);
          if (jind < 4 &&
              is_fence_close(lines[j].s + jb, lines[j].len - jb, fch, flen)) {
            j++;
            break;
          }
          if (can_zero_copy && lines[j].s == zc_end) {
            const char *le = lines[j].s + lines[j].len;
            if (le < doc->src + doc->src_len && *le == '\n') {
              zc_end = le + 1;
            } else {
              sbuf_append(&cbuf, zc_start, (size_t)(zc_end - zc_start));
              can_zero_copy = 0;
              sbuf_append(&cbuf, lines[j].s, lines[j].len);
              sbuf_append_char(&cbuf, '\n');
            }
          } else {
            if (can_zero_copy) {
              sbuf_append(&cbuf, zc_start, (size_t)(zc_end - zc_start));
              can_zero_copy = 0;
            }
            LineView sub =
                indent > 0 ? strip_columns(lines[j], indent) : lines[j];
            sbuf_append(&cbuf, sub.s, sub.len);
            sbuf_append_char(&cbuf, '\n');
          }
          j++;
        }
        if (cbuf.failed) {
          doc->parse_error = true;
        } else {
          uint32_t cid = node_new(doc, MD_CODE_BLOCK);
          if (cid != 0) {
            doc->nodes[cid].col = cur_col;
            doc->nodes[cid].flags |= MD_F_FENCED;
            if (can_zero_copy && zc_end > zc_start) {
              doc->nodes[cid].text_off = (uint32_t)(zc_start - doc->src);
              doc->nodes[cid].text_len = (uint32_t)(zc_end - zc_start);
            } else if (cbuf.len > 0) {
              uint32_t coff = pool_copy(doc, cbuf.data, cbuf.len);
              if (coff != UINT32_MAX) {
                doc->nodes[cid].text_off = coff;
                doc->nodes[cid].text_len = (uint32_t)cbuf.len;
                doc->nodes[cid].flags |= MD_F_TEXT_POOL;
              }
            }
            if (info_l > 0) {
              uint32_t il = 0;
              bool ip = false;
              uint32_t io = unescape_slice(doc, info_s, info_l, &il, &ip);
              doc->nodes[cid].aux_off = io;
              doc->nodes[cid].aux_len = il;
              if (ip)
                doc->nodes[cid].flags |= MD_F_AUX_POOL;
            }
            node_append(doc, parent, cid);
          }
        }
        free(cbuf.data);
        i = j;
        continue;
      }

      /* 4b2. Display Math Block: $$ ... $$ or \\[ ... \\] */
      int mkind = 0;
      const char *minline_s = nullptr;
      size_t minline_l = 0;
      if (is_math_fence_open(trimmed, tlen, &mkind, &minline_s, &minline_l)) {
        if (in_para) {
          if (p_contiguous)
            finalize_paragraph(doc, parent, p_src_start,
                               (size_t)(p_src_end - p_src_start), 1, p_col);
          else
            finalize_paragraph(doc, parent, pbuf.data, pbuf.len, 0, p_col);
          pbuf.len = 0;
          p_contiguous = 0;
        }
        if (minline_s != nullptr) {
          uint32_t mid = node_new(doc, MD_MATH_BLOCK);
          if (mid != 0) {
            doc->nodes[mid].col = cur_col;
            if (minline_s >= doc->src && minline_s <= doc->src + doc->src_len) {
              doc->nodes[mid].text_off = (uint32_t)(minline_s - doc->src);
              doc->nodes[mid].text_len = (uint32_t)minline_l;
            } else if (minline_l > 0) {
              uint32_t moff = pool_copy(doc, minline_s, minline_l);
              if (moff != UINT32_MAX) {
                doc->nodes[mid].text_off = moff;
                doc->nodes[mid].text_len = (uint32_t)minline_l;
                doc->nodes[mid].flags |= MD_F_TEXT_POOL;
              }
            }
            node_append(doc, parent, mid);
          }
          i++;
          continue;
        }
        size_t j = i + 1;
        ScratchBuf mbuf = {};
        while (j < nlines) {
          size_t jb = 0;
          size_t jind = count_indent(lines[j].s, lines[j].len, &jb);
          if (jind < 4 &&
              is_math_fence_close(lines[j].s + jb, lines[j].len - jb, mkind)) {
            j++;
            break;
          }
          if (!doc->meta_only) {
            if (mbuf.len > 0)
              sbuf_append_char(&mbuf, '\n');
            LineView sub =
                indent > 0 ? strip_columns(lines[j], indent) : lines[j];
            sbuf_append(&mbuf, sub.s, sub.len);
          }
          j++;
        }
        if (mbuf.failed) {
          doc->parse_error = true;
        } else {
          uint32_t mid = node_new(doc, MD_MATH_BLOCK);
          if (mid != 0) {
            doc->nodes[mid].col = cur_col;
            if (mbuf.len > 0) {
              uint32_t moff = pool_copy(doc, mbuf.data, mbuf.len);
              if (moff != UINT32_MAX) {
                doc->nodes[mid].text_off = moff;
                doc->nodes[mid].text_len = (uint32_t)mbuf.len;
                doc->nodes[mid].flags |= MD_F_TEXT_POOL;
              }
            }
            node_append(doc, parent, mid);
          }
        }
        free(mbuf.data);
        i = j;
        continue;
      }

      /* 4c. Native mmdoc Admonition: :::+ type / :::+ {.type #anchor} */
      size_t open_colons = 0;
      const char *atype_s = nullptr, *aanc_s = nullptr;
      size_t atype_l = 0, aanc_l = 0;
      if (depth < 32 && parse_admon_open(trimmed, tlen, &open_colons, &atype_s,
                                         &atype_l, &aanc_s, &aanc_l)) {
        size_t j = i + 1;
        int nested = 0;
        int found_close = 0;
        while (j < nlines) {
          size_t jb = 0;
          size_t jind = count_indent(lines[j].s, lines[j].len, &jb);
          const char *jt = lines[j].s + jb;
          size_t jtl = lines[j].len - jb;
          if (jind < 4) {
            size_t nc = 0;
            const char *dt, *da;
            size_t dtl, dal;
            if (parse_admon_open(jt, jtl, &nc, &dt, &dtl, &da, &dal)) {
              nested++;
            } else {
              size_t cc = count_admon_close_colons(jt, jtl);
              if (cc >= 3) {
                if (nested == 0 && cc >= open_colons) {
                  found_close = 1;
                  break;
                }
                if (nested > 0)
                  nested--;
              }
            }
          }
          j++;
        }
        if (found_close) {
          if (in_para) {
            if (p_contiguous)
              finalize_paragraph(doc, parent, p_src_start,
                                 (size_t)(p_src_end - p_src_start), 1, p_col);
            else
              finalize_paragraph(doc, parent, pbuf.data, pbuf.len, 0, p_col);
            pbuf.len = 0;
            p_contiguous = 0;
          }
          uint32_t aid = node_new(doc, MD_ADMONITION);
          if (aid != 0) {
            doc->nodes[aid].col = cur_col;
            if (j > i + 1) {
              if (!is_blank_line(lines[i + 1].s, lines[i + 1].len))
                doc->nodes[aid].info |= MD_ADMON_TIGHT_OPEN;
              if (!is_blank_line(lines[j - 1].s, lines[j - 1].len))
                doc->nodes[aid].info |= MD_ADMON_TIGHT_CLOSE;
            }
            if (atype_s >= doc->src && atype_s <= doc->src + doc->src_len) {
              doc->nodes[aid].aux_off = (uint32_t)(atype_s - doc->src);
              doc->nodes[aid].aux_len = (uint32_t)atype_l;
            } else {
              uint32_t atoff = pool_copy(doc, atype_s, atype_l);
              if (atoff != UINT32_MAX) {
                doc->nodes[aid].aux_off = atoff;
                doc->nodes[aid].aux_len = (uint32_t)atype_l;
                doc->nodes[aid].flags |= MD_F_AUX_POOL;
              }
            }
            if (aanc_s != nullptr && aanc_l > 0) {
              uint32_t ao = 0;
              uint8_t aip = 0;
              bool aok = true;
              if (aanc_s >= doc->src && aanc_s <= doc->src + doc->src_len) {
                ao = (uint32_t)(aanc_s - doc->src);
              } else {
                ao = pool_copy(doc, aanc_s, aanc_l);
                aip = 1;
                if (ao == UINT32_MAX)
                  aok = false;
              }
              if (aok)
                add_extra(doc, aid, ao, (uint32_t)aanc_l, aip, 0);
              if (collect_meta)
                record_anchor(doc, aanc_s - 1, aanc_l + 1, file_path);
            }
            node_append(doc, parent, aid);
            if (j > i + 1) {
              parse_blocks(doc, aid, lines + i + 1, j - (i + 1), cur_col,
                           file_path, collect_meta, depth + 1, nullptr);
            }
          }
          i = j + 1;
          continue;
        }
      }

      /* 4d. Thematic break */
      if (is_thematic_break(trimmed, tlen)) {
        if (in_para) {
          if (p_contiguous)
            finalize_paragraph(doc, parent, p_src_start,
                               (size_t)(p_src_end - p_src_start), 1, p_col);
          else
            finalize_paragraph(doc, parent, pbuf.data, pbuf.len, 0, p_col);
          pbuf.len = 0;
          p_contiguous = 0;
        }
        uint32_t hr = node_new(doc, MD_THEMATIC_BREAK);
        if (hr != 0) {
          doc->nodes[hr].col = cur_col;
          node_append(doc, parent, hr);
        }
        i++;
        continue;
      }

      /* 4e. Blockquote */
      if (depth < 32 && trimmed[0] == '>') {
        if (in_para) {
          if (p_contiguous)
            finalize_paragraph(doc, parent, p_src_start,
                               (size_t)(p_src_end - p_src_start), 1, p_col);
          else
            finalize_paragraph(doc, parent, pbuf.data, pbuf.len, 0, p_col);
          pbuf.len = 0;
          p_contiguous = 0;
        }
        LineView *qlines = nullptr;
        size_t qn = 0, qcap = 0;
        char **qallocs = nullptr;
        size_t qan = 0, qacap = 0;
        size_t j = i;
        int last_was_para = 0;
        int in_q_fence = 0;
        char q_fch = 0;
        size_t q_flen = 0;
        while (j < nlines) {
          size_t jb = 0;
          size_t jind = count_indent_lv(lines[j], &jb);
          LineView ql;
          if (jind < 4 && jb < lines[j].len && lines[j].s[jb] == '>') {
            size_t skip = jb + 1;
            size_t after_gt_col = lines[j].col_mod4 + jind + 1;
            if (skip < lines[j].len && lines[j].s[skip] == ' ') {
              skip++;
              ql = (LineView){lines[j].s + skip, lines[j].len - skip, 0,
                              (uint8_t)((after_gt_col + 1) & 3)};
            } else if (skip < lines[j].len && lines[j].s[skip] == '\t') {
              size_t tab_w = 4 - (after_gt_col % 4);
              size_t rem_sp = tab_w > 0 ? tab_w - 1 : 0;
              size_t rest_len = lines[j].len - (skip + 1);
              uint8_t qmod = (uint8_t)((after_gt_col + 1) & 3);
              if (rem_sp == 0) {
                ql = (LineView){lines[j].s + skip + 1, rest_len, 0, qmod};
              } else {
                char *eb = malloc(rem_sp + rest_len + 1);
                if (eb == nullptr) {
                  doc->parse_error = true;
                  break;
                }
                memset(eb, ' ', rem_sp);
                if (rest_len > 0)
                  memcpy(eb + rem_sp, lines[j].s + skip + 1, rest_len);
                eb[rem_sp + rest_len] = '\0';
                if (!push_alloc_ptr(doc, &qallocs, &qan, &qacap, eb)) {
                  free(eb);
                  break;
                }
                ql = (LineView){eb, rem_sp + rest_len, 0, qmod};
              }
            } else {
              ql = (LineView){lines[j].s + skip, lines[j].len - skip, 0,
                              (uint8_t)(after_gt_col & 3)};
            }
            if (is_blank_line(ql.s, ql.len)) {
              last_was_para = 0;
            } else {
              size_t qb = 0;
              size_t qind = count_indent(ql.s, ql.len, &qb);
              const char *qt = ql.s + qb;
              size_t qtl = ql.len - qb;
              if (in_q_fence) {
                if (qind < 4 && is_fence_close(qt, qtl, q_fch, q_flen))
                  in_q_fence = 0;
                last_was_para = 0;
              } else {
                const char *qis = nullptr;
                size_t qil = 0;
                if (qind < 4 &&
                    parse_fence_open(qt, qtl, &q_fch, &q_flen, &qis, &qil)) {
                  in_q_fence = 1;
                  last_was_para = 0;
                } else {
                  last_was_para = line_can_lazy_continue(ql, 0);
                }
              }
            }
          } else if (last_was_para && !in_q_fence &&
                     !is_blank_line(lines[j].s, lines[j].len) &&
                     !line_breaks_lazy(lines[j])) {
            ql = (LineView){lines[j].s, lines[j].len, 1, lines[j].col_mod4};
          } else {
            break;
          }
          if (!push_line_view(doc, &qlines, &qn, &qcap, ql))
            break;
          j++;
        }
        if (!doc->parse_error) {
          uint32_t bq = node_new(doc, MD_BLOCK_QUOTE);
          if (bq != 0) {
            doc->nodes[bq].col = cur_col;
            node_append(doc, parent, bq);
            parse_blocks(doc, bq, qlines, qn, cur_col, file_path, collect_meta,
                         depth + 1, nullptr);
          }
        }
        free(qlines);
        for (size_t qa = 0; qa < qan; qa++)
          free(qallocs[qa]);
        free(qallocs);
        i = j;
        continue;
      }

      /* 4f. HTML Block */
      int htype = detect_html_block_type(trimmed, tlen);
      if (htype > 0 && (htype <= 6 || !in_para)) {
        if (in_para) {
          if (p_contiguous)
            finalize_paragraph(doc, parent, p_src_start,
                               (size_t)(p_src_end - p_src_start), 1, p_col);
          else
            finalize_paragraph(doc, parent, pbuf.data, pbuf.len, 0, p_col);
          pbuf.len = 0;
          p_contiguous = 0;
        }
        if (doc->meta_only) {
          size_t j = i;
          while (j < nlines) {
            if (htype >= 6 && is_blank_line(lines[j].s, lines[j].len))
              break;
            if (htype <= 5 &&
                html_block_ends_on_line(htype, lines[j].s, lines[j].len)) {
              j++;
              break;
            }
            j++;
          }
          uint32_t hb = node_new(doc, MD_HTML_BLOCK);
          if (hb != 0) {
            doc->nodes[hb].col = cur_col;
            node_append(doc, parent, hb);
          }
          i = j;
          continue;
        }
        ScratchBuf hbuf = {};
        size_t j = i;
        while (j < nlines) {
          if (htype >= 6 && is_blank_line(lines[j].s, lines[j].len))
            break;
          sbuf_append(&hbuf, lines[j].s, lines[j].len);
          sbuf_append_char(&hbuf, '\n');
          if (htype <= 5 &&
              html_block_ends_on_line(htype, lines[j].s, lines[j].len)) {
            j++;
            break;
          }
          j++;
        }
        if (hbuf.failed) {
          doc->parse_error = true;
        } else {
          uint32_t hb = node_new(doc, MD_HTML_BLOCK);
          if (hb != 0) {
            doc->nodes[hb].col = cur_col;
            uint32_t hoff =
                pool_copy(doc, hbuf.data ? hbuf.data : "", hbuf.len);
            if (hoff != UINT32_MAX) {
              doc->nodes[hb].text_off = hoff;
              doc->nodes[hb].text_len = (uint32_t)hbuf.len;
              doc->nodes[hb].flags |= MD_F_TEXT_POOL;
              node_append(doc, parent, hb);
            }
          }
        }
        free(hbuf.data);
        i = j;
        continue;
      }

      /* 4g. List (bullet or ordered) */
      int ordered = 0, start_num = 1;
      char ldelim = 0;
      size_t mcols = 0, mbytes = 0;
      if (depth < 32 &&
          parse_list_marker(trimmed, tlen, indent, &ordered, &ldelim,
                            &start_num, &mcols, &mbytes)) {
        if (!in_para || ((!ordered || start_num == 1) && mbytes < tlen)) {
          if (in_para) {
            if (p_contiguous)
              finalize_paragraph(doc, parent, p_src_start,
                                 (size_t)(p_src_end - p_src_start), 1, p_col);
            else
              finalize_paragraph(doc, parent, pbuf.data, pbuf.len, 0, p_col);
            pbuf.len = 0;
            p_contiguous = 0;
          }
          uint32_t lid = node_new(doc, MD_LIST);
          if (lid != 0) {
            doc->nodes[lid].col = cur_col;
            doc->nodes[lid].info = (uint8_t)ldelim;
            if (ordered)
              doc->nodes[lid].flags |= MD_F_ORDERED;
            if (ordered && start_num != 1)
              add_extra(doc, lid, 0, 0, 0, start_num);
            node_append(doc, parent, lid);

            int tight = 1;
            int saw_blank_between = 0;
            size_t list_indent = indent;
            size_t j = i;
            LineView *ilines = nullptr;
            size_t icap = 0;

            while (j < nlines) {
              if (is_blank_line(lines[j].s, lines[j].len)) {
                size_t k = j;
                while (k < nlines && is_blank_line(lines[k].s, lines[k].len))
                  k++;
                if (k >= nlines) {
                  j = k;
                  break;
                }
                size_t kb = 0;
                size_t kind = count_indent_lv(lines[k], &kb);
                int kord = 0, ksnum = 1;
                char kdel = 0;
                size_t kmc = 0, kmb = 0;
                if (kind < list_indent + 4 &&
                    !(kind < 4 &&
                      is_thematic_break(lines[k].s + kb, lines[k].len - kb)) &&
                    parse_list_marker(lines[k].s + kb, lines[k].len - kb,
                                      lines[k].col_mod4 + kind, &kord, &kdel,
                                      &ksnum, &kmc, &kmb) &&
                    kord == ordered && kdel == ldelim) {
                  saw_blank_between = 1;
                  j = k;
                } else {
                  break;
                }
              }
              size_t jb = 0;
              size_t jind = count_indent_lv(lines[j], &jb);
              int jord = 0, jsnum = 1;
              char jdel = 0;
              size_t jmc = 0, jmb = 0;
              if (jind >= list_indent + 4 ||
                  (jind < 4 &&
                   is_thematic_break(lines[j].s + jb, lines[j].len - jb)) ||
                  !parse_list_marker(lines[j].s + jb, lines[j].len - jb,
                                     lines[j].col_mod4 + jind, &jord, &jdel,
                                     &jsnum, &jmc, &jmb) ||
                  jord != ordered || jdel != ldelim)
                break;

              if (saw_blank_between)
                tight = 0;
              size_t content_col = jind + jmc;
              size_t in = 0;
              char **lallocs = nullptr;
              size_t lan = 0, lacap = 0;
              size_t mlen = 1;
              if (jord) {
                mlen = 0;
                while (jb + mlen < lines[j].len &&
                       isdigit((unsigned char)lines[j].s[jb + mlen]))
                  mlen++;
                mlen++; /* '.' or ')' */
              }
              LineView after_marker = {
                  lines[j].s + jb + mlen, lines[j].len - jb - mlen, 0,
                  (uint8_t)((lines[j].col_mod4 + jind + mlen) & 3)};
              LineView first_lv =
                  is_blank_line(after_marker.s, after_marker.len)
                      ? (LineView){"", 0, 0, 0}
                      : strip_columns_alloc(doc, after_marker, jmc - mlen,
                                            &lallocs, &lan, &lacap);
              int has_content = !is_blank_line(first_lv.s, first_lv.len);
              int last_was_para = line_can_lazy_continue(first_lv, 0);
              if (doc->parse_error ||
                  !push_line_view(doc, &ilines, &in, &icap, first_lv)) {
                for (size_t la = 0; la < lan; la++)
                  free(lallocs[la]);
                free(lallocs);
                break;
              }
              j++;
              int item_had_blank = 0;
              while (j < nlines && !doc->parse_error) {
                if (is_blank_line(lines[j].s, lines[j].len)) {
                  if (!has_content)
                    break;
                  size_t k = j;
                  while (k < nlines && is_blank_line(lines[k].s, lines[k].len))
                    k++;
                  if (k >= nlines)
                    break;
                  size_t kb = 0;
                  size_t kind = count_indent_lv(lines[k], &kb);
                  if (kind >= content_col) {
                    item_had_blank = 1;
                    last_was_para = 0;
                    while (j < k) {
                      if (!push_line_view(doc, &ilines, &in, &icap,
                                          (LineView){"", 0, 0, 0}))
                        break;
                      j++;
                    }
                    if (doc->parse_error)
                      break;
                    continue;
                  }
                  break;
                }
                size_t nb = 0;
                size_t nind = count_indent_lv(lines[j], &nb);
                if (nind >= content_col) {
                  has_content = 1;
                  LineView sl = strip_columns_alloc(doc, lines[j], content_col,
                                                    &lallocs, &lan, &lacap);
                  if (doc->parse_error ||
                      !push_line_view(doc, &ilines, &in, &icap, sl))
                    break;
                  last_was_para = line_can_lazy_continue(sl, 0);
                  j++;
                } else {
                  if (!has_content || !last_was_para || item_had_blank ||
                      line_breaks_lazy(lines[j]))
                    break;
                  const char *nt = lines[j].s + nb;
                  size_t ntl = lines[j].len - nb;
                  if (!push_line_view(doc, &ilines, &in, &icap,
                                      (LineView){nt, ntl, 1, 0}))
                    break;
                  j++;
                }
              }
              if (!doc->parse_error) {
                uint32_t item = node_new(doc, MD_ITEM);
                if (item != 0) {
                  doc->nodes[item].col =
                      (uint8_t)(base_col +
                                (content_col < 200 ? content_col : 200));
                  node_append(doc, lid, item);
                  int item_direct_blank = 0;
                  parse_blocks(doc, item, ilines, in, doc->nodes[item].col,
                               file_path, collect_meta, depth + 1,
                               &item_direct_blank);
                  if (item_direct_blank)
                    tight = 0;
                }
              }
              for (size_t la = 0; la < lan; la++)
                free(lallocs[la]);
              free(lallocs);
              if (doc->parse_error)
                break;
            }
            free(ilines);
            if (tight)
              doc->nodes[lid].flags |= MD_F_TIGHT;
            i = j;
            continue;
          }
        }
      }
    }

    /* 5. Detect potential definition list line ": " */
    if (indent < 4 && tlen >= 2 && trimmed[0] == ':' &&
        (trimmed[1] == ' ' || trimmed[1] == '\t')) {
      doc->has_deflist = true;
    }

    /* 6. Accumulate paragraph line (zero-copy when contiguous in src) */
    if (!in_para) {
      p_col = cur_col;
      if (trimmed >= doc->src && trimmed <= doc->src + doc->src_len) {
        p_src_start = trimmed;
        p_src_end = trimmed + tlen;
        p_contiguous = 1;
      } else {
        sbuf_append(&pbuf, trimmed, tlen);
      }
    } else if (p_contiguous && trimmed == p_src_end + 1 &&
               p_src_end[0] == '\n') {
      p_src_end = trimmed + tlen;
    } else {
      if (p_contiguous) {
        sbuf_append(&pbuf, p_src_start, (size_t)(p_src_end - p_src_start));
        p_contiguous = 0;
      }
      sbuf_append_char(&pbuf, '\n');
      sbuf_append(&pbuf, trimmed, tlen);
    }
    i++;
  }

  if (pbuf.failed) {
    doc->parse_error = true;
  } else if (!doc->parse_error && (pbuf.len > 0 || p_contiguous)) {
    if (p_contiguous)
      finalize_paragraph(doc, parent, p_src_start,
                         (size_t)(p_src_end - p_src_start), 1, p_col);
    else
      finalize_paragraph(doc, parent, pbuf.data, pbuf.len, 0, p_col);
  }
  free(pbuf.data);
}

/* ---- Definition List Grouping (runs only when doc->has_deflist != 0) ---- */

static int line_def_offset(const char *s, size_t len) {
  size_t i = 0;
  while (i < len && s[i] == ' ')
    i++;
  if (i >= len || s[i] != ':')
    return -1;
  i++;
  if (i >= len || (s[i] != ' ' && s[i] != '\t'))
    return -1;
  while (i < len && (s[i] == ' ' || s[i] == '\t'))
    i++;
  return (int)i;
}

static bool push_u32(MdDoc *doc, uint32_t **stack, size_t *sp, size_t *cap,
                     uint32_t *stack_buf, uint32_t val) {
  if (*sp == *cap) {
    size_t nc = 0;
    size_t bytes = 0;
    uint32_t *ns = nullptr;
    if (!ckd_mul(&nc, *cap, 2) && !ckd_mul(&bytes, nc, sizeof(**stack))) {
      ns = (*stack == stack_buf) ? malloc(bytes) : realloc(*stack, bytes);
    }
    if (ns == nullptr) {
      doc->parse_error = true;
      return false;
    }
    if (*stack == stack_buf)
      memcpy(ns, stack_buf, (*sp) * sizeof(**stack));
    *stack = ns;
    *cap = nc;
  }
  (*stack)[(*sp)++] = val;
  return true;
}

static void split_compact_deflist_paras(MdDoc *doc, uint32_t root_container) {
  uint32_t work_buf[64];
  uint32_t *work = work_buf;
  size_t wp = 0;
  size_t wcap = sizeof(work_buf) / sizeof(work_buf[0]);
  work[wp++] = root_container;

  while (wp > 0 && !doc->parse_error) {
    uint32_t container = work[--wp];
    uint32_t cur = doc->nodes[container].first_child;
    while (cur != 0 && !doc->parse_error) {
      uint32_t next = doc->nodes[cur].next_sibling;
      MdNodeType t = doc->nodes[cur].type;
      if (t == MD_PARAGRAPH && doc->nodes[cur].text_len > 0) {
        const char *s = md_text_ptr(doc, &doc->nodes[cur]);
        size_t len = doc->nodes[cur].text_len;
        int in_pool = (doc->nodes[cur].flags & MD_F_TEXT_POOL) != 0;
        const char *nl = memchr(s, '\n', len);
        uint32_t split_target = cur;
        while (nl != nullptr) {
          size_t rem = len - (size_t)(nl + 1 - s);
          const char *next_nl = memchr(nl + 1, '\n', rem);
          size_t line_len = next_nl ? (size_t)(next_nl - (nl + 1)) : rem;
          if (line_def_offset(nl + 1, line_len) != -1) {
            size_t left_len = (size_t)(nl - s);
            doc->nodes[split_target].text_len = (uint32_t)left_len;
            uint32_t dp = node_new(doc, MD_PARAGRAPH);
            if (dp == 0)
              break;
            doc->nodes[dp].col = doc->nodes[split_target].col;
            doc->nodes[dp].text_off =
                doc->nodes[split_target].text_off + (uint32_t)left_len + 1;
            doc->nodes[dp].text_len = (uint32_t)rem;
            if (in_pool)
              doc->nodes[dp].flags |= MD_F_TEXT_POOL;
            doc->nodes[dp].next_sibling = doc->nodes[split_target].next_sibling;
            doc->nodes[split_target].next_sibling = dp;
            if (doc->nodes[container].last_child == split_target)
              doc->nodes[container].last_child = dp;
            split_target = dp;
            s = md_text_ptr(doc, &doc->nodes[dp]);
            len = doc->nodes[dp].text_len;
            nl = memchr(s, '\n', len);
            continue;
          }
          nl = next_nl;
        }
      } else if (t == MD_BLOCK_QUOTE || t == MD_LIST || t == MD_ITEM ||
                 t == MD_ADMONITION || t == MD_DD) {
        if (!push_u32(doc, &work, &wp, &wcap, work_buf, cur))
          break;
      }
      cur = next;
    }
  }
  if (work != work_buf)
    free(work);
}

static void group_deflists(MdDoc *doc, uint32_t root_container,
                           const char *file_path, bool collect_meta) {
  uint32_t work_buf[64];
  uint32_t *work = work_buf;
  size_t wp = 0;
  size_t wcap = sizeof(work_buf) / sizeof(work_buf[0]);
  work[wp++] = root_container;

  while (wp > 0 && !doc->parse_error) {
    uint32_t container = work[--wp];
    split_compact_deflist_paras(doc, container);
    if (doc->parse_error)
      break;

    uint32_t prev = 0;
    uint32_t cur = doc->nodes[container].first_child;
    while (cur != 0 && !doc->parse_error) {
      uint32_t nxt = doc->nodes[cur].next_sibling;
      MdNodeType ct = doc->nodes[cur].type;
      int next_is_def = 0;
      if (ct == MD_PARAGRAPH && nxt != 0 &&
          doc->nodes[nxt].type == MD_PARAGRAPH) {
        const char *ns = md_text_ptr(doc, &doc->nodes[nxt]);
        size_t nl = doc->nodes[nxt].text_len;
        const char *eol = memchr(ns, '\n', nl);
        if (line_def_offset(ns, eol ? (size_t)(eol - ns) : nl) != -1)
          next_is_def = 1;
      }
      if (!next_is_def) {
        if (ct == MD_BLOCK_QUOTE || ct == MD_LIST || ct == MD_ITEM ||
            ct == MD_ADMONITION) {
          if (!push_u32(doc, &work, &wp, &wcap, work_buf, cur))
            break;
        }
        prev = cur;
        cur = nxt;
        continue;
      }

      uint32_t dl = node_new(doc, MD_DEFLIST);
      if (dl == 0)
        break;
      if (prev == 0)
        doc->nodes[container].first_child = dl;
      else
        doc->nodes[prev].next_sibling = dl;

      uint32_t after = cur;
      for (;;) {
        uint32_t term = after;
        uint8_t term_col = doc->nodes[term].col;
        uint32_t def = doc->nodes[term].next_sibling;
        uint32_t dt = node_new(doc, MD_DT);
        if (dt == 0)
          break;
        node_append(doc, dl, dt);
        node_append(doc, dt, term);
        after = def;

        while (after != 0 && !doc->parse_error &&
               doc->nodes[after].type == MD_PARAGRAPH) {
          const char *ds = md_text_ptr(doc, &doc->nodes[after]);
          size_t dlen = doc->nodes[after].text_len;
          const char *eol = memchr(ds, '\n', dlen);
          int doff = line_def_offset(ds, eol ? (size_t)(eol - ds) : dlen);
          if (doff == -1)
            break;
          uint8_t dd_col =
              doc->nodes[after].col > 0 ? doc->nodes[after].col : term_col;
          doc->nodes[after].text_off += (uint32_t)doff;
          doc->nodes[after].text_len -= (uint32_t)doff;

          uint32_t dd = node_new(doc, MD_DD);
          if (dd == 0)
            break;
          node_append(doc, dl, dd);
          uint32_t cont = doc->nodes[after].next_sibling;
          node_append(doc, dd, after);

          int absorbed_extra = 0;
          while (cont != 0 && !doc->parse_error) {
            uint32_t cont_next = doc->nodes[cont].next_sibling;
            MdNodeType kt = doc->nodes[cont].type;
            if (kt == MD_CODE_BLOCK &&
                !(doc->nodes[cont].flags & MD_F_FENCED)) {
              const char *ks_raw = md_text_ptr(doc, &doc->nodes[cont]);
              size_t kl = doc->nodes[cont].text_len;
              char *kcopy = malloc(kl + 1);
              if (kcopy == nullptr) {
                doc->parse_error = true;
                break;
              }
              memcpy(kcopy, ks_raw, kl);
              kcopy[kl] = '\0';
              LineView *sub_lines = nullptr;
              size_t sn = 0, scap = 0;
              size_t pos = 0;
              while (pos < kl) {
                const char *nl2 = memchr(kcopy + pos, '\n', kl - pos);
                size_t ll2 = nl2 ? (size_t)(nl2 - (kcopy + pos)) : (kl - pos);
                if (!push_line_view(doc, &sub_lines, &sn, &scap,
                                    (LineView){kcopy + pos, ll2, 0, 0}))
                  break;
                pos = nl2 ? (size_t)(nl2 - kcopy) + 1 : kl;
              }
              if (!doc->parse_error) {
                parse_blocks(doc, dd, sub_lines, sn, dd_col, file_path,
                             collect_meta, 0, nullptr);
              }
              free(sub_lines);
              free(kcopy);
              if (doc->parse_error)
                break;
              absorbed_extra = 1;
              cont = cont_next;
            } else if (doc->nodes[cont].col > dd_col) {
              node_append(doc, dd, cont);
              absorbed_extra = 1;
              cont = cont_next;
            } else {
              break;
            }
          }
          /* Queue nested definition lists inside <dd> iteratively */
          if (!doc->parse_error && absorbed_extra) {
            if (!push_u32(doc, &work, &wp, &wcap, work_buf, dd))
              break;
          }
          after = cont;
        }

        if (doc->parse_error || after == 0 ||
            doc->nodes[after].type != MD_PARAGRAPH)
          break;
        uint32_t anext = doc->nodes[after].next_sibling;
        if (anext == 0 || doc->nodes[anext].type != MD_PARAGRAPH)
          break;
        const char *ns = md_text_ptr(doc, &doc->nodes[anext]);
        size_t nl = doc->nodes[anext].text_len;
        const char *eol = memchr(ns, '\n', nl);
        if (line_def_offset(ns, eol ? (size_t)(eol - ns) : nl) == -1)
          break;
      }

      doc->nodes[dl].next_sibling = after;
      if (after == 0)
        doc->nodes[container].last_child = dl;
      prev = dl;
      cur = after;
    }
  }
  if (work != work_buf)
    free(work);
}

/* ---- Phase 2: Parse inlines for all leaf blocks ---- */

static void parse_all_inlines(MdDoc *doc, const char *file_path,
                              bool collect_meta, bool meta_only) {
  uint32_t block_count = doc->nodes_len;
  for (uint32_t id = 1; id < block_count && !doc->parse_error; id++) {
    MdNodeType t = doc->nodes[id].type;
    if (t != MD_PARAGRAPH && t != MD_HEADING && t != MD_TABLE_CELL)
      continue;
    if (doc->nodes[id].text_len == 0)
      continue;
    const char *s = md_text_ptr(doc, &doc->nodes[id]);
    size_t len = doc->nodes[id].text_len;
    bool need_title = collect_meta && t == MD_HEADING &&
                      doc->nodes[id].aux_len > 0 && doc->title == nullptr;
    if (meta_only && !need_title && md_memmem(s, len, "]{#", 3) == nullptr)
      continue;
    char *tmp_copy = nullptr;
    if (doc->nodes[id].flags & MD_F_TEXT_POOL) {
      tmp_copy = malloc(len + 1);
      if (tmp_copy == nullptr) {
        doc->parse_error = true;
        return;
      }
      memcpy(tmp_copy, s, len);
      tmp_copy[len] = '\0';
      s = tmp_copy;
    }
    parse_inlines_range(doc, id, s, s + len, file_path, collect_meta);
    free(tmp_copy);
    if (doc->parse_error)
      return;

    if (need_title) {
      char *tbuf = nullptr;
      size_t tlen = 0, tcap = 0;
      extract_plain_title(doc, id, &tbuf, &tlen, &tcap);
      if (doc->parse_error) {
        free(tbuf);
        return;
      }
      doc->title = tbuf != nullptr ? tbuf : calloc(1, 1);
      if (doc->title == nullptr) {
        doc->parse_error = true;
        return;
      }
    }
  }
  if (!doc->parse_error && collect_meta && doc->title == nullptr) {
    doc->title = calloc(1, 1);
    if (doc->title == nullptr)
      doc->parse_error = true;
  }
}

/* ---- Public API ---- */

static int md_parse_buffer_ex(MdDoc *doc, const char *data, size_t len,
                              const char *file_path, bool collect_meta,
                              bool meta_only) {
  *doc = (MdDoc){
      .src = (char *)data,
      .src_len = len,
      .owns_src = false,
      .meta_only = meta_only,
  };

  uint32_t init_nodes = (uint32_t)(len / (meta_only ? 64 : 16)) + 64;
  if (init_nodes < 128)
    init_nodes = 128;
  doc->nodes = malloc((size_t)init_nodes * sizeof(MdNode));
  if (doc->nodes == nullptr)
    return -1;
  doc->nodes_cap = init_nodes;
  doc->nodes_len = 1;
  doc->nodes[0] = (MdNode){};

  size_t init_pool = len / (meta_only ? 16 : 4) + 256;
  doc->pool = malloc(init_pool);
  if (doc->pool == nullptr) {
    md_doc_free(doc);
    return -1;
  }
  doc->pool_cap = init_pool;
  doc->pool_len = 0;

  if (collect_meta)
    init_array(&doc->anchors, len > 65536 ? 256 : 16);

  uint32_t root = node_new(doc, MD_DOCUMENT);
  if (root == 0) {
    md_doc_free(doc);
    return -1;
  }

  size_t lcap = len / 32 + 32;
  LineView *lines = malloc(lcap * sizeof(*lines));
  if (lines == nullptr) {
    md_doc_free(doc);
    return -1;
  }
  size_t nlines = 0;
  size_t pos = 0;
  while (pos < len) {
    const char *nl = memchr(data + pos, '\n', len - pos);
    size_t ll = nl ? (size_t)(nl - (data + pos)) : (len - pos);
    if (ll > 0 && data[pos + ll - 1] == '\r')
      ll--;
    if (nlines == lcap) {
      size_t nlcap = 0;
      size_t lbytes = 0;
      LineView *nlv = nullptr;
      if (!ckd_mul(&nlcap, lcap, 2) && !ckd_mul(&lbytes, nlcap, sizeof(*nlv)))
        nlv = realloc(lines, lbytes);
      if (nlv == nullptr) {
        free(lines);
        md_doc_free(doc);
        return -1;
      }
      lines = nlv;
      lcap = nlcap;
    }
    lines[nlines++] = (LineView){data + pos, ll, 0, 0};
    pos = nl ? (size_t)(nl - data) + 1 : len;
  }

  parse_blocks(doc, root, lines, nlines, 1, file_path, collect_meta, 0,
               nullptr);
  free(lines);

  if (!doc->parse_error && doc->has_deflist)
    group_deflists(doc, root, file_path, collect_meta);

  if (!doc->parse_error)
    parse_all_inlines(doc, file_path, collect_meta, meta_only);

  if (doc->anchor_overflow || doc->parse_error) {
    md_doc_free(doc);
    return -1;
  }
  return 0;
}

int md_parse_buffer(MdDoc *doc, const char *data, size_t len,
                    const char *file_path, bool collect_meta) {
  return md_parse_buffer_ex(doc, data, len, file_path, collect_meta, false);
}

static int md_parse_file_ex(MdDoc *doc, const char *file_path,
                            bool collect_meta, bool meta_only) {
  FILE *f = fopen(file_path, "rb");
  if (f == nullptr)
    return -1;
  struct stat st;
  char *buf = nullptr;
  size_t total = 0;
  bool short_read = false;
  if (fstat(fileno(f), &st) == 0 && S_ISREG(st.st_mode) && st.st_size >= 0) {
    size_t sz = (size_t)st.st_size;
    buf = malloc(sz + 1);
    if (buf == nullptr) {
      fclose(f);
      return -1;
    }
    while (total < sz) {
      size_t n = fread(buf + total, 1, sz - total, f);
      if (n == 0)
        break;
      total += n;
    }
    if (total != sz)
      short_read = true;
    buf[total] = '\0';
  } else {
    size_t cap = 4096;
    buf = malloc(cap);
    if (buf == nullptr) {
      fclose(f);
      return -1;
    }
    for (;;) {
      if (total + 4096 + 1 > cap) {
        size_t ncap = 0;
        if (ckd_mul(&ncap, cap, 2)) {
          free(buf);
          fclose(f);
          return -1;
        }
        char *nb = realloc(buf, ncap);
        if (nb == nullptr) {
          free(buf);
          fclose(f);
          return -1;
        }
        buf = nb;
        cap = ncap;
      }
      size_t n = fread(buf + total, 1, 4096, f);
      total += n;
      if (n < 4096)
        break;
    }
    buf[total] = '\0';
  }
  bool err = short_read || ferror(f) != 0;
  if (fclose(f) != 0 || err) {
    free(buf);
    return -1;
  }
  int rc =
      md_parse_buffer_ex(doc, buf, total, file_path, collect_meta, meta_only);
  if (rc != 0) {
    free(buf);
    return -1;
  }
  doc->owns_src = true;
  return 0;
}

int md_parse_file(MdDoc *doc, const char *file_path, bool collect_meta) {
  return md_parse_file_ex(doc, file_path, collect_meta, false);
}

int md_parse_file_meta_only(MdDoc *doc, const char *file_path) {
  return md_parse_file_ex(doc, file_path, true, true);
}

void md_doc_free(MdDoc *doc) {
  if (doc->owns_src)
    free(doc->src);
  free(doc->pool);
  free(doc->nodes);
  free(doc->extras);
  free(doc->refs);
  free(doc->title);
  free_array(&doc->anchors);
  *doc = (MdDoc){};
}
