/* SPDX-License-Identifier: CC0-1.0 */
#pragma once

#include "render.h"
#include <stddef.h>

/* Strictly O(n) single-pass build-time syntax highlighter emitting
 * HTML-escaped <span class="hljs-..."> markup into out.
 * Returns 0 on success, -1 on allocation failure. */
[[nodiscard]] int mmdoc_highlight_code(MmdocBuf *out, const char *lang,
                                       size_t lang_len, const char *code,
                                       size_t code_len);
