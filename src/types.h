/* SPDX-License-Identifier: CC0-1.0 */
#pragma once
#include <unistd.h>

typedef struct {
  char **array;
  size_t used;
  size_t size;
} Array;

typedef struct {
  char *file_path;
  char *multipage_output_file_path;
  char *multipage_output_directory_path;
  char *multipage_url;
  char *multipage_base_href;
  char *anchor;
  char *title;
} AnchorLocation;

typedef struct {
  AnchorLocation *array;
  size_t used;
  size_t size;
  size_t *anchor_index;
  size_t anchor_index_size;
  void *string_arena;
} AnchorLocationArray;

typedef struct {
  char *anchor;
} HeadingInfo;

void init_anchor_location_array(AnchorLocationArray *a, size_t initialSize);
[[nodiscard]] int reserve_anchor_location_array(AnchorLocationArray *a,
                                                size_t additional);
void insert_anchor_location_array(AnchorLocationArray *a,
                                  AnchorLocation *element);
[[nodiscard]] int build_anchor_location_index(AnchorLocationArray *a);
[[nodiscard]] AnchorLocation *find_anchor_location(AnchorLocationArray *a,
                                                   const char *anchor);
void free_anchor_location(AnchorLocation *location);
void free_anchor_location_array(AnchorLocationArray *a);
void free_anchor_location_array_deep(AnchorLocationArray *a);
void init_array(Array *a, size_t initialSize);
[[nodiscard]] int insert_array(Array *a, char *element);
void free_array(Array *a);
size_t mmdoc_collect_unique_page_indices(AnchorLocationArray toc_locations,
                                         size_t *page_indices);
