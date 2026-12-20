/* SPDX-License-Identifier: CC0-1.0 */
#pragma once

#include "render.h"
#include <stddef.h>

/* Strictly O(n) build-time syntax highlighter using an equivalence-class,
 * SWAR-accelerated pushdown automaton (EC-SWAR-PDA) with O(1) CHD minimal
 * perfect hash keyword/alias tables. Emits compact, valid HTML5 autonomous
 * custom elements (<h-c>, <h-k>, <h-s>, <h-n>, <h-a>, <h-v>, <h-t>, <h-p>).
 * Returns 0 on success, -1 on allocation failure. */
[[nodiscard]] int mmdoc_highlight_code(MmdocBuf *out, const char *lang,
                                       size_t lang_len, const char *code,
                                       size_t code_len);
