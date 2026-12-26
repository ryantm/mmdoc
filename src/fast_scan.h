/* SPDX-License-Identifier: CC0-1.0 */
#ifndef MMDOC_FAST_SCAN_H
#define MMDOC_FAST_SCAN_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Portable 64-bit SWAR clean-span scanners.
 * Every word-level predicate and first-match offset in this header is
 * formally proved bit-exact against its scalar byte-loop specification over
 * all 2^64 inputs using Alive2 (see verify/alive2/scan_kernels.c), and every
 * buffer-level scanner is proved bounds-safe and equivalent by CBMC
 * (see verify/cbmc/harness_fast_scan.c). */

static constexpr uint64_t MMDOC_SWAR_LO = 0x0101010101010101ULL;
static constexpr uint64_t MMDOC_SWAR_HI = 0x8080808080808080ULL;

static inline uint64_t mmdoc_swar_zero_bits(uint64_t x) {
  return (x - MMDOC_SWAR_LO) & ~x;
}

static inline uint64_t mmdoc_swar_byte_bits(uint64_t w, uint8_t b) {
  return mmdoc_swar_zero_bits(w ^ (MMDOC_SWAR_LO * (uint64_t)b));
}

static inline uint64_t mmdoc_swar_less_bits(uint64_t w, uint8_t n) {
  return (w - MMDOC_SWAR_LO * (uint64_t)n) & ~w;
}

/* ---- Word-level SWAR masks (bit 7 of lane k is set at the first match) ----
 */

static inline uint64_t mmdoc_swar_html_mask(uint64_t w, bool esc_sq) {
  /* '<' (0x3C) and '>' (0x3E) differ only in bit 1 (0x02). */
  uint64_t lt_gt = w & ~(MMDOC_SWAR_LO * 0x02ULL);
  uint64_t m = mmdoc_swar_byte_bits(lt_gt, '<') | mmdoc_swar_byte_bits(w, '&') |
               mmdoc_swar_byte_bits(w, '"');
  if (esc_sq)
    m |= mmdoc_swar_byte_bits(w, '\'');
  return m & MMDOC_SWAR_HI;
}

static inline uint64_t mmdoc_swar_html_text_mask(uint64_t w) {
  /* HTML5 Data State (text content inside <code>): only '<', '>', '&'. */
  uint64_t lt_gt = w & ~(MMDOC_SWAR_LO * 0x02ULL);
  return (mmdoc_swar_byte_bits(lt_gt, '<') | mmdoc_swar_byte_bits(w, '&')) &
         MMDOC_SWAR_HI;
}

static inline uint64_t mmdoc_swar_json_mask(uint64_t w) {
  uint64_t m = mmdoc_swar_less_bits(w, 0x20) | mmdoc_swar_byte_bits(w, '"') |
               mmdoc_swar_byte_bits(w, '\\');
  return m & MMDOC_SWAR_HI;
}

static inline uint64_t mmdoc_swar_md_mask(uint64_t w, bool in_table_cell) {
  /* Pair bit-adjacent specials to cut word ops from 8 to 5:
   *   '<' (0x3C) | '>' (0x3E)  -> (b & ~0x02) == 0x3C
   *   '[' (0x5B) | '_' (0x5F)  -> (b & ~0x04) == 0x5B
   *   '\\' (0x5C) | ']' (0x5D) -> (b & ~0x01) == 0x5C */
  uint64_t lt_gt = w & ~(MMDOC_SWAR_LO * 0x02ULL);
  uint64_t lb_us = w & ~(MMDOC_SWAR_LO * 0x04ULL);
  uint64_t bs_rb = w & ~(MMDOC_SWAR_LO * 0x01ULL);
  uint64_t m = mmdoc_swar_byte_bits(lt_gt, '<') |
               mmdoc_swar_byte_bits(lb_us, '[') |
               mmdoc_swar_byte_bits(bs_rb, '\\') |
               mmdoc_swar_byte_bits(w, '*') | mmdoc_swar_byte_bits(w, '`');
  if (in_table_cell)
    m |= mmdoc_swar_byte_bits(w, '|');
  return m & MMDOC_SWAR_HI;
}

static inline uint64_t mmdoc_swar_unescape_mask(uint64_t w) {
  uint64_t m = mmdoc_swar_byte_bits(w, '\\') | mmdoc_swar_byte_bits(w, '&');
  return m & MMDOC_SWAR_HI;
}

static inline uint64_t mmdoc_swar_inline_mask(uint64_t w) {
  /* Exact 12 inline_special bytes:
   *   '\n' (0x0A) | '*' (0x2A)  -> (b & ~0x20) == 0x0A
   *   '[' (0x5B) | '_' (0x5F)   -> (b & ~0x04) == 0x5B
   *   '\\' (0x5C) | ']' (0x5D)  -> (b & ~0x01) == 0x5C
   *   plus '\r', '!', '$', '&', '<', '`' */
  uint64_t nl_st = w & ~(MMDOC_SWAR_LO * 0x20ULL);
  uint64_t lb_us = w & ~(MMDOC_SWAR_LO * 0x04ULL);
  uint64_t bs_rb = w & ~(MMDOC_SWAR_LO * 0x01ULL);
  uint64_t m = mmdoc_swar_byte_bits(nl_st, '\n') |
               mmdoc_swar_byte_bits(lb_us, '[') |
               mmdoc_swar_byte_bits(bs_rb, '\\') |
               mmdoc_swar_byte_bits(w, '\r') | mmdoc_swar_byte_bits(w, '!') |
               mmdoc_swar_byte_bits(w, '$') | mmdoc_swar_byte_bits(w, '&') |
               mmdoc_swar_byte_bits(w, '<') | mmdoc_swar_byte_bits(w, '`');
  return m & MMDOC_SWAR_HI;
}

static inline uint64_t mmdoc_swar_1byte_mask(uint64_t w, uint8_t b1) {
  return mmdoc_swar_byte_bits(w, b1) & MMDOC_SWAR_HI;
}

static inline uint64_t mmdoc_swar_2byte_mask(uint64_t w, uint8_t b1,
                                             uint8_t b2) {
  return (mmdoc_swar_byte_bits(w, b1) | mmdoc_swar_byte_bits(w, b2)) &
         MMDOC_SWAR_HI;
}

static inline uint64_t mmdoc_swar_3byte_mask(uint64_t w, uint8_t b1, uint8_t b2,
                                             uint8_t b3) {
  return (mmdoc_swar_byte_bits(w, b1) | mmdoc_swar_byte_bits(w, b2) |
          mmdoc_swar_byte_bits(w, b3)) &
         MMDOC_SWAR_HI;
}

static inline uint64_t mmdoc_swar_4byte_mask(uint64_t w, uint8_t b1, uint8_t b2,
                                             uint8_t b3, uint8_t b4) {
  return (mmdoc_swar_byte_bits(w, b1) | mmdoc_swar_byte_bits(w, b2) |
          mmdoc_swar_byte_bits(w, b3) | mmdoc_swar_byte_bits(w, b4)) &
         MMDOC_SWAR_HI;
}

/* ---- Scalar byte predicates (used for Alive2 & CBMC reference proofs) ---- */

static inline bool mmdoc_is_html_special(unsigned char c, bool esc_sq) {
  return c == '&' || c == '<' || c == '>' || c == '"' || (esc_sq && c == '\'');
}

static inline bool mmdoc_is_json_special(unsigned char c) {
  return c < 0x20 || c == '"' || c == '\\';
}

static inline bool mmdoc_is_md_special(unsigned char c, bool in_table_cell) {
  return c == '\\' || c == '*' || c == '_' || c == '`' || c == '[' ||
         c == ']' || c == '<' || c == '>' || (in_table_cell && c == '|');
}

static inline bool mmdoc_is_unescape_special(unsigned char c) {
  return c == '\\' || c == '&';
}

static inline bool mmdoc_is_inline_special(unsigned char c) {
  return c == '\n' || c == '\r' || c == '`' || c == '*' || c == '_' ||
         c == '[' || c == ']' || c == '!' || c == '$' || c == '<' ||
         c == '\\' || c == '&';
}

/* Single-load LUTs for short strings & <8-byte tails (avoids multi-branch
 * scalar checks when average clean runs are short). */
static constexpr unsigned char mmdoc_lut_html[256] = {
    ['&'] = 1, ['<'] = 1, ['>'] = 1, ['"'] = 1, ['\''] = 2,
};

static constexpr unsigned char mmdoc_lut_md[256] = {
    ['\\'] = 1, ['*'] = 1, ['_'] = 1, ['`'] = 1, ['['] = 1,
    [']'] = 1,  ['<'] = 1, ['>'] = 1, ['|'] = 2,
};

static constexpr unsigned char mmdoc_lut_inline[256] = {
    ['\n'] = 1, ['\r'] = 1, ['`'] = 1, ['*'] = 1, ['_'] = 1,  ['['] = 1,
    [']'] = 1,  ['!'] = 1,  ['$'] = 1, ['<'] = 1, ['\\'] = 1, ['&'] = 1,
};

/* On little-endian targets, ctzll(mask) >> 3 yields the exact byte offset
 * (0..7) of the first special byte in the word. On big-endian targets, break
 * to the scalar tail loop to stay completely endian-neutral. */
#if defined(__BYTE_ORDER__) && defined(__ORDER_LITTLE_ENDIAN__) &&             \
    (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
#define MMDOC_SWAR_FIRST_BYTE(mask) ((size_t)(__builtin_ctzll(mask) >> 3))
#define MMDOC_SWAR_HAS_FAST_OFFSET 1
#else
#define MMDOC_SWAR_HAS_FAST_OFFSET 0
#endif

/* ---- Buffer-level clean-span scanners ---- */

static inline size_t mmdoc_scan_html_clean(const char *s, size_t len,
                                           bool esc_sq) {
  size_t i = 0;
  while (i + 8 <= len) {
    uint64_t w;
    memcpy(&w, s + i, sizeof(w));
    uint64_t mask = mmdoc_swar_html_mask(w, esc_sq);
    if (mask != 0) {
#if MMDOC_SWAR_HAS_FAST_OFFSET
      return i + MMDOC_SWAR_FIRST_BYTE(mask);
#else
      break;
#endif
    }
    i += 8;
  }
  unsigned char threshold = esc_sq ? 1 : 0;
  while (i < len) {
    unsigned char v = mmdoc_lut_html[(unsigned char)s[i]];
    if (v != 0 && (threshold != 0 || v == 1))
      break;
    i++;
  }
  return i;
}

static inline size_t mmdoc_scan_json_clean(const char *s, size_t len) {
  size_t i = 0;
  while (i + 8 <= len) {
    uint64_t w;
    memcpy(&w, s + i, sizeof(w));
    uint64_t mask = mmdoc_swar_json_mask(w);
    if (mask != 0) {
#if MMDOC_SWAR_HAS_FAST_OFFSET
      return i + MMDOC_SWAR_FIRST_BYTE(mask);
#else
      break;
#endif
    }
    i += 8;
  }
  while (i < len && !mmdoc_is_json_special((unsigned char)s[i]))
    i++;
  return i;
}

#ifndef MMDOC_SWAR_MD_MIN
#define MMDOC_SWAR_MD_MIN 16
#endif

static inline size_t mmdoc_scan_md_clean(const char *s, size_t len,
                                         bool in_table_cell) {
  size_t i = 0;
  if (len >= MMDOC_SWAR_MD_MIN) {
    while (i + 8 <= len) {
      uint64_t w;
      memcpy(&w, s + i, sizeof(w));
      uint64_t mask = mmdoc_swar_md_mask(w, in_table_cell);
      if (mask != 0) {
#if MMDOC_SWAR_HAS_FAST_OFFSET
        return i + MMDOC_SWAR_FIRST_BYTE(mask);
#else
        break;
#endif
      }
      i += 8;
    }
  }
  unsigned char allow_pipe = in_table_cell ? 1 : 0;
  while (i < len) {
    unsigned char v = mmdoc_lut_md[(unsigned char)s[i]];
    if (v != 0 && (allow_pipe != 0 || v == 1))
      break;
    i++;
  }
  return i;
}

static inline bool mmdoc_has_unescape_special(const char *s, size_t len) {
  size_t i = 0;
  while (i + 8 <= len) {
    uint64_t w;
    memcpy(&w, s + i, sizeof(w));
    if (mmdoc_swar_unescape_mask(w) != 0)
      return true;
    i += 8;
  }
  while (i < len) {
    if (mmdoc_is_unescape_special((unsigned char)s[i]))
      return true;
    i++;
  }
  return false;
}

#ifndef MMDOC_SWAR_INLINE_MIN
#define MMDOC_SWAR_INLINE_MIN 24
#endif

static inline size_t mmdoc_scan_inline_clean(const char *s, size_t len) {
  /* Inline text runs in Markdown are often short (between *, `, [, \n),
   * where a single-load LUT beats an 8-term SWAR check on < 24-byte spans. */
  size_t i = 0;
  if (len >= MMDOC_SWAR_INLINE_MIN) {
    while (i + 8 <= len) {
      uint64_t w;
      memcpy(&w, s + i, sizeof(w));
      uint64_t mask = mmdoc_swar_inline_mask(w);
      if (mask != 0) {
#if MMDOC_SWAR_HAS_FAST_OFFSET
        return i + MMDOC_SWAR_FIRST_BYTE(mask);
#else
        break;
#endif
      }
      i += 8;
    }
  }
  while (i < len && !mmdoc_lut_inline[(unsigned char)s[i]])
    i++;
  return i;
}

static inline size_t mmdoc_scan_byte(const char *s, size_t len, uint8_t b1) {
  size_t i = 0;
  while (i + 8 <= len) {
    uint64_t w;
    memcpy(&w, s + i, sizeof(w));
    uint64_t mask = mmdoc_swar_1byte_mask(w, b1);
    if (mask != 0) {
#if MMDOC_SWAR_HAS_FAST_OFFSET
      return i + MMDOC_SWAR_FIRST_BYTE(mask);
#else
      break;
#endif
    }
    i += 8;
  }
  while (i < len && (uint8_t)s[i] != b1)
    i++;
  return i;
}

static inline size_t mmdoc_scan_2bytes(const char *s, size_t len, uint8_t b1,
                                       uint8_t b2) {
  size_t i = 0;
  while (i + 8 <= len) {
    uint64_t w;
    memcpy(&w, s + i, sizeof(w));
    uint64_t mask = mmdoc_swar_2byte_mask(w, b1, b2);
    if (mask != 0) {
#if MMDOC_SWAR_HAS_FAST_OFFSET
      return i + MMDOC_SWAR_FIRST_BYTE(mask);
#else
      break;
#endif
    }
    i += 8;
  }
  while (i < len && (uint8_t)s[i] != b1 && (uint8_t)s[i] != b2)
    i++;
  return i;
}

static inline size_t mmdoc_scan_3bytes(const char *s, size_t len, uint8_t b1,
                                       uint8_t b2, uint8_t b3) {
  size_t i = 0;
  while (i + 8 <= len) {
    uint64_t w;
    memcpy(&w, s + i, sizeof(w));
    uint64_t mask = mmdoc_swar_3byte_mask(w, b1, b2, b3);
    if (mask != 0) {
#if MMDOC_SWAR_HAS_FAST_OFFSET
      return i + MMDOC_SWAR_FIRST_BYTE(mask);
#else
      break;
#endif
    }
    i += 8;
  }
  while (i < len && (uint8_t)s[i] != b1 && (uint8_t)s[i] != b2 &&
         (uint8_t)s[i] != b3)
    i++;
  return i;
}

static inline size_t mmdoc_scan_4bytes(const char *s, size_t len, uint8_t b1,
                                       uint8_t b2, uint8_t b3, uint8_t b4) {
  size_t i = 0;
  while (i + 8 <= len) {
    uint64_t w;
    memcpy(&w, s + i, sizeof(w));
    uint64_t mask = mmdoc_swar_4byte_mask(w, b1, b2, b3, b4);
    if (mask != 0) {
#if MMDOC_SWAR_HAS_FAST_OFFSET
      return i + MMDOC_SWAR_FIRST_BYTE(mask);
#else
      break;
#endif
    }
    i += 8;
  }
  while (i < len && (uint8_t)s[i] != b1 && (uint8_t)s[i] != b2 &&
         (uint8_t)s[i] != b3 && (uint8_t)s[i] != b4)
    i++;
  return i;
}

static inline size_t mmdoc_scan_html_text_clean(const char *s, size_t len) {
  size_t i = 0;
  while (i + 8 <= len) {
    uint64_t w;
    memcpy(&w, s + i, sizeof(w));
    uint64_t mask = mmdoc_swar_html_text_mask(w);
    if (mask != 0) {
#if MMDOC_SWAR_HAS_FAST_OFFSET
      return i + MMDOC_SWAR_FIRST_BYTE(mask);
#else
      break;
#endif
    }
    i += 8;
  }
  while (i < len) {
    unsigned char c = (unsigned char)s[i];
    if (c == '&' || c == '<' || c == '>')
      break;
    i++;
  }
  return i;
}

#endif /* MMDOC_FAST_SCAN_H */
