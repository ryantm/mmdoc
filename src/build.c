/* SPDX-License-Identifier: CC0-1.0 */
#include "build.h"
#include "anchors.h"
#include "files.h"
#include "md.h"
#include "multi.h"
#include "refs.h"
#include "render.h"
#include "single.h"
#include "types.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static size_t detect_worker_count(size_t item_count) {
  if (item_count <= 3)
    return 1;
  long cpus = sysconf(_SC_NPROCESSORS_ONLN);
  size_t workers = cpus > 1 ? (size_t)cpus : 1;
  if (workers > 16)
    workers = 16;
  if (workers > item_count)
    workers = item_count;
  return workers;
}

typedef struct {
  size_t index;
  size_t weight;
} OrderEntry;

static int compare_order_desc(const void *a, const void *b) {
  const OrderEntry *oa = a;
  const OrderEntry *ob = b;
  if (oa->weight < ob->weight)
    return 1;
  if (oa->weight > ob->weight)
    return -1;
  return oa->index < ob->index ? -1 : (oa->index > ob->index ? 1 : 0);
}

size_t *mmdoc_sort_desc_order(const size_t *weights, size_t count) {
  if (count <= 1)
    return nullptr;
  OrderEntry *entries = malloc(count * sizeof(*entries));
  size_t *order = malloc(count * sizeof(*order));
  if (entries == nullptr || order == nullptr) {
    free(entries);
    free(order);
    return nullptr;
  }
  for (size_t i = 0; i < count; i++) {
    entries[i].index = i;
    entries[i].weight = weights[i];
  }
  qsort(entries, count, sizeof(*entries), compare_order_desc);
  for (size_t i = 0; i < count; i++)
    order[i] = entries[i].index;
  free(entries);
  return order;
}

void mmdoc_run_parallel(size_t workers, void *(*fn)(void *), void *ctx) {
  if (workers <= 1) {
    fn(ctx);
    return;
  }
  pthread_t *threads = malloc((workers - 1) * sizeof(*threads));
  if (threads == nullptr) {
    fn(ctx);
    return;
  }
  size_t spawned = 0;
  for (size_t t = 0; t < workers - 1; t++) {
    if (pthread_create(&threads[t], nullptr, fn, ctx) == 0)
      spawned++;
    else
      break;
  }
  fn(ctx);
  for (size_t t = 0; t < spawned; t++)
    pthread_join(threads[t], nullptr);
  free(threads);
}

typedef struct {
  MdDoc doc;
  size_t file_size;
  bool doc_live;
} ParsedFile;

typedef struct {
  const Array *md_files;
  const size_t *parse_order;
  ParsedFile *parsed;
  size_t next_index;
  int failed;
} ParseStageCtx;

static void *parse_stage_worker(void *arg) {
  ParseStageCtx *ctx = arg;
  for (;;) {
    size_t slot = __atomic_fetch_add(&ctx->next_index, 1, __ATOMIC_RELAXED);
    if (slot >= ctx->md_files->used)
      break;
    if (__atomic_load_n(&ctx->failed, __ATOMIC_RELAXED))
      break;

    size_t i = ctx->parse_order != nullptr ? ctx->parse_order[slot] : slot;
    ParsedFile *pf = &ctx->parsed[i];
    if (md_parse_file(&pf->doc, ctx->md_files->array[i], true) != 0) {
      __atomic_store_n(&ctx->failed, 1, __ATOMIC_RELAXED);
    } else {
      pf->doc_live = true;
    }
  }
  return nullptr;
}

typedef struct {
  AnchorLocationArray toc_anchor_locations;
  const size_t *page_indices;
  const size_t *render_order;
  size_t page_count;
  const size_t *chapter_file_indices;
  ParsedFile *parsed;
  AnchorLocationArray *anchor_locations;
  AnchorLocationArray *chapters_by_source;
  ChapterOutputs *outputs;
  size_t next_index;
  int failed;
} RenderStageCtx;

static void *render_stage_worker(void *arg) {
  RenderStageCtx *ctx = arg;
  MmdocBuf scratch_plain;
  mmdoc_buf_init(&scratch_plain, 65536);
  for (;;) {
    size_t slot = __atomic_fetch_add(&ctx->next_index, 1, __ATOMIC_RELAXED);
    if (slot >= ctx->page_count)
      break;
    if (__atomic_load_n(&ctx->failed, __ATOMIC_RELAXED))
      break;

    size_t k = ctx->render_order != nullptr ? ctx->render_order[slot] : slot;
    const AnchorLocation *chapter =
        &ctx->toc_anchor_locations.array[ctx->page_indices[k]];
    ParsedFile *pf = &ctx->parsed[ctx->chapter_file_indices[k]];
    scratch_plain.len = 0;

    if (mmdoc_render_chapter_for_site(&pf->doc, chapter, ctx->anchor_locations,
                                      ctx->chapters_by_source, &scratch_plain,
                                      &ctx->outputs[k]) != 0) {
      __atomic_store_n(&ctx->failed, 1, __ATOMIC_RELAXED);
    }

    md_doc_free(&pf->doc);
    pf->doc_live = false;
  }
  mmdoc_buf_free(&scratch_plain);
  return nullptr;
}

typedef struct {
  Inputs inputs;
  AnchorLocationArray anchor_locations;
  const ChapterOutputs *outputs;
  size_t page_count;
  int result;
} SingleWriteTask;

static void *single_write_thread_fn(void *arg) {
  SingleWriteTask *task = arg;
  task->result = mmdoc_single_write_from_chapters(
      task->inputs, task->anchor_locations, task->outputs, task->page_count);
  return nullptr;
}

static size_t find_sorted_file_index(const Array *sorted_files,
                                     const char *file_path) {
  size_t lo = 0;
  size_t hi = sorted_files->used;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    int cmp = strcmp(sorted_files->array[mid], file_path);
    if (cmp == 0)
      return mid;
    if (cmp < 0)
      lo = mid + 1;
    else
      hi = mid;
  }
  return sorted_files->used;
}

static size_t build_str_hash(const char *s) {
  size_t h = 5381;
  for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; p++)
    h = ((h << 5) + h) ^ *p;
  return h;
}

typedef struct {
  const char *key;
  const char *source;
} StrSetEntry;

typedef struct {
  StrSetEntry *slots;
  size_t cap;
} StrSet;

static int str_set_init(StrSet *set, size_t expected) {
  *set = (StrSet){};
  size_t cap = 64;
  while (cap < expected * 2 + 16) {
    if (cap > SIZE_MAX / 2)
      return -1;
    cap *= 2;
  }
  set->slots = calloc(cap, sizeof(*set->slots));
  if (set->slots == nullptr)
    return -1;
  set->cap = cap;
  return 0;
}

static void str_set_free(StrSet *set) {
  free(set->slots);
  *set = (StrSet){};
}

/* Returns 0 if newly inserted, 1 if duplicate (setting *prev_source). */
static int str_set_insert(StrSet *set, const char *key, const char *source,
                          const char **prev_source) {
  size_t mask = set->cap - 1;
  size_t pos = build_str_hash(key) & mask;
  while (set->slots[pos].key != nullptr) {
    if (strcmp(set->slots[pos].key, key) == 0) {
      if (prev_source != nullptr)
        *prev_source = set->slots[pos].source;
      return 1;
    }
    pos = (pos + 1) & mask;
  }
  set->slots[pos].key = key;
  set->slots[pos].source = source;
  return 0;
}

static bool is_reserved_template_anchor(const char *anchor) {
  static const char *const reserved[] = {
      "#sidebar-checkbox",    "#sidebar",        "#main",
      "#main-content",        "#search-panel",   "#search",
      "#search-status",       "#search-results", "#chapter-previous-button",
      "#chapter-next-button",
  };
  for (size_t i = 0; i < sizeof(reserved) / sizeof(reserved[0]); i++) {
    if (strcmp(anchor, reserved[i]) == 0)
      return true;
  }
  return false;
}

static int validate_output_paths(AnchorLocationArray toc_anchor_locations,
                                 const size_t *page_indices,
                                 size_t page_count) {
  if (page_count <= 1)
    return 0;
  StrSet seen = {};
  if (str_set_init(&seen, page_count) != 0)
    return -1;
  for (size_t k = 0; k < page_count; k++) {
    const AnchorLocation *loc = &toc_anchor_locations.array[page_indices[k]];
    const char *prev_src = nullptr;
    if (str_set_insert(&seen, loc->multipage_output_file_path, loc->file_path,
                       &prev_src) != 0) {
      fprintf(stderr,
              "Error: output path collision '%s' between '%s' and '%s'\n",
              loc->multipage_output_file_path, prev_src, loc->file_path);
      str_set_free(&seen);
      return -1;
    }
  }
  str_set_free(&seen);
  return 0;
}

static int validate_published_anchors(const char *toc_path,
                                      const Array *md_files,
                                      const ParsedFile *parsed,
                                      const size_t *chapter_file_indices,
                                      size_t page_count) {
  MdDoc toc_doc = {};
  if (md_parse_file(&toc_doc, toc_path, true) != 0)
    return -1;

  size_t total = toc_doc.anchors.used;
  for (size_t k = 0; k < page_count; k++)
    total += parsed[chapter_file_indices[k]].doc.anchors.used;

  StrSet seen = {};
  if (str_set_init(&seen, total) != 0) {
    md_doc_free(&toc_doc);
    return -1;
  }

  int rc = 0;
  for (size_t j = 0; j < toc_doc.anchors.used; j++) {
    const char *anchor = toc_doc.anchors.array[j];
    if (is_reserved_template_anchor(anchor)) {
      fprintf(stderr,
              "Error: anchor '%s' in '%s' collides with reserved template ID\n",
              anchor, toc_path);
      rc = -1;
      goto out;
    }
    const char *prev_src = nullptr;
    if (str_set_insert(&seen, anchor, toc_path, &prev_src) != 0) {
      fprintf(stderr,
              "Error: duplicate anchor '%s' in '%s' (already in '%s')\n",
              anchor, toc_path, prev_src);
      rc = -1;
      goto out;
    }
  }

  for (size_t k = 0; k < page_count; k++) {
    size_t fidx = chapter_file_indices[k];
    const char *file_path = md_files->array[fidx];
    const Array *anchors = &parsed[fidx].doc.anchors;
    for (size_t j = 0; j < anchors->used; j++) {
      const char *anchor = anchors->array[j];
      if (is_reserved_template_anchor(anchor)) {
        fprintf(
            stderr,
            "Error: anchor '%s' in '%s' collides with reserved template ID\n",
            anchor, file_path);
        rc = -1;
        goto out;
      }
      const char *prev_src = nullptr;
      if (str_set_insert(&seen, anchor, file_path, &prev_src) != 0) {
        fprintf(stderr,
                "Error: duplicate anchor '%s' in '%s' (already in '%s')\n",
                anchor, file_path, prev_src);
        rc = -1;
        goto out;
      }
    }
  }

out:
  str_set_free(&seen);
  md_doc_free(&toc_doc);
  return rc;
}

int mmdoc_build(Inputs inputs) {
  int result = -1;
  Array toc_refs = {};
  Array md_files = {};
  Array img_files = {};
  AnchorLocationArray anchor_locations = {};
  AnchorLocationArray toc_anchor_locations = {};
  AnchorLocationArray chapters_by_source = {};
  ParsedFile *parsed = nullptr;
  size_t *page_indices = nullptr;
  size_t *chapter_file_indices = nullptr;
  ChapterOutputs *outputs = nullptr;
  size_t page_count = 0;

  if (0 != mmdoc_refs(&toc_refs, inputs.toc_path))
    goto cleanup;

  init_array(&md_files, 100);
  init_array(&img_files, 32);
  if (mmdoc_collect_source_files(&md_files, &img_files, inputs) != 0)
    goto cleanup;

  /* Stage A: Parse every Markdown file once (in parallel, largest files first)
   * into compact 32-byte flat-array MdDoc ASTs while collecting anchors+titles.
   */
  if (md_files.used > 0) {
    parsed = calloc(md_files.used, sizeof(*parsed));
    if (parsed == nullptr)
      goto cleanup;

    size_t *parse_order = nullptr;
    if (md_files.used > 1) {
      size_t *weights = malloc(md_files.used * sizeof(*weights));
      if (weights != nullptr) {
        for (size_t i = 0; i < md_files.used; i++) {
          struct stat st;
          size_t sz = (stat(md_files.array[i], &st) == 0 && st.st_size > 0)
                          ? (size_t)st.st_size
                          : 0;
          parsed[i].file_size = sz;
          weights[i] = sz;
        }
        parse_order = mmdoc_sort_desc_order(weights, md_files.used);
        free(weights);
      }
    }

    ParseStageCtx parse_ctx = {
        .md_files = &md_files,
        .parse_order = parse_order,
        .parsed = parsed,
        .next_index = 0,
        .failed = 0,
    };
    mmdoc_run_parallel(detect_worker_count(md_files.used), parse_stage_worker,
                       &parse_ctx);
    free(parse_order);
    if (parse_ctx.failed)
      goto cleanup;
  }

  /* Build anchor_locations in deterministic sorted file order. */
  size_t total_anchors = 0;
  for (size_t i = 0; i < md_files.used; i++)
    total_anchors += parsed[i].doc.anchors.used;
  init_anchor_location_array(&anchor_locations,
                             total_anchors > 0 ? total_anchors : 64);
  const char *index_anchor = toc_refs.array[0];
  bool found_index_page = false;
  for (size_t i = 0; i < md_files.used; i++) {
    bool is_index_page = false;
    for (size_t j = 0; !found_index_page && j < parsed[i].doc.anchors.used;
         j++) {
      if (strcmp(parsed[i].doc.anchors.array[j], index_anchor) == 0) {
        is_index_page = true;
        found_index_page = true;
      }
    }
    if (mmdoc_anchors_add_file(&anchor_locations, md_files.array[i],
                               &parsed[i].doc.anchors, parsed[i].doc.title,
                               is_index_page, inputs) != 0)
      goto cleanup;
  }
  if (build_anchor_location_index(&anchor_locations) != 0)
    goto cleanup;

  init_anchor_location_array(&toc_anchor_locations, toc_refs.used);
  if (0 != mmdoc_anchors_find_toc_anchors(&toc_anchor_locations, &toc_refs,
                                          &anchor_locations))
    goto cleanup;
  free_array(&toc_refs);

  if (toc_anchor_locations.used > 0) {
    page_indices = malloc(toc_anchor_locations.used * sizeof(*page_indices));
    if (page_indices == nullptr)
      goto cleanup;
    page_count =
        mmdoc_collect_unique_page_indices(toc_anchor_locations, page_indices);
  }

  bool *used_file = md_files.used > 0 ? calloc(md_files.used, 1) : nullptr;
  if (page_count > 0) {
    chapter_file_indices = malloc(page_count * sizeof(*chapter_file_indices));
    outputs = calloc(page_count, sizeof(*outputs));
    if (chapter_file_indices == nullptr || outputs == nullptr ||
        (md_files.used > 0 && used_file == nullptr)) {
      free(used_file);
      goto cleanup;
    }
  }

  init_anchor_location_array(&chapters_by_source, page_count);
  for (size_t k = 0; k < page_count; k++) {
    AnchorLocation chapter = toc_anchor_locations.array[page_indices[k]];
    size_t fidx = find_sorted_file_index(&md_files, chapter.file_path);
    if (fidx >= md_files.used) {
      free(used_file);
      goto cleanup;
    }
    chapter_file_indices[k] = fidx;
    used_file[fidx] = true;
    chapter.anchor = chapter.file_path;
    insert_anchor_location_array(&chapters_by_source, &chapter);
  }
  if (build_anchor_location_index(&chapters_by_source) != 0) {
    free(used_file);
    goto cleanup;
  }

  for (size_t i = 0; i < md_files.used; i++) {
    if ((used_file == nullptr || !used_file[i]) && parsed[i].doc_live) {
      md_doc_free(&parsed[i].doc);
      parsed[i].doc_live = false;
    }
  }
  free(used_file);

  if (validate_output_paths(toc_anchor_locations, page_indices, page_count) !=
          0 ||
      validate_published_anchors(inputs.toc_path, &md_files, parsed,
                                 chapter_file_indices, page_count) != 0)
    goto cleanup;

  /* Stage B: Render all outputs (HTML, search JSON, Markdown) per chapter in
   * parallel (largest files first) from the flat MdDoc AST. */
  if (page_count > 0) {
    size_t *render_order = nullptr;
    if (page_count > 1) {
      size_t *weights = malloc(page_count * sizeof(*weights));
      if (weights != nullptr) {
        for (size_t k = 0; k < page_count; k++)
          weights[k] = parsed[chapter_file_indices[k]].file_size;
        render_order = mmdoc_sort_desc_order(weights, page_count);
        free(weights);
      }
    }

    RenderStageCtx render_ctx = {
        .toc_anchor_locations = toc_anchor_locations,
        .page_indices = page_indices,
        .render_order = render_order,
        .page_count = page_count,
        .chapter_file_indices = chapter_file_indices,
        .parsed = parsed,
        .anchor_locations = &anchor_locations,
        .chapters_by_source = &chapters_by_source,
        .outputs = outputs,
        .next_index = 0,
        .failed = 0,
    };
    mmdoc_run_parallel(detect_worker_count(page_count), render_stage_worker,
                       &render_ctx);
    free(render_order);
    if (render_ctx.failed)
      goto cleanup;
  }

  for (size_t k = 0; k < page_count; k++) {
    if (outputs[k].warnings.len > 0)
      fwrite(outputs[k].warnings.data, 1, outputs[k].warnings.len, stderr);
  }

  /* Stage C: Write single-page HTML concurrently with multi-page HTML +
   * search + Markdown, then copy images collected in Stage A. */
  {
    SingleWriteTask single_task = {
        .inputs = inputs,
        .anchor_locations = anchor_locations,
        .outputs = outputs,
        .page_count = page_count,
        .result = -1,
    };
    pthread_t single_thread;
    bool spawned_single =
        pthread_create(&single_thread, nullptr, single_write_thread_fn,
                       &single_task) == 0;
    if (!spawned_single)
      single_write_thread_fn(&single_task);

    int multi_rc = mmdoc_multi_write_from_chapters(
        inputs, toc_anchor_locations, page_indices, page_count,
        anchor_locations, outputs, detect_worker_count(page_count));

    if (spawned_single)
      pthread_join(single_thread, nullptr);

    if (single_task.result != 0 || multi_rc != 0)
      goto cleanup;
  }

  if (0 != mmdoc_copy_img_files(&img_files, inputs))
    goto cleanup;

  result = 0;

cleanup:
  if (outputs != nullptr) {
    for (size_t k = 0; k < page_count; k++)
      chapter_outputs_free(&outputs[k]);
    free(outputs);
  }
  if (parsed != nullptr) {
    for (size_t i = 0; i < md_files.used; i++) {
      if (parsed[i].doc_live)
        md_doc_free(&parsed[i].doc);
    }
    free(parsed);
  }
  free(chapter_file_indices);
  free(page_indices);
  free_anchor_location_array(&chapters_by_source);
  free_array(&toc_refs);
  free_array(&md_files);
  free_array(&img_files);
  free_anchor_location_array(&toc_anchor_locations);
  free_anchor_location_array_deep(&anchor_locations);
  return result;
}
