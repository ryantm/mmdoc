/* SPDX-License-Identifier: CC0-1.0 */
#pragma once

#include "md.h"
#include "types.h"

[[nodiscard]] int mmdoc_refs_from_doc(Array *md_refs, const MdDoc *doc,
                                      const char *path);
[[nodiscard]] int mmdoc_refs(Array *md_refs, char *path);
