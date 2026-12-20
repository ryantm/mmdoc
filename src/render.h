/* SPDX-License-Identifier: CC0-1.0 */
#pragma once
#include "md.h"
#include "types.h"
#include <stddef.h>
#include <stdio.h>

typedef enum : uint8_t {
  RENDER_TYPE_SINGLE,
  RENDER_TYPE_MULTIPAGE,
} render_type;

typedef struct {
  char *data;
  size_t len;
  size_t cap;
} MmdocBuf;

void mmdoc_buf_init(MmdocBuf *buf, size_t initial_cap);
void mmdoc_buf_free(MmdocBuf *buf);
[[nodiscard]] int mmdoc_buf_reserve(MmdocBuf *buf, size_t extra);
[[nodiscard]] int mmdoc_buf_append(MmdocBuf *buf, const char *data, size_t len);
[[nodiscard]] int mmdoc_buf_append_html_escaped(MmdocBuf *out, const char *s,
                                                size_t len, bool esc_sq);

typedef struct {
  size_t offset;
  const char *prefix;
  size_t prefix_len;
} MmdocHtmlPatch;

typedef struct {
  size_t offset;
  size_t full_len;
  char *chap_str;
  size_t chap_len;
} MmdocMdPatch;

typedef struct {
  MmdocBuf single_html;
  MmdocHtmlPatch *html_patches;
  size_t html_patches_used;
  MmdocBuf full_md;
  MmdocMdPatch *md_patches;
  size_t md_patches_used;
  MmdocBuf search_json;
  MmdocBuf warnings;
  bool has_code_block;
} ChapterOutputs;

void chapter_outputs_free_patches(ChapterOutputs *out);
void chapter_outputs_free(ChapterOutputs *out);

[[nodiscard]] int mmdoc_write_patched_html(FILE *f, const MmdocBuf *single_html,
                                           const MmdocHtmlPatch *patches,
                                           size_t patch_count);

[[nodiscard]] int mmdoc_write_patched_md(FILE *f, const MmdocBuf *full_md,
                                         const MmdocMdPatch *patches,
                                         size_t patch_count);

typedef struct {
  MmdocBuf html;
  size_t *url_slots;
  size_t url_slots_used;
  bool has_code_block;
} MmdocTocHtml;

void mmdoc_toc_html_free(MmdocTocHtml *toc);

/* Returns code-block presence (0/1), or -1 on input/output failure. */
[[nodiscard]] int mmdoc_render_to_buf(const char *file_path, render_type type,
                                      AnchorLocationArray anchor_locations,
                                      const char *multipage_url,
                                      MmdocBuf *out_html);

[[nodiscard]] int mmdoc_render_part(const char *file_path, FILE *output_file,
                                    render_type type,
                                    AnchorLocationArray anchor_locations,
                                    const char *multipage_url);

[[nodiscard]] int mmdoc_render_toc_single(const char *file_path,
                                          FILE *output_file,
                                          AnchorLocationArray anchor_locations);

[[nodiscard]] int
mmdoc_render_toc_single_from_doc(const MdDoc *doc, const char *file_path,
                                 FILE *output_file,
                                 AnchorLocationArray anchor_locations);

[[nodiscard]] int
mmdoc_render_toc_multipage(const char *file_path,
                           AnchorLocationArray anchor_locations,
                           MmdocTocHtml *out_toc);

[[nodiscard]] int
mmdoc_render_toc_multipage_from_doc(const MdDoc *doc, const char *file_path,
                                    AnchorLocationArray anchor_locations,
                                    MmdocTocHtml *out_toc);

/* Render all outputs (Markdown, search JSON, single HTML, multi HTML) for one
 * chapter from a single already-parsed MdDoc. */
[[nodiscard]] int
mmdoc_render_chapter_from_mddoc(const MdDoc *doc, const AnchorLocation *chapter,
                                AnchorLocationArray *anchors,
                                AnchorLocationArray *chapters_by_source,
                                MmdocBuf *scratch_plain, ChapterOutputs *out);

[[nodiscard]] int
mmdoc_render_chapter_for_site(const MdDoc *doc, const AnchorLocation *chapter,
                              AnchorLocationArray *anchors,
                              AnchorLocationArray *chapters_by_source,
                              MmdocBuf *scratch_plain, ChapterOutputs *out);
