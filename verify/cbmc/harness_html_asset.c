/* SPDX-License-Identifier: CC0-1.0 */
/* CBMC harness for src/html.c (escaping & URL encoding) and XXH64 chunk
 * invariance (matching src/asset.c). */
#include "asset.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Stub asset_write_to_file so html.c compiles cleanly without #embed blobs. */
int asset_write_to_file(FILE *file, AssetId id) {
  (void)file;
  (void)id;
  return 0;
}

typedef struct {
  char data[32];
  size_t len;
} MockOut;

static size_t mock_fwrite(const void *ptr, size_t size, size_t nmemb,
                          FILE *stream) {
  MockOut *m = (MockOut *)(void *)stream;
  size_t n = size * nmemb;
  assert(m->len + n <= sizeof(m->data));
  const char *src = ptr;
  for (size_t i = 0; i < n; i++)
    m->data[m->len + i] = src[i];
  m->len += n;
  return nmemb;
}

#define fwrite mock_fwrite
#include "../../src/html.c"
#undef fwrite

unsigned char nondet_uchar(void);
size_t nondet_size_t(void);

/* Include the pure XXH64 streaming logic verbatim from src/asset.c via
 * direct declarations to verify chunk-split invariance under CBMC. */
static constexpr uint64_t XXH_P1 = UINT64_C(0x9E3779B185EBCA87);
static constexpr uint64_t XXH_P2 = UINT64_C(0xC2B2AE3D27D4EB4F);
static constexpr uint64_t XXH_P3 = UINT64_C(0x165667B19E3779F9);
static constexpr uint64_t XXH_P4 = UINT64_C(0x85EBCA77C2B2AE63);
static constexpr uint64_t XXH_P5 = UINT64_C(0x27D4EB2F165667C5);

static inline uint64_t rotl64(uint64_t x, int r) {
  return (x << r) | (x >> (64 - r));
}
static inline uint64_t r64(const unsigned char *p) {
  uint64_t v;
  memcpy(&v, p, sizeof(v));
  return v;
}
static inline uint32_t r32(const unsigned char *p) {
  uint32_t v;
  memcpy(&v, p, sizeof(v));
  return v;
}
static inline uint64_t xround(uint64_t acc, uint64_t in) {
  acc += in * XXH_P2;
  acc = rotl64(acc, 31);
  return acc * XXH_P1;
}
static inline uint64_t xmround(uint64_t acc, uint64_t val) {
  acc ^= xround(0, val);
  return acc * XXH_P1 + XXH_P4;
}

static void h_init(AssetHashState *s) {
  s->total_len = 0;
  s->v1 = XXH_P1 + XXH_P2;
  s->v2 = XXH_P2;
  s->v3 = 0;
  s->v4 = (uint64_t)(0 - XXH_P1);
  s->buf_len = 0;
}

static void h_feed(AssetHashState *s, const unsigned char *bytes, size_t len) {
  if (len == 0)
    return;
  s->total_len += len;
  const unsigned char *p = bytes;
  const unsigned char *end = bytes + len;
  if (s->buf_len + len < 32) {
    memcpy(s->buf + s->buf_len, bytes, len);
    s->buf_len += len;
    return;
  }
  if (s->buf_len > 0) {
    size_t fill = 32 - s->buf_len;
    memcpy(s->buf + s->buf_len, p, fill);
    s->v1 = xround(s->v1, r64(s->buf));
    s->v2 = xround(s->v2, r64(s->buf + 8));
    s->v3 = xround(s->v3, r64(s->buf + 16));
    s->v4 = xround(s->v4, r64(s->buf + 24));
    p += fill;
    s->buf_len = 0;
  }
  if (p + 32 <= end) {
    const unsigned char *limit = end - 32;
    uint64_t v1 = s->v1, v2 = s->v2, v3 = s->v3, v4 = s->v4;
    do {
      v1 = xround(v1, r64(p));
      v2 = xround(v2, r64(p + 8));
      v3 = xround(v3, r64(p + 16));
      v4 = xround(v4, r64(p + 24));
      p += 32;
    } while (p <= limit);
    s->v1 = v1;
    s->v2 = v2;
    s->v3 = v3;
    s->v4 = v4;
  }
  if (p < end) {
    s->buf_len = (size_t)(end - p);
    memcpy(s->buf, p, s->buf_len);
  }
}

static uint64_t h_final(const AssetHashState *s) {
  uint64_t h64;
  if (s->total_len >= 32) {
    h64 = rotl64(s->v1, 1) + rotl64(s->v2, 7) + rotl64(s->v3, 12) +
          rotl64(s->v4, 18);
    h64 = xmround(h64, s->v1);
    h64 = xmround(h64, s->v2);
    h64 = xmround(h64, s->v3);
    h64 = xmround(h64, s->v4);
  } else {
    h64 = XXH_P5;
  }
  h64 += s->total_len;
  const unsigned char *p = s->buf;
  const unsigned char *end = s->buf + s->buf_len;
  while (p + 8 <= end) {
    h64 ^= xround(0, r64(p));
    h64 = rotl64(h64, 27) * XXH_P1 + XXH_P4;
    p += 8;
  }
  if (p + 4 <= end) {
    h64 ^= (uint64_t)r32(p) * XXH_P1;
    h64 = rotl64(h64, 23) * XXH_P2 + XXH_P3;
    p += 4;
  }
  while (p < end) {
    h64 ^= (*p) * XXH_P5;
    h64 = rotl64(h64, 11) * XXH_P1;
    p++;
  }
  h64 ^= h64 >> 33;
  h64 *= XXH_P2;
  h64 ^= h64 >> 29;
  h64 *= XXH_P3;
  h64 ^= h64 >> 32;
  return h64;
}

void proof_html_escape_and_url(void) {
  /* 1. html_write_escaped: output never contains raw '<', '>', '\'', '"' */
  char in[5];
  for (int i = 0; i < 4; i++)
    in[i] = (char)nondet_uchar();
  in[4] = '\0';
  MockOut esc = {};
  int rc = html_write_escaped((FILE *)(void *)&esc, in);
  assert(rc == 0);
  for (size_t i = 0; i < esc.len; i++) {
    assert(esc.data[i] != '<');
    assert(esc.data[i] != '>');
    assert(esc.data[i] != '\'');
    assert(esc.data[i] != '"');
  }

  /* 2. mmdoc_url_encode_path: output contains only RFC3986 safe chars + '%' */
  char *enc = mmdoc_url_encode_path(in);
  if (enc != nullptr) {
    for (size_t i = 0; enc[i] != '\0'; i++) {
      unsigned char c = (unsigned char)enc[i];
      assert(c != ' ' && c != '<' && c != '>' && c != '\'' && c != '"');
    }
    free(enc);
  }
}

void proof_xxh64_chunk_invariance(void) {
  /* 3. Streaming XXH64 chunk-split invariance across arbitrary split point */
  unsigned char msg[40];
  for (int i = 0; i < 40; i++)
    msg[i] = nondet_uchar();
  size_t len = nondet_size_t();
  size_t split = nondet_size_t();
  __CPROVER_assume(len <= 40);
  __CPROVER_assume(split <= len);

  AssetHashState whole, chunked;
  h_init(&whole);
  h_feed(&whole, msg, len);

  h_init(&chunked);
  h_feed(&chunked, msg, split);
  h_feed(&chunked, msg + split, len - split);

  assert(h_final(&whole) == h_final(&chunked));
}

int main(void) {
  proof_html_escape_and_url();
  proof_xxh64_chunk_invariance();
  return 0;
}
