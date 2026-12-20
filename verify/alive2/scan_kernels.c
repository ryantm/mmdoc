/* SPDX-License-Identifier: CC0-1.0
 *
 * Alive2 SMT equivalence proof suite for src/fast_scan.h.
 *
 * Compiled twice with Clang 21 into LLVM IR:
 *   -DMMDOC_ALIVE_REF : scalar byte-by-byte specification (src IR)
 *   (default)         : 64-bit SWAR + ctzll implementation (tgt IR)
 *
 * alive-tv proves bit-exact equivalence of every function across all 2^64
 * possible 64-bit words (including both match presence and exact first-match
 * byte index 0..8).
 */
#include "../../src/fast_scan.h"
#include <stdint.h>

#ifdef MMDOC_ALIVE_REF

static inline unsigned ref_first_html(uint64_t w, bool esc_sq) {
  for (unsigned k = 0; k < 8; k++) {
    unsigned char c = (unsigned char)((w >> (k * 8U)) & 0xFFU);
    if (mmdoc_is_html_special(c, esc_sq))
      return k;
  }
  return 8;
}

static inline unsigned ref_first_json(uint64_t w) {
  for (unsigned k = 0; k < 8; k++) {
    unsigned char c = (unsigned char)((w >> (k * 8U)) & 0xFFU);
    if (mmdoc_is_json_special(c))
      return k;
  }
  return 8;
}

static inline unsigned ref_first_md(uint64_t w, bool in_table_cell) {
  for (unsigned k = 0; k < 8; k++) {
    unsigned char c = (unsigned char)((w >> (k * 8U)) & 0xFFU);
    if (mmdoc_is_md_special(c, in_table_cell))
      return k;
  }
  return 8;
}

static inline unsigned ref_has_unescape(uint64_t w) {
  for (unsigned k = 0; k < 8; k++) {
    unsigned char c = (unsigned char)((w >> (k * 8U)) & 0xFFU);
    if (mmdoc_is_unescape_special(c))
      return 1;
  }
  return 0;
}

static inline unsigned ref_first_inline(uint64_t w) {
  for (unsigned k = 0; k < 8; k++) {
    unsigned char c = (unsigned char)((w >> (k * 8U)) & 0xFFU);
    if (mmdoc_is_inline_special(c))
      return k;
  }
  return 8;
}

unsigned first_html_no_sq(uint64_t w) { return ref_first_html(w, false); }
unsigned first_html_with_sq(uint64_t w) { return ref_first_html(w, true); }
unsigned first_html_text(uint64_t w) {
  for (unsigned k = 0; k < 8; k++) {
    unsigned char c = (unsigned char)((w >> (k * 8U)) & 0xFFU);
    if (c == '&' || c == '<' || c == '>')
      return k;
  }
  return 8;
}
unsigned first_json(uint64_t w) { return ref_first_json(w); }
unsigned first_md_plain(uint64_t w) { return ref_first_md(w, false); }
unsigned first_md_cell(uint64_t w) { return ref_first_md(w, true); }
unsigned has_unescape(uint64_t w) { return ref_has_unescape(w); }
unsigned first_inline(uint64_t w) { return ref_first_inline(w); }

unsigned first_1byte(uint64_t w, uint8_t b1) {
  for (unsigned k = 0; k < 8; k++) {
    uint8_t c = (uint8_t)((w >> (k * 8U)) & 0xFFU);
    if (c == b1)
      return k;
  }
  return 8;
}

unsigned first_2bytes(uint64_t w, uint8_t b1, uint8_t b2) {
  for (unsigned k = 0; k < 8; k++) {
    uint8_t c = (uint8_t)((w >> (k * 8U)) & 0xFFU);
    if (c == b1 || c == b2)
      return k;
  }
  return 8;
}

unsigned first_3bytes(uint64_t w, uint8_t b1, uint8_t b2, uint8_t b3) {
  for (unsigned k = 0; k < 8; k++) {
    uint8_t c = (uint8_t)((w >> (k * 8U)) & 0xFFU);
    if (c == b1 || c == b2 || c == b3)
      return k;
  }
  return 8;
}

unsigned first_4bytes(uint64_t w, uint8_t b1, uint8_t b2, uint8_t b3,
                      uint8_t b4) {
  for (unsigned k = 0; k < 8; k++) {
    uint8_t c = (uint8_t)((w >> (k * 8U)) & 0xFFU);
    if (c == b1 || c == b2 || c == b3 || c == b4)
      return k;
  }
  return 8;
}

#else

static inline unsigned mask_to_first(uint64_t mask) {
  return mask != 0 ? (unsigned)(__builtin_ctzll(mask) >> 3) : 8U;
}

unsigned first_html_no_sq(uint64_t w) {
  return mask_to_first(mmdoc_swar_html_mask(w, false));
}

unsigned first_html_with_sq(uint64_t w) {
  return mask_to_first(mmdoc_swar_html_mask(w, true));
}

unsigned first_html_text(uint64_t w) {
  return mask_to_first(mmdoc_swar_html_text_mask(w));
}

unsigned first_json(uint64_t w) {
  return mask_to_first(mmdoc_swar_json_mask(w));
}

unsigned first_md_plain(uint64_t w) {
  return mask_to_first(mmdoc_swar_md_mask(w, false));
}

unsigned first_md_cell(uint64_t w) {
  return mask_to_first(mmdoc_swar_md_mask(w, true));
}

unsigned has_unescape(uint64_t w) {
  return mmdoc_swar_unescape_mask(w) != 0 ? 1U : 0U;
}

unsigned first_inline(uint64_t w) {
  return mask_to_first(mmdoc_swar_inline_mask(w));
}

unsigned first_1byte(uint64_t w, uint8_t b1) {
  return mask_to_first(mmdoc_swar_1byte_mask(w, b1));
}

unsigned first_2bytes(uint64_t w, uint8_t b1, uint8_t b2) {
  return mask_to_first(mmdoc_swar_2byte_mask(w, b1, b2));
}

unsigned first_3bytes(uint64_t w, uint8_t b1, uint8_t b2, uint8_t b3) {
  return mask_to_first(mmdoc_swar_3byte_mask(w, b1, b2, b3));
}

unsigned first_4bytes(uint64_t w, uint8_t b1, uint8_t b2, uint8_t b3,
                      uint8_t b4) {
  return mask_to_first(mmdoc_swar_4byte_mask(w, b1, b2, b3, b4));
}

#endif
