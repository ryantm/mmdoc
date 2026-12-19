/* SPDX-License-Identifier: CC0-1.0 */
#pragma once

#include "asset.h"
#include "inputs.h"
#include "md.h"
#include "render.h"
#include "types.h"
#include <stdio.h>
#include <sys/types.h>

typedef struct {
  MmdocTocHtml toc_html;
  char *staging;
  char *index_path;
  char *full_path;
  char *search_path;
  FILE *index_file;
  FILE *full_file;
  FILE *search_file;
  char *full_io_buf;
  char *search_io_buf;
  AssetHashState search_hash;
  size_t chapters_committed;
  bool any_code_blocks;
  bool failed;
} MmdocMultiStream;

[[nodiscard]] int mmdoc_multi_stream_open(MmdocMultiStream *ms, Inputs inputs,
                                          const MdDoc *toc_doc,
                                          AnchorLocationArray anchor_locations);

[[nodiscard]] int mmdoc_multi_write_chapter_files(
    Inputs inputs, const MmdocTocHtml *toc_html, const AnchorLocation *loc,
    const AnchorLocation *prev, const AnchorLocation *next,
    const ChapterOutputs *chap, off_t *out_hash_offset);

[[nodiscard]] int mmdoc_multi_stream_commit_chapter(
    MmdocMultiStream *ms, const AnchorLocation *chapter,
    const MmdocBuf *full_md, const MmdocBuf *search_json, bool has_code_block);

[[nodiscard]] int
mmdoc_multi_stream_finish(MmdocMultiStream *ms, Inputs inputs,
                          AnchorLocationArray toc_anchor_locations,
                          const size_t *page_indices, size_t page_count,
                          const off_t *hash_offsets);

void mmdoc_multi_stream_abort(MmdocMultiStream *ms);
