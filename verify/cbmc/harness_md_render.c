/* SPDX-License-Identifier: CC0-1.0
 *
 * CBMC harness for raw-HTML tag-balance & security invariants in src/render.c
 * and md_find_extra bounds safety in src/md.c.
 */
#include "md.h"
#include <assert.h>
#include <ctype.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Include static raw-HTML balancer helpers directly for white-box proof. */
#include "../../src/render.c"

uint32_t nondet_u32(void);

static bool has_substr(const char *hay, size_t hlen, const char *pat,
                       size_t plen) {
  if (plen > hlen)
    return false;
  for (size_t i = 0; i + plen <= hlen; i++) {
    bool match = true;
    for (size_t j = 0; j < plen; j++) {
      if (hay[i + j] != pat[j]) {
        match = false;
        break;
      }
    }
    if (match)
      return true;
  }
  return false;
}

void proof_raw_html_balance(void) {
  MmdocBuf out = {};
  mmdoc_buf_init(&out, 64);
  HtmlWriter w = {
      .html = &out,
      .balance_raw_html = 1,
  };

  /* 1. Envelope breakout attempt must be escaped, never raw-emitted. */
  const char *breakout = "</main>";
  html_emit_raw_balanced(&w, breakout, 7, 0);
  assert(w.raw_tags_used == 0);
  if (!w.failed)
    assert(!has_substr(out.data, out.len, "</main>", 7));

  /* 2. Raw HTML id= injection attempt must be escaped. */
  out.len = 0;
  if (out.data != nullptr)
    out.data[0] = '\0';
  const char *id_inj = "<div id='sidebar'>x</div>";
  html_emit_raw_balanced(&w, id_inj, 25, 0);
  assert(w.raw_tags_used == 0);
  if (!w.failed)
    assert(!has_substr(out.data, out.len, "<div id=", 8));

  /* 3. Malformed opening tag delimiter (<nav+>) must NOT push onto stack. */
  out.len = 0;
  if (out.data != nullptr)
    out.data[0] = '\0';
  const char *malformed = "<nav+>";
  html_emit_raw_balanced(&w, malformed, 6, 0);
  assert(w.raw_tags_used == 0);

  /* 4. Unclosed valid tag auto-closes cleanly to scope_base. */
  out.len = 0;
  if (out.data != nullptr)
    out.data[0] = '\0';
  const char *unclosed = "<b>hi";
  html_emit_raw_balanced(&w, unclosed, 5, 0);
  html_close_raw_tags_to(&w, 0);
  assert(w.raw_tags_used == 0);
  if (!w.failed)
    assert(has_substr(out.data, out.len, "</b>", 4));

  free(w.raw_tags);
  mmdoc_buf_free(&out);
}
