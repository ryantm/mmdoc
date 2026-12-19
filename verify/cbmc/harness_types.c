/* SPDX-License-Identifier: CC0-1.0 */
/* CBMC bounded model checking harness for src/types.c. */
#include "types.h"
#include <assert.h>
#include <string.h>

size_t nondet_size_t(void);

int main(void) {
  /* Dynamic string array: zero-capacity growth + exact element preservation. */
  Array a;
  init_array(&a, 0);
  char *e1 = "alpha";
  char *e2 = "beta";
  if (insert_array(&a, e1) == 0) {
    assert(a.used == 1);
    assert(a.array[0] == e1);
    if (insert_array(&a, e2) == 0) {
      assert(a.used == 2);
      assert(a.array[0] == e1);
      assert(a.array[1] == e2);
    }
  }
  free_array(&a);
  assert(a.array == nullptr && a.used == 0 && a.size == 0);

  /* AnchorLocationArray hash index lookup and page deduplication by file_path.
   */
  AnchorLocationArray locs;
  init_anchor_location_array(&locs, 0);
  if (reserve_anchor_location_array(&locs, 3) == 0) {
    AnchorLocation l0 = {.anchor = "#a",
                         .file_path = "p1.md",
                         .multipage_output_file_path = "out/p1/index.html"};
    AnchorLocation l1 = {.anchor = "#b",
                         .file_path = "p1.md",
                         .multipage_output_file_path = "out/p1/index.html"};
    AnchorLocation l2 = {.anchor = "#c",
                         .file_path = "p2.md",
                         .multipage_output_file_path = "out/p2/index.html"};
    insert_anchor_location_array(&locs, &l0);
    insert_anchor_location_array(&locs, &l1);
    insert_anchor_location_array(&locs, &l2);

    if (locs.used == 3 && build_anchor_location_index(&locs) == 0) {
      AnchorLocation *fa = find_anchor_location(&locs, "#a");
      AnchorLocation *fc = find_anchor_location(&locs, "#c");
      AnchorLocation *fm = find_anchor_location(&locs, "#missing");
      assert(fa != nullptr && strcmp(fa->file_path, "p1.md") == 0);
      assert(fc != nullptr && strcmp(fc->file_path, "p2.md") == 0);
      assert(fm == nullptr);
    }

    size_t page_indices[3];
    size_t pc = mmdoc_collect_unique_page_indices(locs, page_indices);
    if (locs.used == 3) {
      /* p1.md appears twice -> deduplicated to 2 distinct pages. */
      assert(pc == 2);
      assert(page_indices[0] == 0);
      assert(page_indices[1] == 2);
    }
  }
  free_anchor_location_array(&locs);
  return 0;
}
