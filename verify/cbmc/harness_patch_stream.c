/* SPDX-License-Identifier: CC0-1.0
 *
 * CBMC bounded equivalence & safety proof for Opt-M1 patch-streaming writers
 * (mmdoc_write_patched_html and mmdoc_write_patched_md in src/render.c).
 *
 * Compile with -DMMDOC_PATCH_STAGE_BYTES=4 so even 5-byte symbolic inputs
 * exercise buffered accumulation, stage flushes, and direct-write bypass.
 */
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct {
  char data[32];
  size_t len;
} MemOut;

static size_t mock_fwrite(const void *ptr, size_t size, size_t nmemb,
                          FILE *stream) {
  MemOut *m = (MemOut *)(void *)stream;
  size_t n = size * nmemb;
  assert(m->len + n <= sizeof(m->data));
  const char *src = ptr;
  for (size_t i = 0; i < n; i++)
    m->data[m->len + i] = src[i];
  m->len += n;
  return nmemb;
}

#define fwrite mock_fwrite
#include "../../src/render.c"
#undef fwrite

extern unsigned char nondet_uchar(void);
extern size_t nondet_size(void);

void proof_html_patches(void) {
  char base[5];
  size_t base_len = nondet_size();
  __CPROVER_assume(base_len <= sizeof(base));
  for (size_t i = 0; i < base_len; i++)
    base[i] = (char)nondet_uchar();

  MmdocBuf single_html = {.data = base, .len = base_len, .cap = base_len};

  size_t off0 = nondet_size();
  size_t off1 = nondet_size();
  __CPROVER_assume(off0 <= base_len);
  __CPROVER_assume(off1 >= off0 && off1 <= base_len);

  MmdocHtmlPatch hpatches[2] = {
      {.offset = off0, .prefix = "a/", .prefix_len = 2},
      {.offset = off1, .prefix = "bc/", .prefix_len = 3},
  };

  MemOut out_h = {};
  int rc_h = mmdoc_write_patched_html((FILE *)(void *)&out_h, &single_html,
                                      hpatches, 2);
  assert(rc_h == 0);
  assert(out_h.len == base_len + 5);

  char ref_h[12];
  size_t rp = 0;
  for (size_t i = 0; i < off0; i++)
    ref_h[rp++] = base[i];
  ref_h[rp++] = 'a';
  ref_h[rp++] = '/';
  for (size_t i = off0; i < off1; i++)
    ref_h[rp++] = base[i];
  ref_h[rp++] = 'b';
  ref_h[rp++] = 'c';
  ref_h[rp++] = '/';
  for (size_t i = off1; i < base_len; i++)
    ref_h[rp++] = base[i];

  assert(rp == out_h.len);
  for (size_t i = 0; i < rp; i++)
    assert(out_h.data[i] == ref_h[i]);

  /* Out-of-order patches must be rejected cleanly */
  if (off0 < off1) {
    MmdocHtmlPatch bad_h[2] = {hpatches[1], hpatches[0]};
    MemOut out_bad = {};
    assert(mmdoc_write_patched_html((FILE *)(void *)&out_bad, &single_html,
                                    bad_h, 2) == -1);
  }
}

void proof_md_patches(void) {
  char base[5];
  size_t base_len = nondet_size();
  __CPROVER_assume(base_len <= sizeof(base));
  for (size_t i = 0; i < base_len; i++)
    base[i] = (char)nondet_uchar();

  MmdocBuf full_md = {.data = base, .len = base_len, .cap = base_len};

  size_t moff = nondet_size();
  size_t mlen = nondet_size();
  __CPROVER_assume(moff <= base_len);
  __CPROVER_assume(mlen <= base_len - moff);

  MmdocMdPatch mpatch = {
      .offset = moff,
      .full_len = mlen,
      .chap_str = "XYZ",
      .chap_len = 3,
  };
  MemOut out_m = {};
  int rc_m =
      mmdoc_write_patched_md((FILE *)(void *)&out_m, &full_md, &mpatch, 1);
  assert(rc_m == 0);
  assert(out_m.len == base_len - mlen + 3);

  char ref_m[12];
  size_t mp = 0;
  for (size_t i = 0; i < moff; i++)
    ref_m[mp++] = base[i];
  ref_m[mp++] = 'X';
  ref_m[mp++] = 'Y';
  ref_m[mp++] = 'Z';
  for (size_t i = moff + mlen; i < base_len; i++)
    ref_m[mp++] = base[i];

  assert(mp == out_m.len);
  for (size_t i = 0; i < mp; i++)
    assert(out_m.data[i] == ref_m[i]);

  /* Out-of-bounds patch length must be rejected cleanly */
  MmdocMdPatch bad_m = {
      .offset = base_len,
      .full_len = 1,
      .chap_str = "X",
      .chap_len = 1,
  };
  MemOut out_mbad = {};
  assert(mmdoc_write_patched_md((FILE *)(void *)&out_mbad, &full_md, &bad_m,
                                1) == -1);
}
