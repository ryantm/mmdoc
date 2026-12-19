/* SPDX-License-Identifier: CC0-1.0 */
#include "multi.h"
#include "asset.h"
#include "files.h"
#include "html.h"
#include "mkdir_p.h"
#include "render.h"
#include <ctype.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static constexpr char SEARCH_INDEX_PREFIX[] = "search_index.";
static constexpr char SEARCH_INDEX_PLACEHOLDER_HEX[] = "0000000000000000";
static constexpr char SEARCH_INDEX_SUFFIX[] = ".js";

static int write_toc_with_url(FILE *page_file, const MmdocTocHtml *toc,
                              const char *multipage_url) {
  const char *data = toc->html.data != nullptr ? toc->html.data : "";
  size_t len = toc->html.len;
  size_t url_len = strlen(multipage_url);
  size_t pos = 0;
  for (size_t i = 0; i < toc->url_slots_used; i++) {
    size_t slot = toc->url_slots[i];
    if (slot < pos || slot > len)
      return -1;
    if (slot > pos &&
        fwrite(data + pos, 1, slot - pos, page_file) != slot - pos)
      return -1;
    if (url_len > 0 && fwrite(multipage_url, 1, url_len, page_file) != url_len)
      return -1;
    pos = slot;
  }
  if (len > pos && fwrite(data + pos, 1, len - pos, page_file) != len - pos)
    return -1;
  return 0;
}

static int write_page_head_and_nav(FILE *page_file, Inputs inputs,
                                   const AnchorLocation *anchor_location,
                                   const AnchorLocation *prev_anchor_location,
                                   const AnchorLocation *next_anchor_location) {
  if (fputs("<!doctype html>\n"
            "<html lang='en'>\n"
            "  <head>\n"
            "    <base href='",
            page_file) == EOF ||
      fputs(anchor_location->multipage_base_href, page_file) == EOF ||
      fputs("'>\n"
            "    <meta charset='utf-8'>\n"
            "    <meta name='viewport' content='width=device-width, "
            "initial-scale=1.0, viewport-fit=cover'>\n",
            page_file) == EOF ||
      html_theme_init(page_file) != 0 ||
      fputs("    <meta name='description' content='", page_file) == EOF ||
      html_write_escaped(page_file, anchor_location->title) != 0 ||
      fputs("'>\n"
            "    <link rel='icon' href='favicon.svg'>\n"
            "    <link rel='stylesheet' href='",
            page_file) == EOF ||
      fputs(asset_file_name(ASSET_A11Y_DARK_CSS), page_file) == EOF ||
      fputs("'>\n    <link rel='stylesheet' href='", page_file) == EOF ||
      fputs(asset_file_name(ASSET_A11Y_LIGHT_CSS), page_file) == EOF ||
      fputs("'>\n    <link rel='stylesheet' href='", page_file) == EOF ||
      fputs(asset_file_name(ASSET_MMDOC_CSS), page_file) == EOF ||
      fputs("'>\n    <title>", page_file) == EOF ||
      html_write_escaped(page_file, anchor_location->title) != 0 ||
      fputs(" | ", page_file) == EOF ||
      html_write_escaped(page_file, inputs.project_name) != 0 ||
      fputs("</title>\n"
            "  </head>\n"
            "  <body>\n"
            "  <a class='skip-link' href='",
            page_file) == EOF ||
      fputs(anchor_location->multipage_url, page_file) == EOF ||
      fputs("#main-content'>Skip to main content</a>\n"
            "  <input type='checkbox' id='sidebar-checkbox' aria-hidden='true' "
            "tabindex='-1' style='display: none;'>\n"
            "  <div class='body'>\n"
            "    <header class='nav-top-container'>\n"
            "    <nav class='nav-top' aria-label='Documentation controls'>\n"
            "      <button type='button' class='sidebar-toggle' "
            "title='Toggle table of contents' "
            "aria-label='Toggle table of contents' aria-controls='sidebar' "
            "aria-expanded='true'></button>"
            "    <button type='button' class='search-toggle' "
            "title='Open search (/)' "
            "aria-label='Open search' aria-controls='search-panel' "
            "aria-expanded='false'></button>"
            "    <button type='button' class='theme-toggle' "
            "title='Switch to dark theme' "
            "aria-label='Switch to dark theme' "
            "aria-pressed='false'></button>",
            page_file) == EOF)
    return -1;

  if (prev_anchor_location != nullptr) {
    if (fputs("    <a id='chapter-previous-button' class='chapter-previous' "
              "href='",
              page_file) == EOF ||
        fputs(prev_anchor_location->multipage_url, page_file) == EOF ||
        html_write_escaped(page_file, prev_anchor_location->anchor) != 0 ||
        fputs("' title='", page_file) == EOF ||
        html_write_escaped(page_file, prev_anchor_location->title) != 0 ||
        fputs("' aria-label='Previous: ", page_file) == EOF ||
        html_write_escaped(page_file, prev_anchor_location->title) != 0 ||
        fputs("'>&lt;</a>\n", page_file) == EOF)
      return -1;
  } else if (fputs("    <span aria-hidden='true'>&nbsp;</span>", page_file) ==
             EOF) {
    return -1;
  }

  if (next_anchor_location != nullptr) {
    if (fputs("    <a id='chapter-next-button' class='chapter-next' href='",
              page_file) == EOF ||
        fputs(next_anchor_location->multipage_url, page_file) == EOF ||
        html_write_escaped(page_file, next_anchor_location->anchor) != 0 ||
        fputs("' title='", page_file) == EOF ||
        html_write_escaped(page_file, next_anchor_location->title) != 0 ||
        fputs("' aria-label='Next: ", page_file) == EOF ||
        html_write_escaped(page_file, next_anchor_location->title) != 0 ||
        fputs("'>&gt;</a>\n", page_file) == EOF)
      return -1;
  } else if (fputs("   <span aria-hidden='true'>&nbsp;</span>", page_file) ==
             EOF) {
    return -1;
  }

  return fputs("    </nav>\n"
               "    </header>\n"
               "    <nav id='sidebar' class='sidebar' "
               "aria-label='Table of contents'>\n",
               page_file) == EOF
             ? -1
             : 0;
}

static int write_page_after_toc(FILE *page_file) {
  return fputs("    </nav>\n"
               "    <section id='main'>\n"
               "      <div id='search-panel' class='nav-search' role='search' "
               "hidden>\n"
               "        <label class='visually-hidden' for='search'>Search "
               "documentation</label>\n"
               "        <input type='search' id='search' placeholder='Search "
               "documentation (/)' "
               "autocomplete='off' aria-controls='search-results'>\n"
               "        <p id='search-status' class='visually-hidden' "
               "role='status' aria-live='polite'></p>\n"
               "        <div id='search-results'></div>\n"
               "      </div>\n"
               "      <div class='main-scroll'>\n"
               "        <main id='main-content' tabindex='-1'>\n",
               page_file) == EOF
             ? -1
             : 0;
}

static int
write_chapter_pagination(FILE *page_file,
                         const AnchorLocation *prev_anchor_location,
                         const AnchorLocation *next_anchor_location) {
  if (prev_anchor_location == nullptr && next_anchor_location == nullptr)
    return 0;

  if (fputs("\n        <nav class='chapter-pagination' "
            "aria-label='Chapter pagination'>\n",
            page_file) == EOF)
    return -1;

  if (prev_anchor_location != nullptr) {
    if (fputs("          <a class='chapter-pagination-link "
              "chapter-pagination-previous' href='",
              page_file) == EOF ||
        fputs(prev_anchor_location->multipage_url, page_file) == EOF ||
        html_write_escaped(page_file, prev_anchor_location->anchor) != 0 ||
        fputs("'><span class='chapter-pagination-label'>Previous</span>"
              "<span class='chapter-pagination-title'>",
              page_file) == EOF ||
        html_write_escaped(page_file, prev_anchor_location->title) != 0 ||
        fputs("</span></a>\n", page_file) == EOF)
      return -1;
  }

  if (next_anchor_location != nullptr) {
    if (fputs("          <a class='chapter-pagination-link "
              "chapter-pagination-next' href='",
              page_file) == EOF ||
        fputs(next_anchor_location->multipage_url, page_file) == EOF ||
        html_write_escaped(page_file, next_anchor_location->anchor) != 0 ||
        fputs("'><span class='chapter-pagination-label'>Next</span>"
              "<span class='chapter-pagination-title'>",
              page_file) == EOF ||
        html_write_escaped(page_file, next_anchor_location->title) != 0 ||
        fputs("</span></a>\n", page_file) == EOF)
      return -1;
  }

  return fputs("        </nav>\n", page_file) == EOF ? -1 : 0;
}

static int
write_page_footer_with_placeholder(FILE *page_file, bool has_code_block,
                                   const AnchorLocation *prev_anchor_location,
                                   const AnchorLocation *next_anchor_location,
                                   off_t *out_hash_offset) {
  if (write_chapter_pagination(page_file, prev_anchor_location,
                               next_anchor_location) != 0 ||
      fputs("        </main>\n"
            "      </div>\n"
            "    </section>\n",
            page_file) == EOF)
    return -1;

  if (has_code_block) {
    if (fputs("<script defer src='", page_file) == EOF ||
        fputs(asset_file_name(ASSET_HIGHLIGHT_PACK_JS), page_file) == EOF ||
        fputs("'></script>\n", page_file) == EOF)
      return -1;
  }
  if (fputs("<script defer src='", page_file) == EOF ||
      fputs(asset_file_name(ASSET_MMDOC_JS), page_file) == EOF ||
      fputs("'></script>\n<script defer src='", page_file) == EOF ||
      fputs(asset_file_name(ASSET_MMDOC_SEARCH_JS), page_file) == EOF ||
      fputs("' data-search-index='", page_file) == EOF ||
      fputs(SEARCH_INDEX_PREFIX, page_file) == EOF)
    return -1;

  off_t pos = ftello(page_file);
  if (pos < 0)
    return -1;
  *out_hash_offset = pos;

  if (fputs(SEARCH_INDEX_PLACEHOLDER_HEX, page_file) == EOF ||
      fputs(SEARCH_INDEX_SUFFIX, page_file) == EOF ||
      fputs("' data-fuse='", page_file) == EOF ||
      fputs(asset_file_name(ASSET_FUSE_BASIC_MIN_JS), page_file) == EOF ||
      fputs("'></script>\n"
            "  </div>\n"
            "  </body>\n"
            "</html>\n",
            page_file) == EOF)
    return -1;
  return 0;
}

static char *chapter_md_url(const AnchorLocation *chapter) {
  const char *dir = chapter->multipage_url;
  if (strcmp(dir, "./") == 0)
    dir = "";
  char *url = malloc(3 * strlen(dir) + sizeof("index.md"));
  if (url == nullptr)
    return nullptr;
  char *out = url;
  for (const unsigned char *p = (const unsigned char *)dir; *p; p++) {
    if (isalnum(*p) || strchr("-._~/", *p)) {
      *out++ = (char)*p;
    } else if (*p == '%' && isxdigit(p[1]) && isxdigit(p[2])) {
      *out++ = (char)*p;
    } else {
      out += sprintf(out, "%%%02X", *p);
    }
  }
  memcpy(out, "index.md", sizeof("index.md"));
  return url;
}

static int write_markdown_index_entry(FILE *index,
                                      const AnchorLocation *chapter) {
  char *url = chapter_md_url(chapter);
  if (url == nullptr)
    return -1;
  const char *label = *chapter->title ? chapter->title : chapter->anchor + 1;
  bool failed = fputs("- [", index) == EOF;
  for (const unsigned char *p = (const unsigned char *)label; !failed && *p;
       p++) {
    if (*p == '[' || *p == ']' || *p == '\\' || *p == '*' || *p == '_' ||
        *p == '`' || *p == '<' || *p == '>' || *p == '~' || *p == '!') {
      if (fputc('\\', index) == EOF)
        failed = true;
    }
    if (!failed && fputc((int)*p, index) == EOF)
      failed = true;
  }
  if (!failed && fprintf(index, "](%s)\n", url) < 0)
    failed = true;
  free(url);
  return failed ? -1 : 0;
}

static int write_static_assets(const char *out, bool any_code_blocks) {
  static constexpr AssetId always_assets[] = {
      ASSET_FUSE_BASIC_MIN_JS, ASSET_A11Y_DARK_CSS, ASSET_A11Y_LIGHT_CSS,
      ASSET_MMDOC_CSS,         ASSET_MMDOC_JS,      ASSET_MMDOC_SEARCH_JS,
  };
  for (size_t i = 0; i < sizeof(always_assets) / sizeof(always_assets[0]);
       i++) {
    if (asset_write_to_dir(out, always_assets[i]) != 0)
      return -1;
  }
  if (any_code_blocks && asset_write_to_dir(out, ASSET_HIGHLIGHT_PACK_JS) != 0)
    return -1;
  return 0;
}

static int publish_staged_file(const char *temporary, const char *directory,
                               const char *name) {
  char *path = mmdoc_file_path(directory, name);
  if (path == nullptr)
    return -1;
  int res = rename(temporary, path);
  if (res != 0)
    perror(path);
  free(path);
  return res;
}

static int patch_search_hash_file(const char *path, off_t offset,
                                  const char hex16[16]) {
  int fd = open(path, O_WRONLY);
  if (fd < 0)
    return -1;
  size_t done = 0;
  while (done < 16) {
    ssize_t n = pwrite(fd, hex16 + done, 16 - done, offset + (off_t)done);
    if (n <= 0) {
      close(fd);
      return -1;
    }
    done += (size_t)n;
  }
  return close(fd) == 0 ? 0 : -1;
}

int mmdoc_multi_write_chapter_files(Inputs inputs, const MmdocTocHtml *toc_html,
                                    const AnchorLocation *loc,
                                    const AnchorLocation *prev,
                                    const AnchorLocation *next,
                                    const ChapterOutputs *chap,
                                    off_t *out_hash_offset) {
  *out_hash_offset = -1;
  if (loc->multipage_output_directory_path != nullptr &&
      strcmp(loc->multipage_output_directory_path, inputs.out_multi) != 0 &&
      mkdir_p(loc->multipage_output_directory_path) != 0)
    return -1;

  /* 1. Write multi/<chapter>/index.html directly using patch-streaming. */
  FILE *page_file = fopen(loc->multipage_output_file_path, "wb");
  if (page_file == nullptr)
    return -1;
  char io_buf[65536];
  setvbuf(page_file, io_buf, _IOFBF, sizeof(io_buf));

  bool has_code_block = toc_html->has_code_block || chap->has_code_block;
  bool failed =
      write_page_head_and_nav(page_file, inputs, loc, prev, next) != 0 ||
      write_toc_with_url(page_file, toc_html, loc->multipage_url) != 0 ||
      write_page_after_toc(page_file) != 0 ||
      mmdoc_write_patched_html(page_file, &chap->single_html,
                               chap->html_patches,
                               chap->html_patches_used) != 0 ||
      write_page_footer_with_placeholder(page_file, has_code_block, prev, next,
                                         out_hash_offset) != 0;

  if (ferror(page_file))
    failed = true;
  if (fclose(page_file) != 0)
    failed = true;
  if (failed)
    return -1;

  /* 2. Write multi/<chapter>/index.md directly using patch-streaming. */
  char *dest =
      mmdoc_file_path(loc->multipage_output_directory_path, "index.md");
  if (dest == nullptr)
    return -1;
  FILE *md_file = fopen(dest, "wb");
  if (md_file == nullptr) {
    perror(dest);
    free(dest);
    return -1;
  }
  setvbuf(md_file, io_buf, _IOFBF, sizeof(io_buf));
  failed = mmdoc_write_patched_md(md_file, &chap->full_md, chap->md_patches,
                                  chap->md_patches_used) != 0;
  if (ferror(md_file))
    failed = true;
  if (fclose(md_file) != 0)
    failed = true;
  free(dest);
  return failed ? -1 : 0;
}

int mmdoc_multi_stream_open(MmdocMultiStream *ms, Inputs inputs,
                            const MdDoc *toc_doc,
                            AnchorLocationArray anchor_locations) {
  *ms = (MmdocMultiStream){};
  char *out = inputs.out_multi;
  if (mkdir_p(out) != 0) {
    fprintf(stderr, "Error recursively making directory %s\n", out);
    return -1;
  }

  int toc_rc =
      toc_doc != nullptr
          ? mmdoc_render_toc_multipage_from_doc(toc_doc, inputs.toc_path,
                                                anchor_locations, &ms->toc_html)
          : mmdoc_render_toc_multipage(inputs.toc_path, anchor_locations,
                                       &ms->toc_html);
  if (toc_rc != 0)
    return -1;
  ms->any_code_blocks = ms->toc_html.has_code_block;

  ms->staging = mmdoc_file_path(out, ".mmdoc-XXXXXX");
  if (ms->staging == nullptr || mkdtemp(ms->staging) == nullptr) {
    free(ms->staging);
    ms->staging = nullptr;
    mmdoc_multi_stream_abort(ms);
    return -1;
  }

  ms->index_path = mmdoc_file_path(ms->staging, "llms.txt");
  ms->full_path = mmdoc_file_path(ms->staging, "llms-full.txt");
  ms->search_path = mmdoc_file_path(ms->staging, "search_index.tmp");
  if (ms->index_path == nullptr || ms->full_path == nullptr ||
      ms->search_path == nullptr) {
    mmdoc_multi_stream_abort(ms);
    return -1;
  }

  ms->index_file = fopen(ms->index_path, "wb");
  ms->full_file = fopen(ms->full_path, "wb");
  ms->search_file = fopen(ms->search_path, "wb");
  if (ms->index_file == nullptr || ms->full_file == nullptr ||
      ms->search_file == nullptr) {
    mmdoc_multi_stream_abort(ms);
    return -1;
  }

  ms->full_io_buf = malloc(65536);
  if (ms->full_io_buf != nullptr)
    setvbuf(ms->full_file, ms->full_io_buf, _IOFBF, 65536);
  ms->search_io_buf = malloc(65536);
  if (ms->search_io_buf != nullptr)
    setvbuf(ms->search_file, ms->search_io_buf, _IOFBF, 65536);

  if (fprintf(ms->index_file,
              "# %s\n\n[Full manual](llms-full.txt)\n\n## Chapters\n\n",
              inputs.project_name) < 0) {
    mmdoc_multi_stream_abort(ms);
    return -1;
  }

  const char *prefix = "window.mmdocSearchCorpus = [";
  size_t prefix_len = strlen(prefix);
  asset_hash_state_init(&ms->search_hash);
  asset_hash_state_feed(&ms->search_hash, (const unsigned char *)prefix,
                        prefix_len);
  if (fwrite(prefix, 1, prefix_len, ms->search_file) != prefix_len) {
    mmdoc_multi_stream_abort(ms);
    return -1;
  }
  return 0;
}

int mmdoc_multi_stream_commit_chapter(MmdocMultiStream *ms,
                                      const AnchorLocation *chapter,
                                      const MmdocBuf *full_md,
                                      const MmdocBuf *search_json,
                                      bool has_code_block) {
  if (ms->failed)
    return -1;
  size_t idx = ms->chapters_committed;
  if (write_markdown_index_entry(ms->index_file, chapter) != 0 ||
      (idx > 0 && fputc('\n', ms->full_file) == EOF) ||
      (full_md->len > 0 &&
       fwrite(full_md->data, 1, full_md->len, ms->full_file) != full_md->len)) {
    ms->failed = true;
    return -1;
  }

  if (idx > 0) {
    asset_hash_state_feed(&ms->search_hash, (const unsigned char *)"\n,", 2);
    if (fwrite("\n,", 1, 2, ms->search_file) != 2) {
      ms->failed = true;
      return -1;
    }
  }
  if (search_json->len > 0) {
    asset_hash_state_feed(&ms->search_hash,
                          (const unsigned char *)search_json->data,
                          search_json->len);
    if (fwrite(search_json->data, 1, search_json->len, ms->search_file) !=
        search_json->len) {
      ms->failed = true;
      return -1;
    }
  }

  ms->any_code_blocks = ms->any_code_blocks || has_code_block;
  ms->chapters_committed++;
  return 0;
}

int mmdoc_multi_stream_finish(MmdocMultiStream *ms, Inputs inputs,
                              AnchorLocationArray toc_anchor_locations,
                              const size_t *page_indices, size_t page_count,
                              const off_t *hash_offsets) {
  bool failed = ms->failed;

  const char *suffix = page_count > 0 ? "\n]" : "]";
  size_t suffix_len = strlen(suffix);
  asset_hash_state_feed(&ms->search_hash, (const unsigned char *)suffix,
                        suffix_len);
  if (!failed && fwrite(suffix, 1, suffix_len, ms->search_file) != suffix_len)
    failed = true;

  if (ms->search_file != nullptr && fclose(ms->search_file) != 0)
    failed = true;
  ms->search_file = nullptr;
  if (ms->full_file != nullptr && fclose(ms->full_file) != 0)
    failed = true;
  ms->full_file = nullptr;
  if (ms->index_file != nullptr && fclose(ms->index_file) != 0)
    failed = true;
  ms->index_file = nullptr;

  uint64_t final_hash = asset_hash_state_final(&ms->search_hash);
  char hex16[17];
  snprintf(hex16, sizeof(hex16), "%016" PRIx64, final_hash);
  char search_index_name[ASSET_FILE_NAME_SIZE];
  asset_format_hashed_name("search_index", "js", final_hash, search_index_name,
                           sizeof(search_index_name));

  /* 1. Publish search_index.<hash>.js and static assets. */
  if (!failed && publish_staged_file(ms->search_path, inputs.out_multi,
                                     search_index_name) != 0)
    failed = true;
  if (!failed &&
      write_static_assets(inputs.out_multi, ms->any_code_blocks) != 0)
    failed = true;

  /* 2. Patch the exact 16-byte hash slot in every multi/<chap>/index.html. */
  for (size_t k = 0; !failed && k < page_count; k++) {
    const AnchorLocation *loc = &toc_anchor_locations.array[page_indices[k]];
    if (hash_offsets[k] < 0 ||
        patch_search_hash_file(loc->multipage_output_file_path, hash_offsets[k],
                               hex16) != 0)
      failed = true;
  }

  /* 3. Publish llms-full.txt and llms.txt LAST (atomic publishing guarantee).
   */
  if (!failed && publish_staged_file(ms->full_path, inputs.out_multi,
                                     "llms-full.txt") != 0)
    failed = true;
  if (!failed &&
      publish_staged_file(ms->index_path, inputs.out_multi, "llms.txt") != 0)
    failed = true;

  mmdoc_multi_stream_abort(ms);
  return failed ? -1 : 0;
}

void mmdoc_multi_stream_abort(MmdocMultiStream *ms) {
  if (ms->search_file != nullptr)
    fclose(ms->search_file);
  if (ms->full_file != nullptr)
    fclose(ms->full_file);
  if (ms->index_file != nullptr)
    fclose(ms->index_file);
  if (ms->search_path != nullptr)
    unlink(ms->search_path);
  if (ms->full_path != nullptr)
    unlink(ms->full_path);
  if (ms->index_path != nullptr)
    unlink(ms->index_path);
  if (ms->staging != nullptr)
    rmdir(ms->staging);
  free(ms->search_path);
  free(ms->full_path);
  free(ms->index_path);
  free(ms->staging);
  free(ms->full_io_buf);
  free(ms->search_io_buf);
  mmdoc_toc_html_free(&ms->toc_html);
  *ms = (MmdocMultiStream){};
}
