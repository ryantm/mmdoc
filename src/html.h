/* SPDX-License-Identifier: CC0-1.0 */
#pragma once
#include "types.h"
#include <stdio.h>

[[nodiscard]] int html_css(FILE *file);
[[nodiscard]] int html_js(FILE *file);
[[nodiscard]] int html_write_escaped(FILE *file, const char *text);
[[nodiscard]] int html_write_head_start(FILE *file, const char *base_href,
                                        const char *desc,
                                        const char *desc_suffix);
[[nodiscard]] int html_write_body_nav_start(FILE *file, const char *skip_prefix,
                                            bool with_search);
[[nodiscard]] int html_write_sidebar_start(FILE *file);
[[nodiscard]] char *mmdoc_url_encode_path(const char *path);
