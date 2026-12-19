/* SPDX-License-Identifier: CC0-1.0 */
/* libFuzzer target: Markdown parser + AST invariants + bounds-checked extras.
 */
#include "md.h"
#include "render.h"
#include <assert.h>
#include <ctype.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  if (size > 65536)
    return 0;

  MdDoc doc;
  int rc = md_parse_buffer(&doc, (const char *)data, size, "fuzz.md", true);
  if (rc != 0)
    return 0;

  /* Invariants that must ALWAYS hold on parse success: */
  assert(!doc.parse_error);
  assert(!doc.anchor_overflow);
  assert(doc.nodes_len >= 1);
  assert(doc.title != nullptr);

  /* Every node slice and sibling/child index must be strictly in bounds. */
  for (uint32_t i = 0; i < doc.nodes_len; i++) {
    const MdNode *n = &doc.nodes[i];
    assert(n->first_child < doc.nodes_len);
    assert(n->last_child < doc.nodes_len);
    assert(n->next_sibling < doc.nodes_len);
    if (n->text_len > 0) {
      size_t cap = (n->flags & MD_F_TEXT_POOL) ? doc.pool_len : doc.src_len;
      assert((size_t)n->text_off <= cap &&
             (size_t)n->text_len <= cap - n->text_off);
    }
    if (n->aux_len > 0) {
      size_t cap = (n->flags & MD_F_AUX_POOL) ? doc.pool_len : doc.src_len;
      assert((size_t)n->aux_off <= cap &&
             (size_t)n->aux_len <= cap - n->aux_off);
    }
  }

  /* Out-of-bounds md_find_extra must return nullptr. */
  assert(md_find_extra(&doc, doc.nodes_len) == nullptr);
  assert(md_find_extra(&doc, UINT32_MAX) == nullptr);

  /* Site-mode rendering must succeed cleanly without UB/crashes. */
  AnchorLocationArray empty_a = {};
  AnchorLocation ch = {
      .file_path = "fuzz.md",
      .anchor = "#fuzz",
      .title = "fuzz",
      .multipage_url = "./",
      .multipage_base_href = "",
  };
  MmdocBuf plain = {};
  ChapterOutputs out = {};
  mmdoc_buf_init(&plain, 256);
  if (mmdoc_render_chapter_for_site(&doc, &ch, &empty_a, &empty_a, &plain,
                                    &out) == 0) {
    /* Site HTML must never emit raw envelope-breaking </main>, and any raw
     * <nav> emitted must be strictly balanced with </nav>. */
    if (out.single_html.data != nullptr) {
      const char *h = out.single_html.data;
      size_t hl = out.single_html.len;
      size_t nav_open = 0, nav_close = 0;
      for (size_t i = 0; i < hl; i++) {
        if (i + 7 <= hl && h[i] == '<' && h[i + 1] == '/' &&
            tolower((unsigned char)h[i + 2]) == 'm' &&
            tolower((unsigned char)h[i + 3]) == 'a' &&
            tolower((unsigned char)h[i + 4]) == 'i' &&
            tolower((unsigned char)h[i + 5]) == 'n' && h[i + 6] == '>')
          assert(0 && "raw </main> escaped site HTML balancer");
        if (i + 5 <= hl && h[i] == '<' &&
            tolower((unsigned char)h[i + 1]) == 'n' &&
            tolower((unsigned char)h[i + 2]) == 'a' &&
            tolower((unsigned char)h[i + 3]) == 'v' &&
            (h[i + 4] == '>' || isspace((unsigned char)h[i + 4])))
          nav_open++;
        else if (i + 6 <= hl && h[i] == '<' && h[i + 1] == '/' &&
                 tolower((unsigned char)h[i + 2]) == 'n' &&
                 tolower((unsigned char)h[i + 3]) == 'a' &&
                 tolower((unsigned char)h[i + 4]) == 'v' && h[i + 5] == '>')
          nav_close++;
      }
      assert(nav_open == nav_close);
    }
  }
  chapter_outputs_free(&out);
  mmdoc_buf_free(&plain);

  md_doc_free(&doc);
  assert(md_find_extra(&doc, 0) == nullptr);
  return 0;
}
