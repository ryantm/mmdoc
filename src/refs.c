/* SPDX-License-Identifier: CC0-1.0 */
#include "refs.h"
#include "md.h"
#include <errno.h>
#include <stdckdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static constexpr size_t MAX_ANCHOR_REF_LEN = 1024;

static int collect_links(const MdDoc *doc, uint32_t root_id, Array *md_refs,
                         const char *path) {
  uint32_t stack_buf[128];
  uint32_t *stack = stack_buf;
  size_t sp = 0;
  size_t cap = sizeof(stack_buf) / sizeof(stack_buf[0]);
  int rc = 0;

  if (doc->nodes[root_id].first_child != 0)
    stack[sp++] = doc->nodes[root_id].first_child;

  while (sp > 0) {
    uint32_t c = stack[--sp];
    uint32_t next = doc->nodes[c].next_sibling;
    if (next != 0) {
      if (sp == cap) {
        size_t nc = 0;
        size_t bytes = 0;
        if (ckd_mul(&nc, cap, 2) || ckd_mul(&bytes, nc, sizeof(*stack))) {
          rc = -1;
          break;
        }
        uint32_t *ns =
            (stack == stack_buf) ? malloc(bytes) : realloc(stack, bytes);
        if (ns == nullptr) {
          rc = -1;
          break;
        }
        if (stack == stack_buf)
          memcpy(ns, stack_buf, sp * sizeof(*stack));
        stack = ns;
        cap = nc;
      }
      stack[sp++] = next;
    }

    const MdNode *n = &doc->nodes[c];
    if (n->type == MD_LINK && n->aux_len > 1) {
      const char *url = md_aux_ptr(doc, n);
      if (url[0] == '#') {
        if (n->aux_len >= MAX_ANCHOR_REF_LEN) {
          fprintf(stderr, "Anchor reference in %s exceeds %zu bytes.\n", path,
                  MAX_ANCHOR_REF_LEN - 1);
          rc = -1;
          break;
        }
        char buf[MAX_ANCHOR_REF_LEN];
        memcpy(buf, url, n->aux_len);
        buf[n->aux_len] = '\0';
        if (insert_array(md_refs, buf) != 0) {
          fprintf(stderr, "Fatal: out of memory collecting references in %s.\n",
                  path);
          rc = -1;
          break;
        }
      }
    }

    if (n->first_child != 0) {
      if (sp == cap) {
        size_t nc = 0;
        size_t bytes = 0;
        if (ckd_mul(&nc, cap, 2) || ckd_mul(&bytes, nc, sizeof(*stack))) {
          rc = -1;
          break;
        }
        uint32_t *ns =
            (stack == stack_buf) ? malloc(bytes) : realloc(stack, bytes);
        if (ns == nullptr) {
          rc = -1;
          break;
        }
        if (stack == stack_buf)
          memcpy(ns, stack_buf, sp * sizeof(*stack));
        stack = ns;
        cap = nc;
      }
      stack[sp++] = n->first_child;
    }
  }

  if (stack != stack_buf)
    free(stack);
  return rc;
}

int mmdoc_refs_from_doc(Array *md_refs, const MdDoc *doc, const char *path) {
  init_array(md_refs, 64);
  if (collect_links(doc, 1, md_refs, path) != 0)
    return 1;
  if (md_refs->used == 0) {
    fprintf(stderr, "Error %s didn't reference any anchor.\n", path);
    return 1;
  }
  return 0;
}

int mmdoc_refs(Array *md_refs, char *path) {
  init_array(md_refs, 64);
  MdDoc doc;
  if (md_parse_file(&doc, path, false) != 0) {
    fprintf(stderr, "Error opening %s: %s\n", path, strerror(errno));
    return 1;
  }
  bool failed = collect_links(&doc, 1, md_refs, path) != 0;
  md_doc_free(&doc);
  if (failed)
    return 1;
  if (md_refs->used == 0) {
    fprintf(stderr, "Error %s didn't reference any anchor.\n", path);
    return 1;
  }
  return 0;
}
