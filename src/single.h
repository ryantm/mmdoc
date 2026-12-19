/* SPDX-License-Identifier: CC0-1.0 */
#pragma once
#include "inputs.h"
#include "md.h"
#include "render.h"
#include "types.h"
#include <stdio.h>

typedef struct {
  FILE *file;
  char *io_buf;
  bool has_code_block;
  bool failed;
} MmdocSingleStream;

[[nodiscard]] int
mmdoc_single_stream_open(MmdocSingleStream *stream, Inputs inputs,
                         const MdDoc *toc_doc,
                         AnchorLocationArray anchor_locations);
[[nodiscard]] int mmdoc_single_stream_write_chapter(MmdocSingleStream *stream,
                                                    const MmdocBuf *single_html,
                                                    bool has_code_block);
[[nodiscard]] int mmdoc_single_stream_finish(MmdocSingleStream *stream);
void mmdoc_single_stream_abort(MmdocSingleStream *stream);
