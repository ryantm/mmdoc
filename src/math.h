/* SPDX-License-Identifier: CC0-1.0 */
#pragma once

#include "render.h"
#include <stddef.h>

/* Pre-render TeX/LaTeX/MathJax math expression into valid HTML5 MathML Core.
 * display = true emits <math display="block">...</math>;
 * display = false emits <math>...</math>.
 * Strictly bounded in time and memory: malformed or unknown TeX degrades
 * gracefully without emitting invalid HTML/MathML.
 * Returns 0 on success, -1 only on memory allocation failure. */
[[nodiscard]] int mmdoc_render_math(MmdocBuf *out, const char *tex,
                                    size_t tex_len, bool display);
