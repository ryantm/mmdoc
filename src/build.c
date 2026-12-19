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
#include <errno.h>
#include <pthread.h>
#ifdef __GLIBC__
#include <malloc.h>
#endif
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
  if (workers > 8)
    workers = 8;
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
  Array anchors;
  char *title;
  size_t file_size;
  uint64_t content_hash;
  bool doc_live;
  bool meta_detached;
} ParsedFile;

typedef struct {
  const Array *md_files;
  const size_t *parse_order;
  ParsedFile *parsed;
  size_t next_index;
  bool detach_ast;
  int failed;
} ParseStageCtx;

static uint64_t hash_buffer_xxh64(const char *data, size_t len) {
  AssetHashState st;
  asset_hash_state_init(&st);
  asset_hash_state_feed(&st, (const unsigned char *)data, len);
  return asset_hash_state_final(&st);
}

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
    int prc = ctx->detach_ast
                  ? md_parse_file_meta_only(&pf->doc, ctx->md_files->array[i])
                  : md_parse_file(&pf->doc, ctx->md_files->array[i], true);
    if (prc != 0) {
      __atomic_store_n(&ctx->failed, 1, __ATOMIC_RELAXED);
    } else if (ctx->detach_ast) {
      pf->content_hash = hash_buffer_xxh64(pf->doc.src, pf->doc.src_len);
      pf->anchors = pf->doc.anchors;
      pf->title = pf->doc.title;
      pf->doc.anchors = (Array){};
      pf->doc.title = nullptr;
      pf->meta_detached = true;
      md_doc_free(&pf->doc);
      pf->doc_live = false;
    } else {
      pf->doc_live = true;
    }
  }
  return nullptr;
}

static const Array *parsed_file_anchors(const ParsedFile *pf) {
  return pf->meta_detached ? &pf->anchors : &pf->doc.anchors;
}

static const char *parsed_file_title(const ParsedFile *pf) {
  return pf->meta_detached ? pf->title : pf->doc.title;
}

static void parsed_file_free(ParsedFile *pf) {
  if (pf->doc_live) {
    md_doc_free(&pf->doc);
    pf->doc_live = false;
  }
  if (pf->meta_detached) {
    free_array(&pf->anchors);
    free(pf->title);
    pf->title = nullptr;
    pf->meta_detached = false;
  }
}

typedef struct {
  ChapterOutputs out;
  size_t chapter_idx;
  bool ready;
} StreamingSlot;

typedef struct {
  Inputs inputs;
  const MmdocTocHtml *toc_html;
  AnchorLocationArray toc_anchor_locations;
  const size_t *page_indices;
  size_t page_count;
  const size_t *chapter_file_indices;
  ParsedFile *parsed;
  AnchorLocationArray *anchor_locations;
  AnchorLocationArray *chapters_by_source;
  off_t *hash_offsets;
  StreamingSlot *ring;
  size_t window;
  pthread_mutex_t mu;
  pthread_cond_t cv;
  size_t next_claim;
  size_t commit_next;
  bool failed;
} StreamBuildCtx;

static void *stream_render_worker(void *arg) {
  StreamBuildCtx *ctx = arg;
  MmdocBuf scratch_plain;
  mmdoc_buf_init(&scratch_plain, 65536);

  for (;;) {
    size_t k = 0;
    pthread_mutex_lock(&ctx->mu);
    while (!ctx->failed && ctx->next_claim < ctx->page_count &&
           ctx->next_claim >= ctx->commit_next + ctx->window) {
      pthread_cond_wait(&ctx->cv, &ctx->mu);
    }
    if (ctx->failed || ctx->next_claim >= ctx->page_count) {
      pthread_mutex_unlock(&ctx->mu);
      break;
    }
    k = ctx->next_claim++;
    pthread_mutex_unlock(&ctx->mu);

    const AnchorLocation *chapter =
        &ctx->toc_anchor_locations.array[ctx->page_indices[k]];
    const AnchorLocation *prev =
        k > 0 ? &ctx->toc_anchor_locations.array[ctx->page_indices[k - 1]]
              : nullptr;
    const AnchorLocation *next =
        k + 1 < ctx->page_count
            ? &ctx->toc_anchor_locations.array[ctx->page_indices[k + 1]]
            : nullptr;
    ParsedFile *pf = &ctx->parsed[ctx->chapter_file_indices[k]];
    scratch_plain.len = 0;

    ChapterOutputs local = {};
    MdDoc reparsed = {};
    const MdDoc *doc_ptr = nullptr;
    int rc = 0;
    if (pf->doc_live) {
      doc_ptr = &pf->doc;
    } else {
      if (md_parse_file(&reparsed, chapter->file_path, false) != 0 ||
          hash_buffer_xxh64(reparsed.src, reparsed.src_len) !=
              pf->content_hash) {
        rc = -1;
      } else {
        doc_ptr = &reparsed;
      }
    }
    if (rc == 0) {
      rc = mmdoc_render_chapter_for_site(
          doc_ptr, chapter, ctx->anchor_locations, ctx->chapters_by_source,
          &scratch_plain, &local);
    }
    if (pf->doc_live) {
      md_doc_free(&pf->doc);
      pf->doc_live = false;
    } else if (doc_ptr != nullptr) {
      md_doc_free(&reparsed);
    }

    if (rc == 0) {
      off_t hoff = -1;
      rc = mmdoc_multi_write_chapter_files(ctx->inputs, ctx->toc_html, chapter,
                                           prev, next, &local, &hoff);
      ctx->hash_offsets[k] = hoff;
      chapter_outputs_free_patches(&local);
    }

    pthread_mutex_lock(&ctx->mu);
    if (rc != 0 || ctx->failed) {
      chapter_outputs_free(&local);
      ctx->failed = true;
      pthread_cond_broadcast(&ctx->cv);
      pthread_mutex_unlock(&ctx->mu);
      break;
    }
    size_t s = k % ctx->window;
    ctx->ring[s].out = local;
    ctx->ring[s].chapter_idx = k;
    ctx->ring[s].ready = true;
    pthread_cond_broadcast(&ctx->cv);
    pthread_mutex_unlock(&ctx->mu);
  }

  mmdoc_buf_free(&scratch_plain);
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

static int validate_published_anchors(const MdDoc *toc_doc,
                                      const char *toc_path,
                                      const Array *md_files,
                                      const ParsedFile *parsed,
                                      const size_t *chapter_file_indices,
                                      size_t page_count) {
  size_t total = toc_doc->anchors.used;
  for (size_t k = 0; k < page_count; k++)
    total += parsed_file_anchors(&parsed[chapter_file_indices[k]])->used;

  StrSet seen = {};
  if (str_set_init(&seen, total) != 0)
    return -1;

  int rc = 0;
  for (size_t j = 0; j < toc_doc->anchors.used; j++) {
    const char *anchor = toc_doc->anchors.array[j];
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
    const Array *anchors = parsed_file_anchors(&parsed[fidx]);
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
  return rc;
}

int mmdoc_build(Inputs inputs) {
#ifdef __GLIBC__
  /* Keep glibc arena count bounded and return large per-chapter buffers
   * promptly via mmap/munmap instead of pinning freed slabs per thread. */
  mallopt(M_ARENA_MAX, 8);
  mallopt(M_MMAP_THRESHOLD, 256 * 1024);
#endif
  int result = -1;
  MdDoc toc_doc = {};
  bool toc_doc_live = false;
  Array toc_refs = {};
  Array md_files = {};
  Array img_files = {};
  AnchorLocationArray anchor_locations = {};
  AnchorLocationArray toc_anchor_locations = {};
  AnchorLocationArray chapters_by_source = {};
  ParsedFile *parsed = nullptr;
  size_t *page_indices = nullptr;
  size_t *chapter_file_indices = nullptr;
  off_t *hash_offsets = nullptr;
  MmdocSingleStream single_stream = {};
  MmdocMultiStream multi_stream = {};
  bool single_open = false;
  bool multi_open = false;
  size_t page_count = 0;

  if (md_parse_file(&toc_doc, inputs.toc_path, true) != 0) {
    fprintf(stderr, "Error opening %s: %s\n", inputs.toc_path, strerror(errno));
    goto cleanup;
  }
  toc_doc_live = true;
  if (0 != mmdoc_refs_from_doc(&toc_refs, &toc_doc, inputs.toc_path))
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
    size_t total_input_bytes = 0;
    if (md_files.used > 0) {
      size_t *weights = md_files.used > 1
                            ? malloc(md_files.used * sizeof(*weights))
                            : nullptr;
      for (size_t i = 0; i < md_files.used; i++) {
        struct stat st;
        size_t sz = (stat(md_files.array[i], &st) == 0 && st.st_size > 0)
                        ? (size_t)st.st_size
                        : 0;
        parsed[i].file_size = sz;
        total_input_bytes += sz;
        if (weights != nullptr)
          weights[i] = sz;
      }
      if (weights != nullptr) {
        parse_order = mmdoc_sort_desc_order(weights, md_files.used);
        free(weights);
      }
    }

    /* Above 4 MiB total Markdown input, release ASTs after metadata extraction
     * in Stage A and re-parse per chapter inside the bounded Stage B+C window
     * to keep peak memory O(anchors + W * max_chapter) instead of O(corpus). */
    static constexpr size_t STREAM_AST_THRESHOLD = 4 * 1024 * 1024;
    ParseStageCtx parse_ctx = {
        .md_files = &md_files,
        .parse_order = parse_order,
        .parsed = parsed,
        .next_index = 0,
        .detach_ast = total_input_bytes > STREAM_AST_THRESHOLD,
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
    total_anchors += parsed_file_anchors(&parsed[i])->used;
  init_anchor_location_array(&anchor_locations,
                             total_anchors > 0 ? total_anchors : 64);
  const char *index_anchor = toc_refs.array[0];
  bool found_index_page = false;
  for (size_t i = 0; i < md_files.used; i++) {
    const Array *file_anchors = parsed_file_anchors(&parsed[i]);
    bool is_index_page = false;
    for (size_t j = 0; !found_index_page && j < file_anchors->used; j++) {
      if (strcmp(file_anchors->array[j], index_anchor) == 0) {
        is_index_page = true;
        found_index_page = true;
      }
    }
    if (mmdoc_anchors_add_file(&anchor_locations, md_files.array[i],
                               file_anchors, parsed_file_title(&parsed[i]),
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
    hash_offsets = malloc(page_count * sizeof(*hash_offsets));
    if (chapter_file_indices == nullptr || hash_offsets == nullptr ||
        (md_files.used > 0 && used_file == nullptr)) {
      free(used_file);
      goto cleanup;
    }
    for (size_t k = 0; k < page_count; k++)
      hash_offsets[k] = -1;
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
    if (used_file == nullptr || !used_file[i])
      parsed_file_free(&parsed[i]);
  }
  free(used_file);

  if (validate_output_paths(toc_anchor_locations, page_indices, page_count) !=
          0 ||
      validate_published_anchors(&toc_doc, inputs.toc_path, &md_files, parsed,
                                 chapter_file_indices, page_count) != 0)
    goto cleanup;

  /* Free detached metadata (anchors/titles) now that anchor_locations and
   * validation are complete; only file_size + content_hash remain needed. */
  for (size_t i = 0; i < md_files.used; i++) {
    if (parsed[i].meta_detached) {
      free_array(&parsed[i].anchors);
      free(parsed[i].title);
      parsed[i].title = nullptr;
      parsed[i].meta_detached = false;
    }
  }

  /* Stage B+C (Fused Bounded-Window Streaming Pipeline):
   * Open single/index.html and multi staging streams once (reusing toc_doc),
   * then stream chapters in parallel through a bounded ring of W slots so
   * multi/<chap>/index.{html,md} are written immediately, MdDocs are freed
   * immediately, and single/index.html + llms-full.txt + search_index.tmp
   * commit in strict deterministic TOC order. */
  if (mmdoc_single_stream_open(&single_stream, inputs, &toc_doc,
                               anchor_locations) != 0)
    goto cleanup;
  single_open = true;
  if (mmdoc_multi_stream_open(&multi_stream, inputs, &toc_doc,
                              anchor_locations) != 0)
    goto cleanup;
  multi_open = true;
  md_doc_free(&toc_doc);
  toc_doc_live = false;

  if (page_count > 0) {
    size_t workers = detect_worker_count(page_count);
    if (workers > 8)
      workers = 8;

    if (workers <= 1) {
      MmdocBuf scratch_plain;
      mmdoc_buf_init(&scratch_plain, 65536);
      bool failed = false;
      for (size_t k = 0; !failed && k < page_count; k++) {
        const AnchorLocation *chapter =
            &toc_anchor_locations.array[page_indices[k]];
        const AnchorLocation *prev =
            k > 0 ? &toc_anchor_locations.array[page_indices[k - 1]] : nullptr;
        const AnchorLocation *next =
            k + 1 < page_count
                ? &toc_anchor_locations.array[page_indices[k + 1]]
                : nullptr;
        ParsedFile *pf = &parsed[chapter_file_indices[k]];
        scratch_plain.len = 0;

        ChapterOutputs local = {};
        MdDoc reparsed = {};
        const MdDoc *doc_ptr = nullptr;
        int rc = 0;
        if (pf->doc_live) {
          doc_ptr = &pf->doc;
        } else {
          if (md_parse_file(&reparsed, chapter->file_path, false) != 0 ||
              hash_buffer_xxh64(reparsed.src, reparsed.src_len) !=
                  pf->content_hash) {
            rc = -1;
          } else {
            doc_ptr = &reparsed;
          }
        }
        if (rc == 0) {
          rc = mmdoc_render_chapter_for_site(
              doc_ptr, chapter, &anchor_locations, &chapters_by_source,
              &scratch_plain, &local);
        }
        if (pf->doc_live) {
          md_doc_free(&pf->doc);
          pf->doc_live = false;
        } else if (doc_ptr != nullptr) {
          md_doc_free(&reparsed);
        }
        if (rc != 0 || mmdoc_multi_write_chapter_files(
                           inputs, &multi_stream.toc_html, chapter, prev, next,
                           &local, &hash_offsets[k]) != 0) {
          failed = true;
        } else {
          if (local.warnings.len > 0)
            fwrite(local.warnings.data, 1, local.warnings.len, stderr);
          if (mmdoc_single_stream_write_chapter(&single_stream,
                                                &local.single_html,
                                                local.has_code_block) != 0 ||
              mmdoc_multi_stream_commit_chapter(
                  &multi_stream, chapter, &local.full_md, &local.search_json,
                  local.has_code_block) != 0)
            failed = true;
        }
        chapter_outputs_free(&local);
      }
      mmdoc_buf_free(&scratch_plain);
      if (failed)
        goto cleanup;
    } else {
      size_t window = workers;
      if (window > page_count)
        window = page_count;
      StreamingSlot *ring = calloc(window, sizeof(*ring));
      pthread_t *threads = malloc(workers * sizeof(*threads));
      if (ring == nullptr || threads == nullptr) {
        free(ring);
        free(threads);
        goto cleanup;
      }

      StreamBuildCtx sctx = {
          .inputs = inputs,
          .toc_html = &multi_stream.toc_html,
          .toc_anchor_locations = toc_anchor_locations,
          .page_indices = page_indices,
          .page_count = page_count,
          .chapter_file_indices = chapter_file_indices,
          .parsed = parsed,
          .anchor_locations = &anchor_locations,
          .chapters_by_source = &chapters_by_source,
          .hash_offsets = hash_offsets,
          .ring = ring,
          .window = window,
          .next_claim = 0,
          .commit_next = 0,
          .failed = false,
      };
      pthread_mutex_init(&sctx.mu, nullptr);
      pthread_cond_init(&sctx.cv, nullptr);

      size_t spawned = 0;
      for (size_t t = 0; t < workers; t++) {
        if (pthread_create(&threads[t], nullptr, stream_render_worker, &sctx) ==
            0)
          spawned++;
        else
          break;
      }

      if (spawned == 0) {
        sctx.failed = true;
      } else {
        /* Commit loop: drain chapters 0..page_count-1 in strict TOC order. */
        for (size_t commit_k = 0; commit_k < page_count; commit_k++) {
          size_t s = commit_k % window;
          pthread_mutex_lock(&sctx.mu);
          while (!sctx.failed && !ring[s].ready)
            pthread_cond_wait(&sctx.cv, &sctx.mu);
          if (sctx.failed) {
            pthread_cond_broadcast(&sctx.cv);
            pthread_mutex_unlock(&sctx.mu);
            break;
          }
          ChapterOutputs item = ring[s].out;
          ring[s].out = (ChapterOutputs){};
          ring[s].ready = false;
          sctx.commit_next = commit_k + 1;
          pthread_cond_broadcast(&sctx.cv);
          pthread_mutex_unlock(&sctx.mu);

          const AnchorLocation *chapter =
              &toc_anchor_locations.array[page_indices[commit_k]];
          if (item.warnings.len > 0)
            fwrite(item.warnings.data, 1, item.warnings.len, stderr);
          bool commit_err = mmdoc_single_stream_write_chapter(
                                &single_stream, &item.single_html,
                                item.has_code_block) != 0 ||
                            mmdoc_multi_stream_commit_chapter(
                                &multi_stream, chapter, &item.full_md,
                                &item.search_json, item.has_code_block) != 0;
          chapter_outputs_free(&item);
          if (commit_err) {
            pthread_mutex_lock(&sctx.mu);
            sctx.failed = true;
            pthread_cond_broadcast(&sctx.cv);
            pthread_mutex_unlock(&sctx.mu);
            break;
          }
        }
      }

      for (size_t t = 0; t < spawned; t++)
        pthread_join(threads[t], nullptr);

      for (size_t s = 0; s < window; s++) {
        if (ring[s].ready)
          chapter_outputs_free(&ring[s].out);
      }
      bool stream_failed = sctx.failed;
      pthread_cond_destroy(&sctx.cv);
      pthread_mutex_destroy(&sctx.mu);
      free(threads);
      free(ring);
      if (stream_failed)
        goto cleanup;
    }
  }

  single_open = false;
  multi_open = false;
  int single_rc = mmdoc_single_stream_finish(&single_stream);
  int multi_rc =
      mmdoc_multi_stream_finish(&multi_stream, inputs, toc_anchor_locations,
                                page_indices, page_count, hash_offsets);
  if (single_rc != 0 || multi_rc != 0)
    goto cleanup;

  if (0 != mmdoc_copy_img_files(&img_files, inputs))
    goto cleanup;

  result = 0;

cleanup:
  if (single_open)
    mmdoc_single_stream_abort(&single_stream);
  if (multi_open)
    mmdoc_multi_stream_abort(&multi_stream);
  if (toc_doc_live)
    md_doc_free(&toc_doc);
  free(hash_offsets);
  if (parsed != nullptr) {
    for (size_t i = 0; i < md_files.used; i++)
      parsed_file_free(&parsed[i]);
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
