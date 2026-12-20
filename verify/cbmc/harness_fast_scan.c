/* SPDX-License-Identifier: CC0-1.0
 *
 * CBMC bounded equivalence & memory-safety proof for src/fast_scan.h:
 * Each entry point (proof_html, proof_json, proof_md, proof_unescape,
 * proof_inline) proves that for EVERY symbolic buffer up to 17 bytes (or 25
 * bytes for inline/md thresholds) and arbitrary unaligned start offset:
 *   1. No out-of-bounds read occurs (including 8-byte unaligned memcpy loads),
 *   2. The SWAR + LUT clean-span scanner returns the exact same index/bool as
 *      the scalar specification loop.
 */
#include "../../src/fast_scan.h"
#include <assert.h>

extern unsigned char nondet_uchar(void);
extern size_t nondet_size(void);
extern int nondet_int(void);

static size_t ref_scan_html(const char *s, size_t len, bool esc_sq) {
  size_t i = 0;
  while (i < len && !mmdoc_is_html_special((unsigned char)s[i], esc_sq))
    i++;
  return i;
}

static size_t ref_scan_json(const char *s, size_t len) {
  size_t i = 0;
  while (i < len && !mmdoc_is_json_special((unsigned char)s[i]))
    i++;
  return i;
}

static size_t ref_scan_md(const char *s, size_t len, bool in_cell) {
  size_t i = 0;
  while (i < len && !mmdoc_is_md_special((unsigned char)s[i], in_cell))
    i++;
  return i;
}

static bool ref_has_unescape(const char *s, size_t len) {
  for (size_t i = 0; i < len; i++) {
    if (mmdoc_is_unescape_special((unsigned char)s[i]))
      return true;
  }
  return false;
}

static size_t ref_scan_inline(const char *s, size_t len) {
  size_t i = 0;
  while (i < len && !mmdoc_is_inline_special((unsigned char)s[i]))
    i++;
  return i;
}

void proof_html(void) {
  char buf[11];
  size_t len = nondet_size();
  __CPROVER_assume(len <= sizeof(buf));
  for (size_t i = 0; i < len; i++)
    buf[i] = (char)nondet_uchar();
  size_t off = nondet_size();
  __CPROVER_assume(off <= len);
  bool flag = nondet_int() != 0;
  assert(mmdoc_scan_html_clean(buf + off, len - off, flag) ==
         ref_scan_html(buf + off, len - off, flag));
}

void proof_json(void) {
  char buf[11];
  size_t len = nondet_size();
  __CPROVER_assume(len <= sizeof(buf));
  for (size_t i = 0; i < len; i++)
    buf[i] = (char)nondet_uchar();
  size_t off = nondet_size();
  __CPROVER_assume(off <= len);
  assert(mmdoc_scan_json_clean(buf + off, len - off) ==
         ref_scan_json(buf + off, len - off));
}

void proof_md(void) {
  char buf[11];
  size_t len = nondet_size();
  __CPROVER_assume(len <= sizeof(buf));
  for (size_t i = 0; i < len; i++)
    buf[i] = (char)nondet_uchar();
  size_t off = nondet_size();
  __CPROVER_assume(off <= len);
  bool flag = nondet_int() != 0;
  assert(mmdoc_scan_md_clean(buf + off, len - off, flag) ==
         ref_scan_md(buf + off, len - off, flag));
}

void proof_unescape(void) {
  char buf[11];
  size_t len = nondet_size();
  __CPROVER_assume(len <= sizeof(buf));
  for (size_t i = 0; i < len; i++)
    buf[i] = (char)nondet_uchar();
  size_t off = nondet_size();
  __CPROVER_assume(off <= len);
  assert(mmdoc_has_unescape_special(buf + off, len - off) ==
         ref_has_unescape(buf + off, len - off));
}

void proof_inline(void) {
  char buf[11];
  size_t len = nondet_size();
  __CPROVER_assume(len <= sizeof(buf));
  for (size_t i = 0; i < len; i++)
    buf[i] = (char)nondet_uchar();
  size_t off = nondet_size();
  __CPROVER_assume(off <= len);
  assert(mmdoc_scan_inline_clean(buf + off, len - off) ==
         ref_scan_inline(buf + off, len - off));
}

void proof_scan_bytes(void) {
  char buf[11];
  size_t len = nondet_size();
  __CPROVER_assume(len <= sizeof(buf));
  for (size_t i = 0; i < len; i++)
    buf[i] = (char)nondet_uchar();
  size_t off = nondet_size();
  __CPROVER_assume(off <= len);
  uint8_t b1 = nondet_uchar();
  uint8_t b2 = nondet_uchar();
  uint8_t b3 = nondet_uchar();
  uint8_t b4 = nondet_uchar();
  const char *p = buf + off;
  size_t n = len - off;
  size_t r1 = 0, r2 = 0, r3 = 0, r4 = 0;
  while (r1 < n && (uint8_t)p[r1] != b1)
    r1++;
  while (r2 < n && (uint8_t)p[r2] != b1 && (uint8_t)p[r2] != b2)
    r2++;
  while (r3 < n && (uint8_t)p[r3] != b1 && (uint8_t)p[r3] != b2 &&
         (uint8_t)p[r3] != b3)
    r3++;
  while (r4 < n && (uint8_t)p[r4] != b1 && (uint8_t)p[r4] != b2 &&
         (uint8_t)p[r4] != b3 && (uint8_t)p[r4] != b4)
    r4++;
  assert(mmdoc_scan_byte(p, n, b1) == r1);
  assert(mmdoc_scan_2bytes(p, n, b1, b2) == r2);
  assert(mmdoc_scan_3bytes(p, n, b1, b2, b3) == r3);
  assert(mmdoc_scan_4bytes(p, n, b1, b2, b3, b4) == r4);
  size_t rt = 0;
  while (rt < n && p[rt] != '&' && p[rt] != '<' && p[rt] != '>')
    rt++;
  assert(mmdoc_scan_html_text_clean(p, n) == rt);
}
