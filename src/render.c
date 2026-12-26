/* SPDX-License-Identifier: CC0-1.0 */
#include "render.h"
#include "fast_scan.h"
#include "highlight.h"
#include "html.h"
#include "math.h"
#include "md.h"
#include "types.h"
#include <ctype.h>
#include <stdckdint.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Growable byte buffer ---- */

void mmdoc_buf_init(MmdocBuf *buf, size_t initial_cap) {
  buf->len = 0;
  buf->cap = 0;
  buf->data = nullptr;
  if (initial_cap > 0) {
    buf->data = malloc(initial_cap);
    if (buf->data != nullptr) {
      buf->cap = initial_cap;
      buf->data[0] = '\0';
    }
  }
}

void mmdoc_buf_free(MmdocBuf *buf) {
  free(buf->data);
  buf->data = nullptr;
  buf->len = 0;
  buf->cap = 0;
}

int mmdoc_buf_reserve(MmdocBuf *buf, size_t extra) {
  size_t needed = 0;
  if (ckd_add(&needed, buf->len, extra) || ckd_add(&needed, needed, 1))
    return -1;
  if (needed <= buf->cap)
    return 0;
  size_t new_cap = buf->cap == 0 ? 256 : buf->cap;
  while (new_cap < needed) {
    if (ckd_mul(&new_cap, new_cap, 2)) {
      new_cap = needed;
      break;
    }
  }
  char *next = realloc(buf->data, new_cap);
  if (next == nullptr)
    return -1;
  buf->data = next;
  buf->cap = new_cap;
  return 0;
}

static inline int buf_append(MmdocBuf *buf, const char *data, size_t len) {
  if (__builtin_expect(buf->len + len >= buf->cap, 0)) {
    if (mmdoc_buf_reserve(buf, len) != 0)
      return -1;
  }
  if (len > 0)
    memcpy(buf->data + buf->len, data, len);
  buf->len += len;
  buf->data[buf->len] = '\0';
  return 0;
}

static inline int buf_append_str(MmdocBuf *buf, const char *str) {
  return buf_append(buf, str, strlen(str));
}

static inline int buf_append_char(MmdocBuf *buf, char c) {
  if (__builtin_expect(buf->len + 1 >= buf->cap, 0)) {
    if (mmdoc_buf_reserve(buf, 1) != 0)
      return -1;
  }
  buf->data[buf->len++] = c;
  buf->data[buf->len] = '\0';
  return 0;
}

void chapter_outputs_free_patches(ChapterOutputs *out) {
  free(out->html_patches);
  out->html_patches = nullptr;
  out->html_patches_used = 0;
  for (size_t i = 0; i < out->md_patches_used; i++)
    free(out->md_patches[i].chap_str);
  free(out->md_patches);
  out->md_patches = nullptr;
  out->md_patches_used = 0;
}

void chapter_outputs_free(ChapterOutputs *out) {
  chapter_outputs_free_patches(out);
  mmdoc_buf_free(&out->single_html);
  mmdoc_buf_free(&out->full_md);
  mmdoc_buf_free(&out->search_json);
  mmdoc_buf_free(&out->warnings);
}

static int write_staged_flush(FILE *f, char *stage, size_t *used) {
  if (*used > 0) {
    if (fwrite(stage, 1, *used, f) != *used)
      return -1;
    *used = 0;
  }
  return 0;
}

static int write_staged(FILE *f, char *stage, size_t stage_cap, size_t *used,
                        const char *data, size_t len) {
  if (len == 0)
    return 0;
  if (len <= stage_cap - *used) {
    memcpy(stage + *used, data, len);
    *used += len;
    return 0;
  }
  if (write_staged_flush(f, stage, used) != 0)
    return -1;
  if (len >= stage_cap)
    return fwrite(data, 1, len, f) == len ? 0 : -1;
  memcpy(stage, data, len);
  *used = len;
  return 0;
}

#ifndef MMDOC_PATCH_STAGE_BYTES
#define MMDOC_PATCH_STAGE_BYTES 16384
#endif

int mmdoc_write_patched_html(FILE *f, const MmdocBuf *single_html,
                             const MmdocHtmlPatch *patches,
                             size_t patch_count) {
  const char *data = single_html->data != nullptr ? single_html->data : "";
  size_t len = single_html->len;
  if (patch_count == 0)
    return len == 0 || fwrite(data, 1, len, f) == len ? 0 : -1;
  char stage[MMDOC_PATCH_STAGE_BYTES];
  size_t used = 0;
  size_t pos = 0;
  for (size_t i = 0; i < patch_count; i++) {
    const MmdocHtmlPatch *pt = &patches[i];
    if (pt->offset < pos || pt->offset > len)
      return -1;
    if (write_staged(f, stage, sizeof(stage), &used, data + pos,
                     pt->offset - pos) != 0)
      return -1;
    if (write_staged(f, stage, sizeof(stage), &used, pt->prefix,
                     pt->prefix_len) != 0)
      return -1;
    pos = pt->offset;
  }
  if (write_staged(f, stage, sizeof(stage), &used, data + pos, len - pos) != 0)
    return -1;
  return write_staged_flush(f, stage, &used);
}

int mmdoc_write_patched_md(FILE *f, const MmdocBuf *full_md,
                           const MmdocMdPatch *patches, size_t patch_count) {
  const char *data = full_md->data != nullptr ? full_md->data : "";
  size_t len = full_md->len;
  if (patch_count == 0)
    return len == 0 || fwrite(data, 1, len, f) == len ? 0 : -1;
  char stage[MMDOC_PATCH_STAGE_BYTES];
  size_t used = 0;
  size_t pos = 0;
  for (size_t i = 0; i < patch_count; i++) {
    const MmdocMdPatch *pt = &patches[i];
    if (pt->offset < pos || pt->offset > len || pt->full_len > len - pt->offset)
      return -1;
    if (write_staged(f, stage, sizeof(stage), &used, data + pos,
                     pt->offset - pos) != 0)
      return -1;
    if (write_staged(f, stage, sizeof(stage), &used, pt->chap_str,
                     pt->chap_len) != 0)
      return -1;
    pos = pt->offset + pt->full_len;
  }
  if (write_staged(f, stage, sizeof(stage), &used, data + pos, len - pos) != 0)
    return -1;
  return write_staged_flush(f, stage, &used);
}

/* ---- Alive2-verified SWAR HTML & URL escaping ---- */

static int buf_append_html_escaped(MmdocBuf *out, const char *s, size_t len,
                                   bool esc_sq) {
  size_t i = 0;
  while (i < len) {
    size_t clean = mmdoc_scan_html_clean(s + i, len - i, esc_sq);
    if (clean > 0 && buf_append(out, s + i, clean) != 0)
      return -1;
    i += clean;
    if (i >= len)
      break;
    switch (s[i]) {
    case '&':
      if (buf_append(out, "&amp;", 5) != 0)
        return -1;
      break;
    case '<':
      if (buf_append(out, "&lt;", 4) != 0)
        return -1;
      break;
    case '>':
      if (buf_append(out, "&gt;", 4) != 0)
        return -1;
      break;
    case '"':
      if (buf_append(out, "&quot;", 6) != 0)
        return -1;
      break;
    case '\'':
      if (buf_append(out, "&#39;", 5) != 0)
        return -1;
      break;
    default:
      break;
    }
    i++;
  }
  return 0;
}

static constexpr unsigned char href_safe_lut[256] = {
    ['!'] = 1, ['#'] = 1, ['$'] = 1, ['%'] = 1, ['&'] = 2, ['\''] = 1,
    ['('] = 1, [')'] = 1, ['*'] = 1, ['+'] = 1, [','] = 1, ['-'] = 1,
    ['.'] = 1, ['/'] = 1, ['0'] = 1, ['1'] = 1, ['2'] = 1, ['3'] = 1,
    ['4'] = 1, ['5'] = 1, ['6'] = 1, ['7'] = 1, ['8'] = 1, ['9'] = 1,
    [':'] = 1, [';'] = 1, ['='] = 1, ['?'] = 1, ['@'] = 1, ['A'] = 1,
    ['B'] = 1, ['C'] = 1, ['D'] = 1, ['E'] = 1, ['F'] = 1, ['G'] = 1,
    ['H'] = 1, ['I'] = 1, ['J'] = 1, ['K'] = 1, ['L'] = 1, ['M'] = 1,
    ['N'] = 1, ['O'] = 1, ['P'] = 1, ['Q'] = 1, ['R'] = 1, ['S'] = 1,
    ['T'] = 1, ['U'] = 1, ['V'] = 1, ['W'] = 1, ['X'] = 1, ['Y'] = 1,
    ['Z'] = 1, ['_'] = 1, ['a'] = 1, ['b'] = 1, ['c'] = 1, ['d'] = 1,
    ['e'] = 1, ['f'] = 1, ['g'] = 1, ['h'] = 1, ['i'] = 1, ['j'] = 1,
    ['k'] = 1, ['l'] = 1, ['m'] = 1, ['n'] = 1, ['o'] = 1, ['p'] = 1,
    ['q'] = 1, ['r'] = 1, ['s'] = 1, ['t'] = 1, ['u'] = 1, ['v'] = 1,
    ['w'] = 1, ['x'] = 1, ['y'] = 1, ['z'] = 1, ['~'] = 1,
};

static int buf_append_href(MmdocBuf *out, const char *s, size_t len) {
  static constexpr char hex[] = "0123456789ABCDEF";
  size_t run = 0;
  for (size_t i = 0; i < len; i++) {
    unsigned char c = (unsigned char)s[i];
    unsigned char k = href_safe_lut[c];
    if (__builtin_expect(k != 1, 0)) {
      if (i > run && buf_append(out, s + run, i - run) != 0)
        return -1;
      if (k == 2) {
        if (buf_append(out, "&amp;", 5) != 0)
          return -1;
      } else {
        char pct[3] = {'%', hex[c >> 4], hex[c & 0x0F]};
        if (buf_append(out, pct, 3) != 0)
          return -1;
      }
      run = i + 1;
    }
  }
  if (len > run && buf_append(out, s + run, len - run) != 0)
    return -1;
  return 0;
}

/* ---- Search JSON serializer ---- */

static constexpr unsigned char json_escape_class[256] = {
    1, 1, 1, 1, 1, 1, 1, 1, 'b', 't', 'n', 1, 'f', 'r', 1, 1,   1,    1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1,   1,   1,   1, 1,   0,   0, '"', 0,    0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0,   0,   0,   0, 0,   0,   0, 0,   0,    0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0,   0,   0,   0, 0,   0,   0, 0,   0,    0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0,   0,   0,   0, 0,   0,   0, 0,   '\\',
};

static int append_json_string(MmdocBuf *out, const char *str, size_t len) {
  static constexpr char hex[] = "0123456789abcdef";
  if (mmdoc_buf_reserve(out, len + 2) != 0)
    return -1;
  out->data[out->len++] = '"';
  size_t i = 0;
  while (i < len) {
    size_t clean = mmdoc_scan_json_clean(str + i, len - i);
    if (clean > 0 && buf_append(out, str + i, clean) != 0)
      return -1;
    i += clean;
    if (i >= len)
      break;
    unsigned char c = (unsigned char)str[i];
    unsigned char esc_code = json_escape_class[c];
    if (esc_code == 1) {
      char u[6] = {'\\', 'u', '0', '0', hex[c >> 4], hex[c & 0x0f]};
      if (buf_append(out, u, 6) != 0)
        return -1;
    } else {
      char pair[2] = {'\\', (char)esc_code};
      if (buf_append(out, pair, 2) != 0)
        return -1;
    }
    i++;
  }
  return buf_append_char(out, '"');
}

static int append_search_json(MmdocBuf *out, const char *url, const char *title,
                              const char *text, size_t text_len) {
  size_t url_len = strlen(url);
  size_t title_len = strlen(title);
  if (mmdoc_buf_reserve(out, url_len + title_len + text_len + (text_len >> 4) +
                                 64) != 0)
    return -1;
  if (buf_append(out, "{ \"url\": ", 9) != 0 ||
      append_json_string(out, url, url_len) != 0 ||
      buf_append(out, ", \"title\": ", 11) != 0 ||
      append_json_string(out, title, title_len) != 0 ||
      buf_append(out, ", \"text\": ", 10) != 0 ||
      append_json_string(out, text, text_len) != 0 ||
      buf_append(out, " }", 2) != 0)
    return -1;
  return 0;
}

/* ---- Fused Single-Pass HTML + Dual-Prefix Patch + Plaintext Renderer ---- */

typedef struct {
  char name[32];
  size_t len;
} RawHtmlTag;

typedef struct {
  const MdDoc *doc;
  MmdocBuf *html;
  MmdocBuf *plain;
  MmdocBuf *warnings;
  const char *input_file_path;
  const AnchorLocation *chapter;
  AnchorLocationArray *anchors;
  const char *fixed_multi_prefix; /* non-NULL in standalone MULTIPAGE render */
  const char *heading_prefix;     /* heading/admonition anchor prefix */
  int dual_mode;
  int print_warnings_stderr;
  int balance_raw_html;
  int toc_mode;
  int last_heading_level;
  int record_current_page_slots;
  int in_anchor;
  MmdocHtmlPatch *patches;
  size_t patches_used;
  size_t patches_cap;
  size_t patches_extra_bytes;
  size_t *url_slots;
  size_t url_slots_used;
  size_t url_slots_cap;
  RawHtmlTag *raw_tags;
  size_t raw_tags_used;
  size_t raw_tags_cap;
  size_t raw_scope_base;
  int failed;
} HtmlWriter;

static void html_writer_free_scratch(HtmlWriter *w) {
  free(w->patches);
  free(w->raw_tags);
  w->patches = nullptr;
  w->raw_tags = nullptr;
  w->patches_used = w->patches_cap = 0;
  w->raw_tags_used = w->raw_tags_cap = 0;
}

static void html_push_patch(HtmlWriter *w, size_t offset, const char *prefix) {
  if (!w->dual_mode || prefix == nullptr || prefix[0] == '\0')
    return;
  if (w->patches_used == w->patches_cap) {
    size_t nc = w->patches_cap == 0 ? 32 : w->patches_cap * 2;
    MmdocHtmlPatch *tmp = realloc(w->patches, nc * sizeof(*tmp));
    if (tmp == nullptr) {
      w->failed = 1;
      return;
    }
    w->patches = tmp;
    w->patches_cap = nc;
  }
  size_t len = strlen(prefix);
  w->patches[w->patches_used++] = (MmdocHtmlPatch){offset, prefix, len};
  w->patches_extra_bytes += len;
}

static void html_push_url_slot(HtmlWriter *w, size_t offset) {
  if (!w->record_current_page_slots)
    return;
  if (w->url_slots_used == w->url_slots_cap) {
    size_t nc = w->url_slots_cap == 0 ? 16 : w->url_slots_cap * 2;
    size_t *tmp = realloc(w->url_slots, nc * sizeof(*tmp));
    if (tmp == nullptr) {
      w->failed = 1;
      return;
    }
    w->url_slots = tmp;
    w->url_slots_cap = nc;
  }
  w->url_slots[w->url_slots_used++] = offset;
}

static bool html_tag_is_void(const char *name, size_t len) {
  static const char *const void_tags[] = {
      "area",  "base", "br",   "col",   "embed",  "hr",    "img",
      "input", "link", "meta", "param", "source", "track", "wbr",
  };
  for (size_t i = 0; i < sizeof(void_tags) / sizeof(void_tags[0]); i++) {
    if (strlen(void_tags[i]) == len && memcmp(void_tags[i], name, len) == 0)
      return true;
  }
  return false;
}

static bool html_tag_breaks_envelope(const char *name, size_t len) {
  static const char *const envelope_tags[] = {
      "html", "head", "body", "main", "title", "base", "meta", "link",
  };
  for (size_t i = 0; i < sizeof(envelope_tags) / sizeof(envelope_tags[0]);
       i++) {
    if (strlen(envelope_tags[i]) == len &&
        memcmp(envelope_tags[i], name, len) == 0)
      return true;
  }
  return false;
}

static void html_push_raw_tag(HtmlWriter *w, const char *name, size_t len) {
  if (len == 0 || len >= sizeof(w->raw_tags[0].name))
    return;
  if (w->raw_tags_used == w->raw_tags_cap) {
    size_t nc = w->raw_tags_cap == 0 ? 16 : w->raw_tags_cap * 2;
    RawHtmlTag *tmp = realloc(w->raw_tags, nc * sizeof(*tmp));
    if (tmp == nullptr) {
      w->failed = 1;
      return;
    }
    w->raw_tags = tmp;
    w->raw_tags_cap = nc;
  }
  memcpy(w->raw_tags[w->raw_tags_used].name, name, len);
  w->raw_tags[w->raw_tags_used].name[len] = '\0';
  w->raw_tags[w->raw_tags_used].len = len;
  w->raw_tags_used++;
}

static void html_close_raw_tags_slow(HtmlWriter *w, size_t target_depth) {
  while (!w->failed && w->raw_tags_used > target_depth) {
    const RawHtmlTag *t = &w->raw_tags[--w->raw_tags_used];
    if (buf_append(w->html, "</", 2) != 0 ||
        buf_append(w->html, t->name, t->len) != 0 ||
        buf_append_char(w->html, '>') != 0) {
      w->failed = 1;
      return;
    }
  }
}

static inline void html_close_raw_tags_to(HtmlWriter *w, size_t target_depth) {
  if (__builtin_expect(w->raw_tags_used > target_depth && w->balance_raw_html,
                       0))
    html_close_raw_tags_slow(w, target_depth);
}

static bool html_raw_tag_has_id_attr(const char *attrs, size_t len) {
  size_t i = 0;
  while (i < len) {
    while (i < len && (isspace((unsigned char)attrs[i]) || attrs[i] == '/'))
      i++;
    if (i >= len)
      break;
    size_t ns = i;
    while (i < len && !isspace((unsigned char)attrs[i]) && attrs[i] != '=' &&
           attrs[i] != '/' && attrs[i] != '>')
      i++;
    size_t nlen = i - ns;
    while (i < len && isspace((unsigned char)attrs[i]))
      i++;
    bool is_id = (nlen == 2 && (attrs[ns] == 'i' || attrs[ns] == 'I') &&
                  (attrs[ns + 1] == 'd' || attrs[ns + 1] == 'D'));
    if (i < len && attrs[i] == '=') {
      if (is_id)
        return true;
      i++;
      while (i < len && isspace((unsigned char)attrs[i]))
        i++;
      if (i < len && (attrs[i] == '"' || attrs[i] == '\'')) {
        char q = attrs[i++];
        while (i < len && attrs[i] != q)
          i++;
        if (i < len)
          i++;
      } else {
        while (i < len && !isspace((unsigned char)attrs[i]) && attrs[i] != '>')
          i++;
      }
    } else if (is_id) {
      return true;
    }
  }
  return false;
}

static void html_emit_raw_balanced(HtmlWriter *w, const char *p, size_t len,
                                   size_t scope_base) {
  if (!w->balance_raw_html) {
    if (buf_append(w->html, p, len) != 0)
      w->failed = 1;
    return;
  }
  size_t i = 0;
  while (i < len && !w->failed) {
    if (p[i] != '<') {
      size_t run = i;
      while (i < len && p[i] != '<')
        i++;
      if (buf_append(w->html, p + run, i - run) != 0)
        w->failed = 1;
      continue;
    }
    /* HTML comment <!-- ... --> */
    if (i + 4 <= len && memcmp(p + i, "<!--", 4) == 0) {
      size_t j = i + 4;
      size_t end_pos = 0;
      while (j + 2 < len) {
        if (p[j] == '-' && p[j + 1] == '-' && p[j + 2] == '>') {
          end_pos = j + 3;
          break;
        }
        j++;
      }
      if (end_pos > 0) {
        if (buf_append(w->html, p + i, end_pos - i) != 0)
          w->failed = 1;
        i = end_pos;
      } else {
        if (buf_append_html_escaped(w->html, p + i, 1, 0) != 0)
          w->failed = 1;
        i++;
      }
      continue;
    }
    /* Declarations / PI / CDATA inside body: escape '<' */
    if (i + 1 < len && (p[i + 1] == '!' || p[i + 1] == '?')) {
      if (buf_append_html_escaped(w->html, "<", 1, 0) != 0)
        w->failed = 1;
      i++;
      continue;
    }
    /* Closing tag </name ...> */
    if (i + 2 < len && p[i + 1] == '/' && isalpha((unsigned char)p[i + 2])) {
      size_t ns = i + 2;
      size_t ne = ns;
      char lname[32];
      size_t llen = 0;
      while (ne < len && (isalnum((unsigned char)p[ne]) || p[ne] == '-')) {
        if (llen + 1 < sizeof(lname))
          lname[llen++] = (char)tolower((unsigned char)p[ne]);
        ne++;
      }
      lname[llen] = '\0';
      size_t j = ne;
      while (j < len && isspace((unsigned char)p[j]))
        j++;
      if (j < len && p[j] == '>') {
        size_t tag_end = j + 1;
        /* Search open raw tags down to scope_base */
        size_t match = w->raw_tags_used;
        for (size_t k = w->raw_tags_used; k > scope_base; k--) {
          if (w->raw_tags[k - 1].len == llen &&
              memcmp(w->raw_tags[k - 1].name, lname, llen) == 0) {
            match = k - 1;
            break;
          }
        }
        if (match < w->raw_tags_used) {
          html_close_raw_tags_to(w, match + 1);
          w->raw_tags_used = match;
          if (!w->failed && buf_append(w->html, p + i, tag_end - i) != 0)
            w->failed = 1;
        } else {
          /* Unmatched closing tag: escape to prevent envelope breakout */
          if (buf_append_html_escaped(w->html, p + i, tag_end - i, 0) != 0)
            w->failed = 1;
        }
        i = tag_end;
        continue;
      }
      if (buf_append_html_escaped(w->html, "<", 1, 0) != 0)
        w->failed = 1;
      i++;
      continue;
    }
    /* Opening tag <name ...> */
    if (i + 1 < len && isalpha((unsigned char)p[i + 1])) {
      size_t ns = i + 1;
      size_t ne = ns;
      char lname[32];
      size_t llen = 0;
      while (ne < len && (isalnum((unsigned char)p[ne]) || p[ne] == '-')) {
        if (llen + 1 < sizeof(lname))
          lname[llen++] = (char)tolower((unsigned char)p[ne]);
        ne++;
      }
      lname[llen] = '\0';
      bool valid_delim = ne < len && (isspace((unsigned char)p[ne]) ||
                                      p[ne] == '>' || p[ne] == '/');
      /* Find closing '>' respecting quoted attribute values */
      size_t j = ne;
      char quote = 0;
      while (valid_delim && j < len) {
        if (quote != 0) {
          if (p[j] == quote)
            quote = 0;
        } else if (p[j] == '"' || p[j] == '\'') {
          quote = p[j];
        } else if (p[j] == '>') {
          break;
        }
        j++;
      }
      if (valid_delim && j < len && p[j] == '>') {
        size_t tag_end = j + 1;
        bool self_closing = (j > ne && p[j - 1] == '/');
        bool is_nested_a = false;
        if (llen == 1 && lname[0] == 'a') {
          if (w->in_anchor) {
            is_nested_a = true;
          } else {
            for (size_t k = 0; k < w->raw_tags_used; k++) {
              if (w->raw_tags[k].len == 1 && w->raw_tags[k].name[0] == 'a') {
                is_nested_a = true;
                break;
              }
            }
          }
        }
        if (html_tag_breaks_envelope(lname, llen) || is_nested_a ||
            html_raw_tag_has_id_attr(p + ne, j - ne)) {
          if (buf_append_html_escaped(w->html, p + i, tag_end - i, 0) != 0)
            w->failed = 1;
        } else {
          if (buf_append(w->html, p + i, tag_end - i) != 0)
            w->failed = 1;
          if (!w->failed && !self_closing && !html_tag_is_void(lname, llen))
            html_push_raw_tag(w, lname, llen);
        }
        i = tag_end;
        continue;
      }
    }
    if (buf_append_html_escaped(w->html, "<", 1, 0) != 0)
      w->failed = 1;
    i++;
  }
}

static bool html_inline_has_anchor_tag(const char *p, size_t len) {
  for (size_t i = 0; i + 2 < len; i++) {
    if (p[i] != '<')
      continue;
    size_t k = i + 1;
    if (p[k] == '/')
      k++;
    if (k < len && (p[k] == 'a' || p[k] == 'A')) {
      size_t next = k + 1;
      if (next >= len || isspace((unsigned char)p[next]) || p[next] == '>' ||
          p[next] == '/')
        return true;
    }
  }
  return false;
}

static bool subtree_has_link(const MdDoc *doc, uint32_t root_id) {
  uint32_t stack_buf[64];
  uint32_t *stack = stack_buf;
  size_t sp = 0;
  size_t cap = sizeof(stack_buf) / sizeof(stack_buf[0]);
  bool found = false;

  if (doc->nodes[root_id].first_child != 0)
    stack[sp++] = doc->nodes[root_id].first_child;

  while (sp > 0) {
    uint32_t c = stack[--sp];
    const MdNode *n = &doc->nodes[c];
    if (n->type == MD_LINK ||
        (n->type == MD_HTML_INLINE &&
         html_inline_has_anchor_tag(md_text_ptr(doc, n), n->text_len))) {
      found = true;
      break;
    }
    uint32_t to_push[2] = {n->next_sibling, n->first_child};
    for (int t = 0; t < 2; t++) {
      if (to_push[t] == 0)
        continue;
      if (sp == cap) {
        size_t nc = cap * 2;
        uint32_t *ns = (stack == stack_buf)
                           ? malloc(nc * sizeof(*stack))
                           : realloc(stack, nc * sizeof(*stack));
        if (ns == nullptr) {
          found = true; /* fail safe: avoid nested <a> */
          break;
        }
        if (stack == stack_buf)
          memcpy(ns, stack_buf, sp * sizeof(*stack));
        stack = ns;
        cap = nc;
      }
      stack[sp++] = to_push[t];
    }
    if (found)
      break;
  }

  if (stack != stack_buf)
    free(stack);
  return found;
}

static void render_alt_text(const MdDoc *doc, uint32_t root_id, MmdocBuf *out,
                            int *failed) {
  uint32_t stack_buf[64];
  uint32_t *stack = stack_buf;
  size_t sp = 0;
  size_t cap = sizeof(stack_buf) / sizeof(stack_buf[0]);

  if (doc->nodes[root_id].first_child != 0)
    stack[sp++] = doc->nodes[root_id].first_child;

  while (sp > 0 && !*failed) {
    uint32_t c = stack[--sp];
    const MdNode *n = &doc->nodes[c];
    if (n->next_sibling != 0) {
      if (sp == cap) {
        size_t nc = cap * 2;
        uint32_t *ns = (stack == stack_buf)
                           ? malloc(nc * sizeof(*stack))
                           : realloc(stack, nc * sizeof(*stack));
        if (ns == nullptr) {
          *failed = 1;
          break;
        }
        if (stack == stack_buf)
          memcpy(ns, stack_buf, sp * sizeof(*stack));
        stack = ns;
        cap = nc;
      }
      stack[sp++] = n->next_sibling;
    }
    if (n->type == MD_TEXT || n->type == MD_CODE || n->type == MD_MATH_INLINE) {
      if (buf_append_html_escaped(out, md_text_ptr(doc, n), n->text_len, 0) !=
          0)
        *failed = 1;
    } else if (n->type == MD_SOFTBREAK || n->type == MD_LINEBREAK) {
      if (buf_append_char(out, '\n') != 0)
        *failed = 1;
    } else if (n->first_child != 0) {
      if (sp == cap) {
        size_t nc = cap * 2;
        uint32_t *ns = (stack == stack_buf)
                           ? malloc(nc * sizeof(*stack))
                           : realloc(stack, nc * sizeof(*stack));
        if (ns == nullptr) {
          *failed = 1;
          break;
        }
        if (stack == stack_buf)
          memcpy(ns, stack_buf, sp * sizeof(*stack));
        stack = ns;
        cap = nc;
      }
      stack[sp++] = n->first_child;
    }
  }
  if (stack != stack_buf)
    free(stack);
}

typedef struct {
  uint32_t id;
  uint8_t exiting;
  uint8_t saved_in_anchor;
  size_t raw_scope_base;
  size_t link_text_start;
} InlineFrame;

static bool ci_equals_lit(const char *s, size_t len, const char *lit) {
  size_t ll = strlen(lit);
  if (len != ll)
    return false;
  for (size_t i = 0; i < len; i++) {
    if (tolower((unsigned char)s[i]) != (unsigned char)lit[i])
      return false;
  }
  return true;
}

static bool text_is_bare_http_url(const char *s, size_t len) {
  if (len < 8)
    return false;
  bool http = (ci_equals_lit(s, 7, "http://") ||
               (len >= 9 && ci_equals_lit(s, 8, "https://")));
  if (!http)
    return false;
  for (size_t i = 0; i < len; i++) {
    if (isspace((unsigned char)s[i]))
      return false;
  }
  return true;
}

static bool text_is_generic_link_label(const char *s, size_t len) {
  static const char *const generic[] = {
      "click here", "click this",  "go",
      "here",       "information", "learn more",
      "more",       "more info",   "more information",
      "right here", "read more",   "see more",
      "start",      "this",        nullptr,
  };
  for (size_t i = 0; generic[i] != nullptr; i++) {
    if (ci_equals_lit(s, len, generic[i]))
      return true;
  }
  return false;
}

static void html_append_link_context_text(HtmlWriter *w, const char *text,
                                          size_t tlen, const char *url,
                                          size_t ulen) {
  if (!w->balance_raw_html || ulen == 0)
    return;
  if ((ulen >= 7 && ci_equals_lit(url, 7, "mailto:")) ||
      (ulen >= 11 && ci_equals_lit(url, 11, "javascript:")))
    return;

  while (tlen > 0 && isspace((unsigned char)text[0])) {
    text++;
    tlen--;
  }
  while (tlen > 0 && isspace((unsigned char)text[tlen - 1]))
    tlen--;
  if (tlen == 0)
    return;

  if (text_is_bare_http_url(text, tlen)) {
    if (buf_append(w->html,
                   "<span class='visually-hidden'> (external link)</span>",
                   53) != 0)
      w->failed = 1;
    return;
  }
  if (!text_is_generic_link_label(text, tlen))
    return;

  /* Extract host for external http(s) links; otherwise add " documentation". */
  size_t scheme = 0;
  if (ulen > 8 && ci_equals_lit(url, 8, "https://"))
    scheme = 8;
  else if (ulen > 7 && ci_equals_lit(url, 7, "http://"))
    scheme = 7;

  if (scheme > 0) {
    size_t he = scheme;
    while (he < ulen && url[he] != '/' && url[he] != '?' && url[he] != '#')
      he++;
    if (he > scheme) {
      if (buf_append(w->html, "<span class='visually-hidden'> (", 32) != 0 ||
          buf_append_html_escaped(w->html, url + scheme, he - scheme, 0) != 0 ||
          buf_append(w->html, ")</span>", 8) != 0)
        w->failed = 1;
      return;
    }
  }
  if (buf_append(w->html, "<span class='visually-hidden'> documentation</span>",
                 51) != 0)
    w->failed = 1;
}

static void html_append_empty_link_fallback(HtmlWriter *w, const char *url,
                                            size_t ulen) {
  if (ulen > 1 && url[0] == '#') {
    if (buf_append(w->html, "<span class='visually-hidden'>", 30) != 0 ||
        buf_append_html_escaped(w->html, url + 1, ulen - 1, 0) != 0 ||
        buf_append(w->html, "</span>", 7) != 0)
      w->failed = 1;
    return;
  }
  const char *hash = memchr(url, '#', ulen);
  if (hash != nullptr) {
    size_t flen = (size_t)((url + ulen) - (hash + 1));
    if (flen > 0) {
      if (buf_append(w->html, "<span class='visually-hidden'>", 30) != 0 ||
          buf_append_html_escaped(w->html, hash + 1, flen, 0) != 0 ||
          buf_append(w->html, "</span>", 7) != 0)
        w->failed = 1;
      return;
    }
  }
  size_t scheme = 0;
  if (ulen > 8 && ci_equals_lit(url, 8, "https://"))
    scheme = 8;
  else if (ulen > 7 && ci_equals_lit(url, 7, "http://"))
    scheme = 7;
  if (scheme > 0) {
    size_t he = scheme;
    while (he < ulen && url[he] != '/' && url[he] != '?' && url[he] != '#')
      he++;
    if (he > scheme) {
      if (buf_append(w->html, "<span class='visually-hidden'>Link to ", 38) !=
              0 ||
          buf_append_html_escaped(w->html, url + scheme, he - scheme, 0) != 0 ||
          buf_append(w->html, "</span>", 7) != 0)
        w->failed = 1;
      return;
    }
  }
  if (buf_append(w->html, "<span class='visually-hidden'>Reference link</span>",
                 51) != 0)
    w->failed = 1;
}

static void html_append_link_context_html(HtmlWriter *w, size_t html_start,
                                          const char *url, size_t ulen) {
  if (!w->balance_raw_html || w->failed || html_start > w->html->len)
    return;
  const char *src = w->html->data + html_start;
  size_t slen = w->html->len - html_start;
  if (slen == 0) {
    html_append_empty_link_fallback(w, url, ulen);
    return;
  }
  /* Extract visible text (stripping HTML tags) into a tiny stack buffer; any
   * label > 64 bytes cannot match a generic word, and bare URLs start with
   * http:// or https://. */
  char plain[128];
  size_t plen = 0;
  bool in_tag = false;
  bool has_img = false;
  bool overflow = false;
  for (size_t i = 0; i < slen; i++) {
    if (src[i] == '<') {
      in_tag = true;
      if (i + 4 <= slen && memcmp(src + i, "<img", 4) == 0)
        has_img = true;
      continue;
    }
    if (in_tag) {
      if (src[i] == '>')
        in_tag = false;
      continue;
    }
    if (plen < sizeof(plain)) {
      plain[plen++] = src[i];
    } else {
      overflow = true;
      break;
    }
  }
  if (overflow) {
    /* Still detect long bare http(s):// URLs with no whitespace */
    if (text_is_bare_http_url(plain, plen)) {
      bool has_ws = false;
      for (size_t i = 0; i < slen; i++) {
        if (isspace((unsigned char)src[i])) {
          has_ws = true;
          break;
        }
      }
      if (!has_ws &&
          buf_append(w->html,
                     "<span class='visually-hidden'> (external link)</span>",
                     53) != 0)
        w->failed = 1;
    }
    return;
  }
  size_t non_ws = 0;
  for (size_t i = 0; i < plen; i++) {
    if (!isspace((unsigned char)plain[i])) {
      non_ws++;
      break;
    }
  }
  if (non_ws == 0 && !has_img) {
    html_append_empty_link_fallback(w, url, ulen);
    return;
  }
  html_append_link_context_text(w, plain, plen, url, ulen);
}

static void html_render_inlines(HtmlWriter *w, uint32_t parent) {
  if (w->failed)
    return;
  const MdDoc *doc = w->doc;
  size_t parent_scope = w->raw_tags_used;
  InlineFrame stack_buf[64];
  InlineFrame *stack = stack_buf;
  size_t sp = 0;
  size_t cap = sizeof(stack_buf) / sizeof(stack_buf[0]);

  if (doc->nodes[parent].first_child != 0) {
    stack[sp++] = (InlineFrame){
        .id = doc->nodes[parent].first_child,
        .exiting = 0,
        .saved_in_anchor = (uint8_t)w->in_anchor,
        .raw_scope_base = parent_scope,
    };
  }

  while (sp > 0 && !w->failed) {
    InlineFrame f = stack[--sp];
    const MdNode *n = &doc->nodes[f.id];

    if (f.exiting) {
      html_close_raw_tags_to(w, f.raw_scope_base);
      w->in_anchor = f.saved_in_anchor;
      if (!w->failed) {
        const char *close_tag = nullptr;
        size_t close_len = 0;
        switch (n->type) {
        case MD_EMPH:
          close_tag = "</em>";
          close_len = 5;
          break;
        case MD_STRONG:
          close_tag = "</strong>";
          close_len = 9;
          break;
        case MD_SPAN:
          close_tag = "</span>";
          close_len = 7;
          break;
        case MD_LINK:
          if (w->balance_raw_html) {
            const char *lurl = md_aux_ptr(doc, n);
            html_append_link_context_html(w, f.link_text_start, lurl,
                                          n->aux_len);
          }
          close_tag = "</a>";
          close_len = 4;
          break;
        default:
          break;
        }
        if (close_tag != nullptr &&
            buf_append(w->html, close_tag, close_len) != 0)
          w->failed = 1;
      }
      continue;
    }

    /* Push next sibling so it runs after this node finishes */
    if (n->next_sibling != 0) {
      if (sp == cap) {
        size_t nc = cap * 2;
        InlineFrame *ns = (stack == stack_buf)
                              ? malloc(nc * sizeof(*stack))
                              : realloc(stack, nc * sizeof(*stack));
        if (ns == nullptr) {
          w->failed = 1;
          break;
        }
        if (stack == stack_buf)
          memcpy(ns, stack_buf, sp * sizeof(*stack));
        stack = ns;
        cap = nc;
      }
      stack[sp++] = (InlineFrame){
          .id = n->next_sibling,
          .exiting = 0,
          .saved_in_anchor = (uint8_t)w->in_anchor,
          .raw_scope_base = f.raw_scope_base,
      };
    }

    switch (n->type) {
    case MD_TEXT: {
      const char *p = md_text_ptr(doc, n);
      if (buf_append_html_escaped(w->html, p, n->text_len, 0) != 0) {
        w->failed = 1;
        break;
      }
      if (w->plain != nullptr && n->text_len > 0 &&
          buf_append(w->plain, p, n->text_len) != 0)
        w->failed = 1;
      break;
    }
    case MD_CODE: {
      const char *p = md_text_ptr(doc, n);
      if (buf_append(w->html, "<code>", 6) != 0 ||
          buf_append_html_escaped(w->html, p, n->text_len, 0) != 0 ||
          buf_append(w->html, "</code>", 7) != 0) {
        w->failed = 1;
        break;
      }
      if (w->plain != nullptr && n->text_len > 0 &&
          buf_append(w->plain, p, n->text_len) != 0)
        w->failed = 1;
      break;
    }
    case MD_MATH_INLINE: {
      const char *p = md_text_ptr(doc, n);
      bool disp = n->info != 0;
      if (disp) {
        if (buf_append(w->html, "<span class=\"mmdoc-math-display\">", 33) !=
                0 ||
            mmdoc_render_math(w->html, p, n->text_len, true) != 0 ||
            buf_append(w->html, "</span>", 7) != 0) {
          w->failed = 1;
          break;
        }
      } else if (mmdoc_render_math(w->html, p, n->text_len, false) != 0) {
        w->failed = 1;
        break;
      }
      if (w->plain != nullptr && n->text_len > 0 &&
          buf_append(w->plain, p, n->text_len) != 0)
        w->failed = 1;
      break;
    }
    case MD_SOFTBREAK:
      if (buf_append_char(w->html, '\n') != 0) {
        w->failed = 1;
        break;
      }
      if (w->plain != nullptr && w->plain->len > 0 &&
          w->plain->data[w->plain->len - 1] != '\n' &&
          w->plain->data[w->plain->len - 1] != ' ' &&
          buf_append_char(w->plain, ' ') != 0)
        w->failed = 1;
      break;
    case MD_LINEBREAK:
      if (buf_append(w->html, "<br />\n", 7) != 0) {
        w->failed = 1;
        break;
      }
      if (w->plain != nullptr && w->plain->len > 0 &&
          w->plain->data[w->plain->len - 1] != '\n' &&
          w->plain->data[w->plain->len - 1] != ' ' &&
          buf_append_char(w->plain, ' ') != 0)
        w->failed = 1;
      break;
    case MD_HTML_INLINE: {
      const char *p = md_text_ptr(doc, n);
      html_emit_raw_balanced(w, p, n->text_len, f.raw_scope_base);
      break;
    }
    case MD_EMPH:
    case MD_STRONG:
    case MD_SPAN: {
      if (n->type == MD_EMPH) {
        if (buf_append(w->html, "<em>", 4) != 0) {
          w->failed = 1;
          break;
        }
      } else if (n->type == MD_STRONG) {
        if (buf_append(w->html, "<strong>", 8) != 0) {
          w->failed = 1;
          break;
        }
      } else {
        const char *anc = md_aux_ptr(doc, n);
        if (buf_append(w->html, "<span id='", 10) != 0 ||
            buf_append_html_escaped(w->html, anc, n->aux_len, 1) != 0 ||
            buf_append(w->html, "'>", 2) != 0) {
          w->failed = 1;
          break;
        }
      }
      size_t child_scope = w->raw_tags_used;
      if (sp + 2 > cap) {
        size_t nc = cap * 2;
        while (nc < sp + 2)
          nc *= 2;
        InlineFrame *ns = (stack == stack_buf)
                              ? malloc(nc * sizeof(*stack))
                              : realloc(stack, nc * sizeof(*stack));
        if (ns == nullptr) {
          w->failed = 1;
          break;
        }
        if (stack == stack_buf)
          memcpy(ns, stack_buf, sp * sizeof(*stack));
        stack = ns;
        cap = nc;
      }
      stack[sp++] = (InlineFrame){
          .id = f.id,
          .exiting = 1,
          .saved_in_anchor = (uint8_t)w->in_anchor,
          .raw_scope_base = child_scope,
      };
      if (n->first_child != 0) {
        stack[sp++] = (InlineFrame){
            .id = n->first_child,
            .exiting = 0,
            .saved_in_anchor = (uint8_t)w->in_anchor,
            .raw_scope_base = child_scope,
        };
      }
      break;
    }
    case MD_LINK: {
      const char *url = md_aux_ptr(doc, n);
      size_t ulen = n->aux_len;
      const char *auto_title = nullptr;
      const char *multi_prefix = nullptr;
      bool use_current_page_slot = false;

      if (ulen > 0 && url[0] == '#' &&
          (w->dual_mode || w->fixed_multi_prefix != nullptr ||
           w->record_current_page_slots ||
           (w->anchors != nullptr && w->anchors->used > 0))) {
        char stack_key[256];
        char *key = ulen < sizeof(stack_key) ? stack_key : malloc(ulen + 1);
        if (key != nullptr) {
          memcpy(key, url, ulen);
          key[ulen] = '\0';
          AnchorLocation *target =
              (w->anchors != nullptr && w->anchors->used > 0)
                  ? find_anchor_location(w->anchors, key)
                  : nullptr;
          if (target != nullptr) {
            if (n->first_child == 0 && target->title[0] != '\0')
              auto_title = target->title;
            multi_prefix = target->multipage_url;
          } else if (w->dual_mode || w->fixed_multi_prefix != nullptr ||
                     w->record_current_page_slots) {
            const char *fp = w->chapter != nullptr ? w->chapter->file_path
                                                   : w->input_file_path;
            if (w->warnings != nullptr && fp != nullptr) {
              size_t wl = ulen + strlen(fp) + 64;
              char *wb = malloc(wl);
              if (wb != nullptr) {
                int wn = snprintf(wb, wl,
                                  "Anchor \"%s\" referenced in %s not found.\n",
                                  key, fp);
                if (wn > 0)
                  buf_append(w->warnings, wb, (size_t)wn);
                free(wb);
              }
            } else if (w->print_warnings_stderr && fp != nullptr) {
              fprintf(stderr, "Anchor \"%s\" referenced in %s not found.\n",
                      key, fp);
            }
            if (w->record_current_page_slots) {
              use_current_page_slot = true;
            } else {
              multi_prefix = w->chapter ? w->chapter->multipage_url
                                        : w->fixed_multi_prefix;
            }
          }
          if (key != stack_key)
            free(key);
        }
      }

      if (buf_append(w->html, "<a href=\"", 9) != 0) {
        w->failed = 1;
        break;
      }
      if (use_current_page_slot) {
        html_push_url_slot(w, w->html->len);
      } else if (multi_prefix != nullptr) {
        if (w->dual_mode) {
          html_push_patch(w, w->html->len, multi_prefix);
        } else if ((w->fixed_multi_prefix != nullptr ||
                    w->record_current_page_slots) &&
                   buf_append_str(w->html, multi_prefix) != 0) {
          w->failed = 1;
          break;
        }
      }
      if (w->failed || buf_append_href(w->html, url, ulen) != 0 ||
          buf_append_char(w->html, '"') != 0) {
        w->failed = 1;
        break;
      }
      const MdExtra *ex = md_find_extra(doc, f.id);
      if (ex != nullptr && ex->str_len > 0) {
        const char *ts = ex->str_in_pool ? (doc->pool + ex->str_off)
                                         : (doc->src + ex->str_off);
        if (buf_append(w->html, " title=\"", 8) != 0 ||
            buf_append_html_escaped(w->html, ts, ex->str_len, 0) != 0 ||
            buf_append_char(w->html, '"') != 0) {
          w->failed = 1;
          break;
        }
      }
      if (buf_append_char(w->html, '>') != 0) {
        w->failed = 1;
        break;
      }
      if (auto_title != nullptr) {
        size_t tl = strlen(auto_title);
        if (buf_append_html_escaped(w->html, auto_title, tl, 0) != 0 ||
            (w->plain != nullptr &&
             buf_append(w->plain, auto_title, tl) != 0)) {
          w->failed = 1;
          break;
        }
        html_append_link_context_text(w, auto_title, tl, url, ulen);
        if (!w->failed && buf_append(w->html, "</a>", 4) != 0) {
          w->failed = 1;
          break;
        }
      } else {
        size_t child_scope = w->raw_tags_used;
        size_t link_text_start = w->html->len;
        uint8_t prev_anchor = (uint8_t)w->in_anchor;
        w->in_anchor = 1;
        if (sp + 2 > cap) {
          size_t nc = cap * 2;
          while (nc < sp + 2)
            nc *= 2;
          InlineFrame *ns = (stack == stack_buf)
                                ? malloc(nc * sizeof(*stack))
                                : realloc(stack, nc * sizeof(*stack));
          if (ns == nullptr) {
            w->failed = 1;
            break;
          }
          if (stack == stack_buf)
            memcpy(ns, stack_buf, sp * sizeof(*stack));
          stack = ns;
          cap = nc;
        }
        stack[sp++] = (InlineFrame){
            .id = f.id,
            .exiting = 1,
            .saved_in_anchor = prev_anchor,
            .raw_scope_base = child_scope,
            .link_text_start = link_text_start,
        };
        if (n->first_child != 0) {
          stack[sp++] = (InlineFrame){
              .id = n->first_child,
              .exiting = 0,
              .saved_in_anchor = 1,
              .raw_scope_base = child_scope,
          };
        }
      }
      break;
    }
    case MD_IMAGE: {
      const char *url = md_aux_ptr(doc, n);
      if (buf_append(w->html, "<img src=\"", 10) != 0 ||
          buf_append_href(w->html, url, n->aux_len) != 0 ||
          buf_append(w->html, "\" alt=\"", 7) != 0) {
        w->failed = 1;
        break;
      }
      render_alt_text(doc, f.id, w->html, &w->failed);
      if (w->failed)
        break;
      if (buf_append_char(w->html, '"') != 0) {
        w->failed = 1;
        break;
      }
      const MdExtra *ex = md_find_extra(doc, f.id);
      if (ex != nullptr && ex->str_len > 0) {
        const char *ts = ex->str_in_pool ? (doc->pool + ex->str_off)
                                         : (doc->src + ex->str_off);
        if (buf_append(w->html, " title=\"", 8) != 0 ||
            buf_append_html_escaped(w->html, ts, ex->str_len, 0) != 0 ||
            buf_append_char(w->html, '"') != 0) {
          w->failed = 1;
          break;
        }
      }
      if (w->balance_raw_html) {
        if (buf_append(w->html, " decoding=\"async\" />", 20) != 0)
          w->failed = 1;
      } else if (buf_append(w->html, " />", 3) != 0) {
        w->failed = 1;
      }
      break;
    }
    default:
      break;
    }
  }

  if (stack != stack_buf)
    free(stack);
  html_close_raw_tags_to(w, parent_scope);
}

static void html_render_blocks(HtmlWriter *w, uint32_t parent, int tight);

static void html_render_block_ex(HtmlWriter *w, uint32_t id, int tight,
                                 int para_nl_open, int para_nl_close) {
  if (w->failed)
    return;
  const MdDoc *doc = w->doc;
  const MdNode *n = &doc->nodes[id];
  switch (n->type) {
  case MD_PARAGRAPH:
    if (w->plain != nullptr && w->plain->len > 0 &&
        w->plain->data[w->plain->len - 1] != '\n' &&
        buf_append(w->plain, "\n\n", 2) != 0) {
      w->failed = 1;
      return;
    }
    if (!tight) {
      if (buf_append(w->html, para_nl_open ? "<p>\n" : "<p>",
                     para_nl_open ? 4 : 3) != 0) {
        w->failed = 1;
        return;
      }
    }
    html_render_inlines(w, id);
    if (!w->failed && !tight) {
      if (buf_append(w->html, para_nl_close ? "\n</p>\n" : "</p>\n",
                     para_nl_close ? 6 : 5) != 0)
        w->failed = 1;
    }
    break;

  case MD_HEADING: {
    if (w->plain != nullptr && w->plain->len > 0 &&
        w->plain->data[w->plain->len - 1] != '\n' &&
        buf_append(w->plain, "\n\n", 2) != 0) {
      w->failed = 1;
      return;
    }
    int raw_lvl = (n->info >= 1 && n->info <= 6) ? (int)n->info : 1;
    if (w->toc_mode) {
      char cls[40];
      int cl = snprintf(cls, sizeof(cls),
                        "<p class='sidebar-heading sidebar-h%d'", raw_lvl);
      if (buf_append(w->html, cls, (size_t)cl) != 0) {
        w->failed = 1;
        return;
      }
      if (n->aux_len > 0) {
        const char *anc = md_aux_ptr(doc, n);
        if (buf_append(w->html, " id='", 5) != 0 ||
            buf_append_html_escaped(w->html, anc, n->aux_len, 1) != 0 ||
            buf_append(w->html, "'><a href='", 11) != 0) {
          w->failed = 1;
          return;
        }
        if (w->record_current_page_slots) {
          html_push_url_slot(w, w->html->len);
        } else if (w->dual_mode && w->chapter != nullptr) {
          html_push_patch(w, w->html->len, w->chapter->multipage_url);
        } else if (w->heading_prefix != nullptr &&
                   buf_append_str(w->html, w->heading_prefix) != 0) {
          w->failed = 1;
          return;
        }
        if (w->failed || buf_append_char(w->html, '#') != 0 ||
            buf_append_html_escaped(w->html, anc, n->aux_len, 1) != 0 ||
            buf_append(w->html, "'>\n", 3) != 0) {
          w->failed = 1;
          return;
        }
        int saved_anchor = w->in_anchor;
        w->in_anchor = 1;
        html_render_inlines(w, id);
        w->in_anchor = saved_anchor;
        if (!w->failed && buf_append(w->html, "\n</a></p>\n", 10) != 0)
          w->failed = 1;
      } else {
        if (buf_append_char(w->html, '>') != 0) {
          w->failed = 1;
          return;
        }
        html_render_inlines(w, id);
        if (!w->failed && buf_append(w->html, "</p>\n", 5) != 0)
          w->failed = 1;
      }
      break;
    }

    int emit_lvl = raw_lvl;
    if (w->balance_raw_html) {
      int max_allowed =
          (w->last_heading_level == 0)
              ? 2
              : (w->last_heading_level < 6 ? w->last_heading_level + 1 : 6);
      if (emit_lvl > max_allowed)
        emit_lvl = max_allowed;
      w->last_heading_level = emit_lvl;
    }
    char lvl = (char)('0' + emit_lvl);
    char cls_attr[16] = "";
    size_t cls_len = 0;
    if (emit_lvl != raw_lvl)
      cls_len = (size_t)snprintf(cls_attr, sizeof(cls_attr), " class='md-h%d'",
                                 raw_lvl);

    if (n->aux_len > 0) {
      const char *anc = md_aux_ptr(doc, n);
      bool has_inner_link = subtree_has_link(doc, id);
      char open[4] = {'<', 'h', lvl, ' '};
      if (!has_inner_link) {
        if (buf_append(w->html, open, 4) != 0 ||
            buf_append(w->html, "id='", 4) != 0 ||
            buf_append_html_escaped(w->html, anc, n->aux_len, 1) != 0 ||
            buf_append_char(w->html, '\'') != 0 ||
            (cls_len > 0 && buf_append(w->html, cls_attr, cls_len) != 0) ||
            buf_append(w->html, "><a href='", 10) != 0) {
          w->failed = 1;
          return;
        }
        if (w->record_current_page_slots) {
          html_push_url_slot(w, w->html->len);
        } else if (w->dual_mode && w->chapter != nullptr) {
          html_push_patch(w, w->html->len, w->chapter->multipage_url);
        } else if (w->heading_prefix != nullptr &&
                   buf_append_str(w->html, w->heading_prefix) != 0) {
          w->failed = 1;
          return;
        }
        if (w->failed || buf_append_char(w->html, '#') != 0 ||
            buf_append_html_escaped(w->html, anc, n->aux_len, 1) != 0 ||
            buf_append(w->html, "'>\n", 3) != 0) {
          w->failed = 1;
          return;
        }
        int saved_anchor = w->in_anchor;
        w->in_anchor = 1;
        html_render_inlines(w, id);
        w->in_anchor = saved_anchor;
        char close[11] = {'\n', '<', '/', 'a', '>', '<',
                          '/',  'h', lvl, '>', '\n'};
        if (!w->failed && buf_append(w->html, close, 11) != 0)
          w->failed = 1;
      } else {
        if (buf_append(w->html, open, 4) != 0 ||
            buf_append(w->html, "id='", 4) != 0 ||
            buf_append_html_escaped(w->html, anc, n->aux_len, 1) != 0 ||
            buf_append_char(w->html, '\'') != 0 ||
            (cls_len > 0 && buf_append(w->html, cls_attr, cls_len) != 0) ||
            buf_append(w->html, ">\n", 2) != 0) {
          w->failed = 1;
          return;
        }
        html_render_inlines(w, id);
        if (w->failed ||
            buf_append(w->html, " <a class='heading-anchor' href='", 33) != 0) {
          w->failed = 1;
          return;
        }
        if (w->record_current_page_slots) {
          html_push_url_slot(w, w->html->len);
        } else if (w->dual_mode && w->chapter != nullptr) {
          html_push_patch(w, w->html->len, w->chapter->multipage_url);
        } else if (w->heading_prefix != nullptr &&
                   buf_append_str(w->html, w->heading_prefix) != 0) {
          w->failed = 1;
          return;
        }
        if (w->failed || buf_append_char(w->html, '#') != 0 ||
            buf_append_html_escaped(w->html, anc, n->aux_len, 1) != 0 ||
            buf_append(w->html, "' aria-label='Link to this section'></a>\n",
                       41) != 0) {
          w->failed = 1;
          return;
        }
        char close[6] = {'<', '/', 'h', lvl, '>', '\n'};
        if (!w->failed && buf_append(w->html, close, 6) != 0)
          w->failed = 1;
      }
    } else {
      char open[3] = {'<', 'h', lvl};
      if (buf_append(w->html, open, 3) != 0 ||
          (cls_len > 0 && buf_append(w->html, cls_attr, cls_len) != 0) ||
          buf_append_char(w->html, '>') != 0) {
        w->failed = 1;
        return;
      }
      html_render_inlines(w, id);
      char close[6] = {'<', '/', 'h', lvl, '>', '\n'};
      if (!w->failed && buf_append(w->html, close, 6) != 0)
        w->failed = 1;
    }
    break;
  }

  case MD_CODE_BLOCK: {
    const char *p = md_text_ptr(doc, n);
    if (w->plain != nullptr) {
      if (w->plain->len > 0 && w->plain->data[w->plain->len - 1] != '\n' &&
          buf_append(w->plain, "\n\n", 2) != 0) {
        w->failed = 1;
        return;
      }
      if (n->text_len > 0 && buf_append(w->plain, p, n->text_len) != 0) {
        w->failed = 1;
        return;
      }
    }
    const char *lang = nullptr;
    size_t lang_len = 0;
    if (n->aux_len > 0) {
      const char *info = md_aux_ptr(doc, n);
      while (lang_len < n->aux_len && info[lang_len] != ' ' &&
             info[lang_len] != '\t')
        lang_len++;
      if (lang_len > 0)
        lang = info;
    }
    if (w->balance_raw_html) {
      if (lang_len == 4 && ci_equals_lit(lang, 4, "math")) {
        if (buf_append(w->html, "<div class=\"mmdoc-math-display\">", 32) !=
                0 ||
            mmdoc_render_math(w->html, p, n->text_len, true) != 0 ||
            buf_append(w->html, "</div>\n", 7) != 0)
          w->failed = 1;
        break;
      }
      if (lang_len > 0) {
        if (buf_append(w->html, "<pre><code class=\"language-", 27) != 0 ||
            buf_append_html_escaped(w->html, lang, lang_len, 0) != 0 ||
            buf_append(w->html, "\">", 2) != 0) {
          w->failed = 1;
          return;
        }
      } else if (buf_append(w->html, "<pre><code>", 11) != 0) {
        w->failed = 1;
        return;
      }
      if (mmdoc_highlight_code(w->html, lang, lang_len, p, n->text_len) != 0 ||
          buf_append(w->html, "</code></pre>\n", 14) != 0)
        w->failed = 1;
    } else {
      if (lang_len > 0) {
        if (buf_append(w->html, "<pre><code class=\"language-", 27) != 0 ||
            buf_append_html_escaped(w->html, lang, lang_len, 0) != 0 ||
            buf_append(w->html, "\">", 2) != 0) {
          w->failed = 1;
          return;
        }
      } else if (buf_append(w->html, "<pre><code>", 11) != 0) {
        w->failed = 1;
        return;
      }
      if (buf_append_html_escaped(w->html, p, n->text_len, 0) != 0 ||
          buf_append(w->html, "</code></pre>\n", 14) != 0)
        w->failed = 1;
    }
    break;
  }

  case MD_MATH_BLOCK: {
    const char *p = md_text_ptr(doc, n);
    if (w->plain != nullptr) {
      if (w->plain->len > 0 && w->plain->data[w->plain->len - 1] != '\n' &&
          buf_append(w->plain, "\n\n", 2) != 0) {
        w->failed = 1;
        return;
      }
      if (n->text_len > 0 && buf_append(w->plain, p, n->text_len) != 0) {
        w->failed = 1;
        return;
      }
    }
    if (buf_append(w->html, "<div class=\"mmdoc-math-display\">", 32) != 0 ||
        mmdoc_render_math(w->html, p, n->text_len, true) != 0 ||
        buf_append(w->html, "</div>\n", 7) != 0)
      w->failed = 1;
    break;
  }

  case MD_HTML_BLOCK: {
    const char *p = md_text_ptr(doc, n);
    html_emit_raw_balanced(w, p, n->text_len, w->raw_scope_base);
    break;
  }

  case MD_THEMATIC_BREAK:
    if (buf_append(w->html, "<hr />\n", 7) != 0)
      w->failed = 1;
    break;

  case MD_BLOCK_QUOTE:
    if (buf_append(w->html, "<blockquote>\n", 13) != 0) {
      w->failed = 1;
      return;
    }
    html_render_blocks(w, id, 0);
    if (!w->failed && buf_append(w->html, "</blockquote>\n", 14) != 0)
      w->failed = 1;
    break;

  case MD_LIST: {
    int ordered = (n->flags & MD_F_ORDERED) != 0;
    int list_tight = (n->flags & MD_F_TIGHT) != 0;
    if (ordered) {
      const MdExtra *ex = md_find_extra(doc, id);
      if (ex != nullptr && ex->num != 1) {
        char ob[32];
        int ol = snprintf(ob, sizeof(ob), "<ol start=\"%d\">\n", ex->num);
        if (buf_append(w->html, ob, (size_t)ol) != 0) {
          w->failed = 1;
          return;
        }
      } else if (buf_append(w->html, "<ol>\n", 5) != 0) {
        w->failed = 1;
        return;
      }
    } else if (buf_append(w->html, "<ul>\n", 5) != 0) {
      w->failed = 1;
      return;
    }
    for (uint32_t item = n->first_child; !w->failed && item != 0;
         item = doc->nodes[item].next_sibling) {
      if (w->plain != nullptr && w->plain->len > 0 &&
          w->plain->data[w->plain->len - 1] != '\n' &&
          buf_append_char(w->plain, '\n') != 0) {
        w->failed = 1;
        return;
      }
      if (buf_append(w->html, "<li>", 4) != 0) {
        w->failed = 1;
        return;
      }
      uint32_t fc = doc->nodes[item].first_child;
      if (fc != 0 && !(list_tight && doc->nodes[fc].type == MD_PARAGRAPH)) {
        if (buf_append_char(w->html, '\n') != 0) {
          w->failed = 1;
          return;
        }
      }
      size_t saved_item_scope = w->raw_scope_base;
      w->raw_scope_base = w->raw_tags_used;
      for (uint32_t ic = fc; !w->failed && ic != 0;
           ic = doc->nodes[ic].next_sibling) {
        html_render_block_ex(w, ic, list_tight, 0, 0);
        if (!w->failed && list_tight && doc->nodes[ic].type == MD_PARAGRAPH &&
            doc->nodes[ic].next_sibling != 0) {
          if (buf_append_char(w->html, '\n') != 0)
            w->failed = 1;
        }
      }
      html_close_raw_tags_to(w, w->raw_scope_base);
      w->raw_scope_base = saved_item_scope;
      if (!w->failed && buf_append(w->html, "</li>\n", 6) != 0)
        w->failed = 1;
    }
    if (!w->failed &&
        buf_append(w->html, ordered ? "</ol>\n" : "</ul>\n", 6) != 0)
      w->failed = 1;
    break;
  }

  case MD_ADMONITION: {
    const char *ts = md_aux_ptr(doc, n);
    size_t tl = n->aux_len;
    const MdExtra *ex = md_find_extra(doc, id);
    if (buf_append(w->html, "<div class='admonition ", 23) != 0 ||
        buf_append_html_escaped(w->html, ts, tl, 1) != 0 ||
        buf_append(w->html, "'>", 2) != 0) {
      w->failed = 1;
      return;
    }
    if (ex != nullptr && ex->str_len > 0) {
      const char *anc = ex->str_in_pool ? (doc->pool + ex->str_off)
                                        : (doc->src + ex->str_off);
      if (buf_append(w->html, "<p id='", 7) != 0 ||
          buf_append_html_escaped(w->html, anc, ex->str_len, 1) != 0 ||
          buf_append(w->html, "' class='title'><a href='", 25) != 0) {
        w->failed = 1;
        return;
      }
      if (w->record_current_page_slots) {
        html_push_url_slot(w, w->html->len);
      } else if (w->dual_mode && w->chapter != nullptr) {
        html_push_patch(w, w->html->len, w->chapter->multipage_url);
      } else if (w->heading_prefix != nullptr &&
                 buf_append_str(w->html, w->heading_prefix) != 0) {
        w->failed = 1;
        return;
      }
      if (w->failed || buf_append_char(w->html, '#') != 0 ||
          buf_append_html_escaped(w->html, anc, ex->str_len, 1) != 0 ||
          buf_append(w->html, "'>", 2) != 0) {
        w->failed = 1;
        return;
      }
      if (tl > 0) {
        char cap = (char)toupper((unsigned char)ts[0]);
        if (buf_append_html_escaped(w->html, &cap, 1, 1) != 0 ||
            buf_append_html_escaped(w->html, ts + 1, tl - 1, 1) != 0) {
          w->failed = 1;
          return;
        }
      }
      if (buf_append(w->html, "</a></p>\n", 9) != 0) {
        w->failed = 1;
        return;
      }
    } else {
      if (buf_append(w->html, "<p class='title'>", 17) != 0) {
        w->failed = 1;
        return;
      }
      if (tl > 0) {
        char cap = (char)toupper((unsigned char)ts[0]);
        if (buf_append_html_escaped(w->html, &cap, 1, 1) != 0 ||
            buf_append_html_escaped(w->html, ts + 1, tl - 1, 1) != 0) {
          w->failed = 1;
          return;
        }
      }
      if (buf_append(w->html, "</p>\n", 5) != 0) {
        w->failed = 1;
        return;
      }
    }
    size_t saved_admon_scope = w->raw_scope_base;
    w->raw_scope_base = w->raw_tags_used;
    int tight_open = (n->info & MD_ADMON_TIGHT_OPEN) != 0;
    int tight_close = (n->info & MD_ADMON_TIGHT_CLOSE) != 0;
    for (uint32_t c = n->first_child; !w->failed && c != 0;
         c = doc->nodes[c].next_sibling) {
      int nl_o = (c == n->first_child && tight_open &&
                  doc->nodes[c].type == MD_PARAGRAPH);
      int nl_c = (c == n->last_child && tight_close &&
                  doc->nodes[c].type == MD_PARAGRAPH);
      html_render_block_ex(w, c, 0, nl_o, nl_c);
    }
    html_close_raw_tags_to(w, w->raw_scope_base);
    w->raw_scope_base = saved_admon_scope;
    if (!w->failed && buf_append(w->html, "</div>\n", 7) != 0)
      w->failed = 1;
    break;
  }

  case MD_DEFLIST:
    if (buf_append(w->html, "<dl>\n", 5) != 0) {
      w->failed = 1;
      return;
    }
    for (uint32_t c = n->first_child; !w->failed && c != 0;
         c = doc->nodes[c].next_sibling) {
      if (doc->nodes[c].type == MD_DT) {
        if (buf_append(w->html, "<dt>\n", 5) != 0) {
          w->failed = 1;
          return;
        }
        html_render_blocks(w, c, 0);
        if (!w->failed && buf_append(w->html, "</dt>\n", 6) != 0)
          w->failed = 1;
      } else if (doc->nodes[c].type == MD_DD) {
        if (buf_append(w->html, "<dd>\n", 5) != 0) {
          w->failed = 1;
          return;
        }
        html_render_blocks(w, c, 0);
        if (!w->failed && buf_append(w->html, "</dd>\n", 6) != 0)
          w->failed = 1;
      }
    }
    if (!w->failed && buf_append(w->html, "</dl>\n", 6) != 0)
      w->failed = 1;
    break;

  case MD_TABLE:
    if (buf_append(w->html, "<table>\n", 8) != 0) {
      w->failed = 1;
      return;
    }
    for (uint32_t sec = n->first_child; !w->failed && sec != 0;
         sec = doc->nodes[sec].next_sibling) {
      int is_head = doc->nodes[sec].type == MD_TABLE_HEAD;
      if (buf_append(w->html, is_head ? "<thead>\n" : "<tbody>\n", 8) != 0) {
        w->failed = 1;
        return;
      }
      for (uint32_t row = doc->nodes[sec].first_child; !w->failed && row != 0;
           row = doc->nodes[row].next_sibling) {
        if (w->plain != nullptr && w->plain->len > 0 &&
            w->plain->data[w->plain->len - 1] != '\n' &&
            buf_append_char(w->plain, '\n') != 0) {
          w->failed = 1;
          return;
        }
        if (buf_append(w->html, "<tr>\n", 5) != 0) {
          w->failed = 1;
          return;
        }
        for (uint32_t cell = doc->nodes[row].first_child;
             !w->failed && cell != 0; cell = doc->nodes[cell].next_sibling) {
          if (w->plain != nullptr && w->plain->len > 0 &&
              w->plain->data[w->plain->len - 1] != '\n' &&
              w->plain->data[w->plain->len - 1] != ' ' &&
              buf_append_char(w->plain, ' ') != 0) {
            w->failed = 1;
            return;
          }
          const MdNode *cn = &doc->nodes[cell];
          const char *tag = (cn->flags & MD_F_TABLE_TH) ? "th" : "td";
          const char *align_attr =
              cn->info == MD_ALIGN_LEFT     ? " align=\"left\""
              : cn->info == MD_ALIGN_CENTER ? " align=\"center\""
              : cn->info == MD_ALIGN_RIGHT  ? " align=\"right\""
                                            : "";
          if (buf_append_char(w->html, '<') != 0 ||
              buf_append(w->html, tag, 2) != 0 ||
              (align_attr[0] && buf_append_str(w->html, align_attr) != 0) ||
              buf_append_char(w->html, '>') != 0) {
            w->failed = 1;
            return;
          }
          html_render_inlines(w, cell);
          if (!w->failed && (buf_append(w->html, "</", 2) != 0 ||
                             buf_append(w->html, tag, 2) != 0 ||
                             buf_append(w->html, ">\n", 2) != 0))
            w->failed = 1;
        }
        if (!w->failed && buf_append(w->html, "</tr>\n", 6) != 0)
          w->failed = 1;
      }
      if (!w->failed &&
          buf_append(w->html, is_head ? "</thead>\n" : "</tbody>\n", 9) != 0)
        w->failed = 1;
    }
    if (!w->failed && buf_append(w->html, "</table>\n", 9) != 0)
      w->failed = 1;
    break;

  default:
    break;
  }
}

static void html_render_blocks(HtmlWriter *w, uint32_t parent, int tight) {
  size_t saved_scope = w->raw_scope_base;
  w->raw_scope_base = w->raw_tags_used;
  bool chunk_sections = (w->balance_raw_html && !w->toc_mode && parent == 1);
  bool in_section = false;
  size_t block_idx = 0;
  size_t sec_blocks = 0;
  for (uint32_t c = w->doc->nodes[parent].first_child; !w->failed && c != 0;
       c = w->doc->nodes[c].next_sibling) {
    if (chunk_sections && block_idx >= 20 &&
        w->doc->nodes[c].type == MD_HEADING &&
        (!in_section || sec_blocks >= 24)) {
      if (in_section) {
        html_close_raw_tags_to(w, w->raw_scope_base);
        if (!w->failed && buf_append(w->html, "</div>\n", 7) != 0)
          w->failed = 1;
      }
      if (!w->failed &&
          buf_append(w->html, "<div class='mmdoc-section'>\n", 28) != 0)
        w->failed = 1;
      in_section = true;
      sec_blocks = 0;
    }
    html_render_block_ex(w, c, tight, 0, 0);
    block_idx++;
    if (in_section)
      sec_blocks++;
  }
  html_close_raw_tags_to(w, w->raw_scope_base);
  if (in_section && !w->failed && buf_append(w->html, "</div>\n", 7) != 0)
    w->failed = 1;
  w->raw_scope_base = saved_scope;
}

/* ---- Direct Dual CommonMark Emitter (llms-full.txt & chapter/index.md) ----
 */

static int has_relative_path(const char *url, size_t len) {
  if (len == 0 || url[0] == '/' || url[0] == '?' || url[0] == '#')
    return 0;
  if (!isalpha((unsigned char)url[0]))
    return 1;
  size_t i = 1;
  while (i < len && (isalnum((unsigned char)url[i]) || url[i] == '+' ||
                     url[i] == '-' || url[i] == '.'))
    i++;
  return i >= len || url[i] != ':';
}

static int url_needs_angle_brackets(const char *url, size_t len) {
  for (size_t i = 0; i < len; i++) {
    unsigned char c = (unsigned char)url[i];
    if (c <= 0x20 || c == '(' || c == ')' || c == '<' || c == '>')
      return 1;
  }
  return 0;
}

static void md_format_url(MmdocBuf *dst, const char *url, size_t len,
                          int *failed) {
  if (!url_needs_angle_brackets(url, len)) {
    if (buf_append(dst, url, len) != 0)
      *failed = 1;
    return;
  }
  if (buf_append_char(dst, '<') != 0) {
    *failed = 1;
    return;
  }
  for (size_t i = 0; i < len; i++) {
    if (url[i] == '<' || url[i] == '>' || url[i] == '\\') {
      char pair[2] = {'\\', url[i]};
      if (buf_append(dst, pair, 2) != 0) {
        *failed = 1;
        return;
      }
    } else if (buf_append_char(dst, url[i]) != 0) {
      *failed = 1;
      return;
    }
  }
  if (buf_append_char(dst, '>') != 0)
    *failed = 1;
}

typedef struct {
  const MdDoc *doc;
  MmdocBuf *out;
  MmdocBuf prefix;
  const AnchorLocation *chapter;
  AnchorLocationArray *anchors;
  AnchorLocationArray *chapters_by_source;
  MmdocMdPatch *patches;
  size_t patches_used;
  size_t patches_cap;
  int in_table_cell;
  int failed;
} MdWriter;

static void md_emit_escaped(MdWriter *w, const char *s, size_t len) {
  bool in_cell = w->in_table_cell != 0;
  size_t i = 0;
  while (i < len) {
    size_t clean = mmdoc_scan_md_clean(s + i, len - i, in_cell);
    if (clean > 0 && buf_append(w->out, s + i, clean) != 0) {
      w->failed = 1;
      return;
    }
    i += clean;
    if (i >= len)
      break;
    char pair[2] = {'\\', s[i]};
    if (buf_append(w->out, pair, 2) != 0) {
      w->failed = 1;
      return;
    }
    i++;
  }
}

static void md_nl(MdWriter *w) {
  if (buf_append_char(w->out, '\n') != 0 ||
      (w->prefix.len > 0 &&
       buf_append(w->out, w->prefix.data, w->prefix.len) != 0))
    w->failed = 1;
}

static void md_blank(MdWriter *w) {
  if (w->prefix.len == 0) {
    if (buf_append(w->out, "\n\n", 2) != 0)
      w->failed = 1;
    return;
  }
  size_t tr = w->prefix.len;
  while (tr > 0 && w->prefix.data[tr - 1] == ' ')
    tr--;
  if (buf_append_char(w->out, '\n') != 0 ||
      (tr > 0 && buf_append(w->out, w->prefix.data, tr) != 0) ||
      buf_append_char(w->out, '\n') != 0 ||
      buf_append(w->out, w->prefix.data, w->prefix.len) != 0)
    w->failed = 1;
}

static void md_push_patch(MdWriter *w, size_t off, size_t flen, char *cstr,
                          size_t clen) {
  if (w->patches_used == w->patches_cap) {
    size_t nc = w->patches_cap == 0 ? 16 : w->patches_cap * 2;
    MmdocMdPatch *tmp = realloc(w->patches, nc * sizeof(*tmp));
    if (tmp == nullptr) {
      free(cstr);
      w->failed = 1;
      return;
    }
    w->patches = tmp;
    w->patches_cap = nc;
  }
  w->patches[w->patches_used++] = (MmdocMdPatch){off, flen, cstr, clen};
}

typedef struct {
  uint32_t id;
  uint8_t exiting;
  char *chap_url;
  size_t chap_len;
} MdInlineFrame;

static void md_render_inlines(MdWriter *w, uint32_t parent) {
  if (w->failed)
    return;
  const MdDoc *doc = w->doc;
  MdInlineFrame stack_buf[64];
  MdInlineFrame *stack = stack_buf;
  size_t sp = 0;
  size_t cap = sizeof(stack_buf) / sizeof(stack_buf[0]);

  if (doc->nodes[parent].first_child != 0)
    stack[sp++] = (MdInlineFrame){.id = doc->nodes[parent].first_child};

  while (sp > 0 && !w->failed) {
    MdInlineFrame f = stack[--sp];
    const MdNode *n = &doc->nodes[f.id];

    if (f.exiting) {
      if (n->type == MD_EMPH) {
        if (buf_append_char(w->out, '*') != 0)
          w->failed = 1;
      } else if (n->type == MD_STRONG) {
        if (buf_append(w->out, "**", 2) != 0)
          w->failed = 1;
      } else if (n->type == MD_SPAN) {
        if (buf_append(w->out, "]{#", 3) != 0 ||
            buf_append(w->out, md_aux_ptr(doc, n), n->aux_len) != 0 ||
            buf_append_char(w->out, '}') != 0)
          w->failed = 1;
      } else if (n->type == MD_LINK || n->type == MD_IMAGE) {
        const char *url = md_aux_ptr(doc, n);
        size_t ulen = n->aux_len;
        if (buf_append(w->out, "](", 2) != 0) {
          free(f.chap_url);
          w->failed = 1;
          break;
        }
        size_t uoff = w->out->len;
        md_format_url(w->out, url, ulen, &w->failed);
        size_t flen = w->out->len - uoff;
        if (f.chap_url != nullptr) {
          if (!url_needs_angle_brackets(f.chap_url, f.chap_len)) {
            md_push_patch(w, uoff, flen, f.chap_url, f.chap_len);
          } else {
            MmdocBuf tmp = {};
            md_format_url(&tmp, f.chap_url, f.chap_len, &w->failed);
            free(f.chap_url);
            if (!w->failed && tmp.data != nullptr)
              md_push_patch(w, uoff, flen, tmp.data, tmp.len);
            else
              mmdoc_buf_free(&tmp);
          }
        }
        const MdExtra *ex = md_find_extra(doc, f.id);
        if (!w->failed && ex != nullptr && ex->str_len > 0) {
          const char *ts = ex->str_in_pool ? (doc->pool + ex->str_off)
                                           : (doc->src + ex->str_off);
          if (buf_append(w->out, " \"", 2) != 0)
            w->failed = 1;
          for (size_t k = 0; !w->failed && k < ex->str_len; k++) {
            if (ts[k] == '"' || ts[k] == '\\') {
              char pair[2] = {'\\', ts[k]};
              if (buf_append(w->out, pair, 2) != 0)
                w->failed = 1;
            } else if (buf_append_char(w->out, ts[k]) != 0) {
              w->failed = 1;
            }
          }
          if (!w->failed && buf_append_char(w->out, '"') != 0)
            w->failed = 1;
        }
        if (!w->failed && buf_append_char(w->out, ')') != 0)
          w->failed = 1;
      }
      continue;
    }

    if (n->next_sibling != 0) {
      if (sp == cap) {
        size_t nc = cap * 2;
        MdInlineFrame *ns = (stack == stack_buf)
                                ? malloc(nc * sizeof(*stack))
                                : realloc(stack, nc * sizeof(*stack));
        if (ns == nullptr) {
          w->failed = 1;
          break;
        }
        if (stack == stack_buf)
          memcpy(ns, stack_buf, sp * sizeof(*stack));
        stack = ns;
        cap = nc;
      }
      stack[sp++] = (MdInlineFrame){.id = n->next_sibling};
    }

    switch (n->type) {
    case MD_TEXT:
      md_emit_escaped(w, md_text_ptr(doc, n), n->text_len);
      break;
    case MD_SOFTBREAK:
      if (w->in_table_cell) {
        if (buf_append_char(w->out, ' ') != 0)
          w->failed = 1;
      } else {
        md_nl(w);
      }
      break;
    case MD_LINEBREAK:
      if (w->in_table_cell) {
        if (buf_append(w->out, "<br>", 4) != 0)
          w->failed = 1;
      } else {
        if (buf_append(w->out, "  ", 2) != 0) {
          w->failed = 1;
          break;
        }
        md_nl(w);
      }
      break;
    case MD_CODE: {
      const char *p = md_text_ptr(doc, n);
      size_t len = n->text_len;
      size_t max_bt = 0;
      for (size_t i = 0; i < len;) {
        if (p[i] == '`') {
          size_t r = 0;
          while (i < len && p[i] == '`') {
            r++;
            i++;
          }
          if (r > max_bt)
            max_bt = r;
        } else {
          i++;
        }
      }
      size_t ticks = max_bt + 1;
      int pad = len > 0 && (p[0] == '`' || p[len - 1] == '`' ||
                            (p[0] == ' ' && p[len - 1] == ' '));
      for (size_t k = 0; !w->failed && k < ticks; k++)
        if (buf_append_char(w->out, '`') != 0)
          w->failed = 1;
      if (!w->failed && pad && buf_append_char(w->out, ' ') != 0)
        w->failed = 1;
      if (!w->failed && len > 0 && buf_append(w->out, p, len) != 0)
        w->failed = 1;
      if (!w->failed && pad && buf_append_char(w->out, ' ') != 0)
        w->failed = 1;
      for (size_t k = 0; !w->failed && k < ticks; k++)
        if (buf_append_char(w->out, '`') != 0)
          w->failed = 1;
      break;
    }
    case MD_MATH_INLINE: {
      const char *p = md_text_ptr(doc, n);
      bool disp = n->info != 0;
      const char *delim = disp ? "$$" : "$";
      size_t dlen = disp ? 2 : 1;
      if (buf_append(w->out, delim, dlen) != 0 ||
          (n->text_len > 0 && buf_append(w->out, p, n->text_len) != 0) ||
          buf_append(w->out, delim, dlen) != 0)
        w->failed = 1;
      break;
    }
    case MD_HTML_INLINE:
      if (buf_append(w->out, md_text_ptr(doc, n), n->text_len) != 0)
        w->failed = 1;
      break;
    case MD_EMPH:
    case MD_STRONG:
    case MD_SPAN: {
      if (n->type == MD_EMPH && buf_append_char(w->out, '*') != 0) {
        w->failed = 1;
        break;
      }
      if (n->type == MD_STRONG && buf_append(w->out, "**", 2) != 0) {
        w->failed = 1;
        break;
      }
      if (n->type == MD_SPAN && buf_append_char(w->out, '[') != 0) {
        w->failed = 1;
        break;
      }
      if (sp + 2 > cap) {
        size_t nc = cap * 2;
        while (nc < sp + 2)
          nc *= 2;
        MdInlineFrame *ns = (stack == stack_buf)
                                ? malloc(nc * sizeof(*stack))
                                : realloc(stack, nc * sizeof(*stack));
        if (ns == nullptr) {
          w->failed = 1;
          break;
        }
        if (stack == stack_buf)
          memcpy(ns, stack_buf, sp * sizeof(*stack));
        stack = ns;
        cap = nc;
      }
      stack[sp++] = (MdInlineFrame){.id = f.id, .exiting = 1};
      if (n->first_child != 0)
        stack[sp++] = (MdInlineFrame){.id = n->first_child};
      break;
    }
    case MD_LINK:
    case MD_IMAGE: {
      const char *url = md_aux_ptr(doc, n);
      size_t ulen = n->aux_len;
      const char *auto_label = nullptr;
      char *chap_url = nullptr;
      size_t chap_len = 0;

      if (n->type == MD_LINK && ulen > 0 && url[0] == '#' &&
          w->anchors != nullptr) {
        char skey[256];
        char *key = ulen < sizeof(skey) ? skey : malloc(ulen + 1);
        if (key != nullptr) {
          memcpy(key, url, ulen);
          key[ulen] = '\0';
          AnchorLocation *target = find_anchor_location(w->anchors, key);
          if (target != nullptr) {
            AnchorLocation *page =
                find_anchor_location(w->chapters_by_source, target->file_path);
            if (page != nullptr) {
              if (n->first_child == 0)
                auto_label = *page->title ? page->title : key + 1;
              if (w->chapter != nullptr &&
                  strcmp(page->file_path, w->chapter->file_path) != 0) {
                const char *base = w->chapter->multipage_base_href;
                const char *dir = strcmp(page->multipage_url, "./") == 0
                                      ? ""
                                      : page->multipage_url;
                size_t bl = strlen(base);
                size_t dl = strlen(dir);
                chap_url = malloc(bl + dl + 8 + ulen + 1);
                if (chap_url != nullptr) {
                  char *q = chap_url;
                  memcpy(q, base, bl);
                  q += bl;
                  memcpy(q, dir, dl);
                  q += dl;
                  memcpy(q, "index.md", 8);
                  q += 8;
                  memcpy(q, url, ulen);
                  q += ulen;
                  *q = '\0';
                  chap_len = (size_t)(q - chap_url);
                }
              }
            }
          }
          if (key != skey)
            free(key);
        }
      } else if (w->chapter != nullptr && *w->chapter->multipage_base_href &&
                 has_relative_path(url, ulen)) {
        size_t bl = strlen(w->chapter->multipage_base_href);
        chap_url = malloc(bl + ulen + 1);
        if (chap_url != nullptr) {
          memcpy(chap_url, w->chapter->multipage_base_href, bl);
          memcpy(chap_url + bl, url, ulen);
          chap_url[bl + ulen] = '\0';
          chap_len = bl + ulen;
        }
      }

      if ((n->type == MD_IMAGE && buf_append_char(w->out, '!') != 0) ||
          buf_append_char(w->out, '[') != 0) {
        free(chap_url);
        w->failed = 1;
        break;
      }
      if (sp + 2 > cap) {
        size_t nc = cap * 2;
        while (nc < sp + 2)
          nc *= 2;
        MdInlineFrame *ns = (stack == stack_buf)
                                ? malloc(nc * sizeof(*stack))
                                : realloc(stack, nc * sizeof(*stack));
        if (ns == nullptr) {
          free(chap_url);
          w->failed = 1;
          break;
        }
        if (stack == stack_buf)
          memcpy(ns, stack_buf, sp * sizeof(*stack));
        stack = ns;
        cap = nc;
      }
      stack[sp++] = (MdInlineFrame){
          .id = f.id, .exiting = 1, .chap_url = chap_url, .chap_len = chap_len};
      if (auto_label != nullptr)
        md_emit_escaped(w, auto_label, strlen(auto_label));
      else if (n->first_child != 0)
        stack[sp++] = (MdInlineFrame){.id = n->first_child};
      break;
    }
    default:
      break;
    }
  }

  for (size_t k = 0; k < sp; k++) {
    if (stack[k].exiting)
      free(stack[k].chap_url);
  }
  if (stack != stack_buf)
    free(stack);
}

static void md_render_blocks(MdWriter *w, uint32_t parent, int tight);

static void md_render_block(MdWriter *w, uint32_t id) {
  if (w->failed)
    return;
  const MdDoc *doc = w->doc;
  const MdNode *n = &doc->nodes[id];
  switch (n->type) {
  case MD_HEADING: {
    int lvl = n->info >= 1 && n->info <= 6 ? n->info : 1;
    char hashes[8] = "###### ";
    buf_append(w->out, hashes + (6 - lvl), (size_t)lvl + 1);
    md_render_inlines(w, id);
    if (n->aux_len > 0) {
      buf_append(w->out, " {#", 3);
      buf_append(w->out, md_aux_ptr(doc, n), n->aux_len);
      buf_append_char(w->out, '}');
    }
    break;
  }
  case MD_PARAGRAPH:
    md_render_inlines(w, id);
    break;
  case MD_THEMATIC_BREAK:
    buf_append(w->out, "---", 3);
    break;
  case MD_CODE_BLOCK: {
    const char *p = md_text_ptr(doc, n);
    size_t len = n->text_len;
    if ((n->flags & MD_F_FENCED) || n->aux_len > 0) {
      size_t max_bt = 0;
      for (size_t i = 0; i < len;) {
        if (p[i] == '`') {
          size_t r = 0;
          while (i < len && p[i] == '`') {
            r++;
            i++;
          }
          if (r > max_bt)
            max_bt = r;
        } else {
          i++;
        }
      }
      size_t fence_len = max_bt >= 3 ? max_bt + 1 : 3;
      for (size_t k = 0; k < fence_len; k++)
        buf_append_char(w->out, '`');
      if (n->aux_len > 0) {
        buf_append_char(w->out, ' ');
        buf_append(w->out, md_aux_ptr(doc, n), n->aux_len);
      }
      buf_append_char(w->out, '\n');
      if (w->prefix.len == 0) {
        buf_append(w->out, p, len);
        if (len > 0 && p[len - 1] != '\n')
          buf_append_char(w->out, '\n');
      } else {
        size_t pos = 0;
        while (pos < len) {
          const char *nl = memchr(p + pos, '\n', len - pos);
          size_t ll = nl ? (size_t)(nl - (p + pos) + 1) : (len - pos);
          buf_append(w->out, w->prefix.data, w->prefix.len);
          buf_append(w->out, p + pos, ll);
          if (!nl) {
            buf_append_char(w->out, '\n');
            break;
          }
          pos = (size_t)(nl - p) + 1;
        }
        buf_append(w->out, w->prefix.data, w->prefix.len);
      }
      for (size_t k = 0; k < fence_len; k++)
        buf_append_char(w->out, '`');
    } else {
      size_t end_len = len;
      while (end_len > 0 && p[end_len - 1] == '\n')
        end_len--;
      size_t pos = 0;
      int first = 1;
      while (pos <= end_len) {
        const char *nl = memchr(p + pos, '\n', end_len - pos);
        size_t ll = nl ? (size_t)(nl - (p + pos)) : (end_len - pos);
        if (!first)
          md_nl(w);
        first = 0;
        if (ll > 0) {
          buf_append(w->out, "    ", 4);
          buf_append(w->out, p + pos, ll);
        }
        if (!nl)
          break;
        pos = (size_t)(nl - p) + 1;
      }
    }
    break;
  }
  case MD_MATH_BLOCK: {
    const char *p = md_text_ptr(doc, n);
    size_t len = n->text_len;
    while (len > 0 && p[len - 1] == '\n')
      len--;
    if (buf_append(w->out, "$$", 2) != 0) {
      w->failed = 1;
      break;
    }
    md_nl(w);
    if (len > 0) {
      size_t pos = 0;
      int first = 1;
      while (pos <= len && !w->failed) {
        const char *nl = memchr(p + pos, '\n', len - pos);
        size_t ll = nl ? (size_t)(nl - (p + pos)) : (len - pos);
        if (!first)
          md_nl(w);
        first = 0;
        if (ll > 0 && buf_append(w->out, p + pos, ll) != 0)
          w->failed = 1;
        if (!nl)
          break;
        pos = (size_t)(nl - p) + 1;
      }
      md_nl(w);
    }
    if (!w->failed && buf_append(w->out, "$$", 2) != 0)
      w->failed = 1;
    break;
  }
  case MD_HTML_BLOCK: {
    const char *p = md_text_ptr(doc, n);
    size_t len = n->text_len;
    while (len > 0 && p[len - 1] == '\n')
      len--;
    if (w->prefix.len == 0) {
      if (len > 0)
        buf_append(w->out, p, len);
    } else {
      size_t pos = 0;
      int first = 1;
      while (pos <= len) {
        const char *nl = memchr(p + pos, '\n', len - pos);
        size_t ll = nl ? (size_t)(nl - (p + pos)) : (len - pos);
        if (!first)
          md_nl(w);
        first = 0;
        if (ll > 0)
          buf_append(w->out, p + pos, ll);
        if (!nl)
          break;
        pos = (size_t)(nl - p) + 1;
      }
    }
    break;
  }
  case MD_BLOCK_QUOTE: {
    size_t saved = w->prefix.len;
    buf_append(w->out, "> ", 2);
    buf_append(&w->prefix, "> ", 2);
    md_render_blocks(w, id, 0);
    w->prefix.len = saved;
    break;
  }
  case MD_ADMONITION: {
    const MdExtra *ex = md_find_extra(doc, id);
    if (ex != nullptr && ex->str_len > 0) {
      const char *anc = ex->str_in_pool ? (doc->pool + ex->str_off)
                                        : (doc->src + ex->str_off);
      buf_append(w->out, "::: {.", 6);
      buf_append(w->out, md_aux_ptr(doc, n), n->aux_len);
      buf_append(w->out, " #", 2);
      buf_append(w->out, anc, ex->str_len);
      buf_append_char(w->out, '}');
    } else {
      buf_append(w->out, "::: ", 4);
      buf_append(w->out, md_aux_ptr(doc, n), n->aux_len);
    }
    md_nl(w);
    md_render_blocks(w, id, 0);
    md_nl(w);
    buf_append(w->out, ":::", 3);
    break;
  }
  case MD_DEFLIST: {
    int prev_was_dt = 0;
    for (uint32_t c = n->first_child; !w->failed && c != 0;
         c = doc->nodes[c].next_sibling) {
      if (c != n->first_child) {
        if (prev_was_dt && doc->nodes[c].type == MD_DD)
          md_nl(w);
        else
          md_blank(w);
      }
      if (doc->nodes[c].type == MD_DT) {
        md_render_blocks(w, c, 0);
        prev_was_dt = 1;
      } else if (doc->nodes[c].type == MD_DD) {
        buf_append(w->out, ": ", 2);
        md_render_blocks(w, c, 0);
        prev_was_dt = 0;
      }
    }
    break;
  }
  case MD_LIST: {
    int ordered = (n->flags & MD_F_ORDERED) != 0;
    int tight = (n->flags & MD_F_TIGHT) != 0;
    const MdExtra *ex = md_find_extra(doc, id);
    int num = (ex != nullptr) ? ex->num : 1;
    char dc = n->info == ')' ? ')' : '.';
    int first = 1;
    for (uint32_t item = n->first_child; !w->failed && item != 0;
         item = doc->nodes[item].next_sibling) {
      if (!first) {
        if (tight)
          md_nl(w);
        else
          md_blank(w);
      }
      first = 0;
      char m[24];
      size_t ml = ordered ? (size_t)snprintf(m, sizeof(m), "%d%c ", num++, dc)
                          : (memcpy(m, "- ", 2), 2);
      buf_append(w->out, m, ml);
      size_t saved = w->prefix.len;
      for (size_t k = 0; k < ml; k++)
        buf_append_char(&w->prefix, ' ');
      md_render_blocks(w, item, tight);
      w->prefix.len = saved;
    }
    break;
  }
  case MD_TABLE: {
    int ridx = 0;
    for (uint32_t sec = n->first_child; !w->failed && sec != 0;
         sec = doc->nodes[sec].next_sibling) {
      for (uint32_t row = doc->nodes[sec].first_child; !w->failed && row != 0;
           row = doc->nodes[row].next_sibling) {
        if (ridx > 0)
          md_nl(w);
        buf_append_char(w->out, '|');
        size_t cols = 0;
        w->in_table_cell = 1;
        for (uint32_t cell = doc->nodes[row].first_child;
             !w->failed && cell != 0; cell = doc->nodes[cell].next_sibling) {
          buf_append_char(w->out, ' ');
          md_render_inlines(w, cell);
          buf_append(w->out, " |", 2);
          cols++;
        }
        w->in_table_cell = 0;
        if (ridx == 0 && cols > 0) {
          md_nl(w);
          buf_append_char(w->out, '|');
          for (size_t k = 0; k < cols; k++)
            buf_append(w->out, " --- |", 6);
        }
        ridx++;
      }
    }
    break;
  }
  default:
    break;
  }
}

static void md_render_blocks(MdWriter *w, uint32_t parent, int tight) {
  int first = 1;
  for (uint32_t c = w->doc->nodes[parent].first_child; !w->failed && c != 0;
       c = w->doc->nodes[c].next_sibling) {
    if (!first) {
      if (tight)
        md_nl(w);
      else
        md_blank(w);
    }
    first = 0;
    md_render_block(w, c);
  }
}

static int render_markdown_dual(const MdDoc *doc, const AnchorLocation *chapter,
                                AnchorLocationArray *anchors,
                                AnchorLocationArray *chapters_by_source,
                                MmdocBuf *full_out, MmdocMdPatch **out_patches,
                                size_t *out_patches_used) {
  *out_patches = nullptr;
  *out_patches_used = 0;
  mmdoc_buf_init(full_out, doc->src_len + (doc->src_len >> 3) + 256);
  MdWriter mw = {
      .doc = doc,
      .out = full_out,
      .chapter = chapter,
      .anchors = anchors,
      .chapters_by_source = chapters_by_source,
  };
  md_render_blocks(&mw, 1, 0);
  if (!mw.failed && full_out->len > 0)
    buf_append_char(full_out, '\n');

  mmdoc_buf_free(&mw.prefix);
  if (mw.failed) {
    for (size_t i = 0; i < mw.patches_used; i++)
      free(mw.patches[i].chap_str);
    free(mw.patches);
    return -1;
  }
  *out_patches = mw.patches;
  *out_patches_used = mw.patches_used;
  return 0;
}

/* ---- Chapter renderer ---- */

static int render_chapter_impl(const MdDoc *doc, const AnchorLocation *chapter,
                               AnchorLocationArray *anchors,
                               AnchorLocationArray *chapters_by_source,
                               MmdocBuf *scratch_plain, ChapterOutputs *out,
                               int balance_raw_html) {
  memset(out, 0, sizeof(*out));

  size_t est_html = doc->src_len + (doc->src_len >> 1) + 256;
  mmdoc_buf_init(&out->single_html, est_html);
  MmdocBuf local_plain = {};
  MmdocBuf *plain = scratch_plain != nullptr ? scratch_plain : &local_plain;
  if (plain->cap == 0)
    mmdoc_buf_init(plain, doc->src_len + 256);
  else
    plain->len = 0;

  HtmlWriter hw = {
      .doc = doc,
      .html = &out->single_html,
      .plain = plain,
      .warnings = &out->warnings,
      .chapter = chapter,
      .anchors = anchors,
      .dual_mode = 1,
      .balance_raw_html = balance_raw_html,
  };
  html_render_blocks(&hw, 1, 0);

  if (!hw.failed && hw.patches_used > 0) {
    out->html_patches = hw.patches;
    out->html_patches_used = hw.patches_used;
    hw.patches = nullptr;
    hw.patches_used = hw.patches_cap = 0;
  }
  html_writer_free_scratch(&hw);

  if (!hw.failed &&
      append_search_json(&out->search_json, chapter->multipage_url,
                         chapter->title, plain->data ? plain->data : "",
                         plain->len) != 0)
    hw.failed = 1;
  mmdoc_buf_free(&local_plain);
  if (hw.failed) {
    chapter_outputs_free(out);
    return -1;
  }

  if (render_markdown_dual(doc, chapter, anchors, chapters_by_source,
                           &out->full_md, &out->md_patches,
                           &out->md_patches_used) != 0) {
    chapter_outputs_free(out);
    return -1;
  }
  return 0;
}

int mmdoc_render_chapter_from_mddoc(const MdDoc *doc,
                                    const AnchorLocation *chapter,
                                    AnchorLocationArray *anchors,
                                    AnchorLocationArray *chapters_by_source,
                                    MmdocBuf *scratch_plain,
                                    ChapterOutputs *out) {
  return render_chapter_impl(doc, chapter, anchors, chapters_by_source,
                             scratch_plain, out, 0);
}

int mmdoc_render_chapter_for_site(const MdDoc *doc,
                                  const AnchorLocation *chapter,
                                  AnchorLocationArray *anchors,
                                  AnchorLocationArray *chapters_by_source,
                                  MmdocBuf *scratch_plain,
                                  ChapterOutputs *out) {
  return render_chapter_impl(doc, chapter, anchors, chapters_by_source,
                             scratch_plain, out, 1);
}

/* ---- Single-file HTML render (used by TOC & unit tests) ---- */

void mmdoc_toc_html_free(MmdocTocHtml *toc) {
  mmdoc_buf_free(&toc->html);
  free(toc->url_slots);
  toc->url_slots = nullptr;
  toc->url_slots_used = 0;
}

int mmdoc_render_toc_multipage_from_doc(const MdDoc *doc, const char *file_path,
                                        AnchorLocationArray anchor_locations,
                                        MmdocTocHtml *out_toc) {
  *out_toc = (MmdocTocHtml){};
  mmdoc_buf_init(&out_toc->html, doc->src_len * 2 + 256);
  HtmlWriter hw = {
      .doc = doc,
      .html = &out_toc->html,
      .input_file_path = file_path,
      .anchors = &anchor_locations,
      .dual_mode = 0,
      .print_warnings_stderr = 1,
      .balance_raw_html = 1,
      .toc_mode = 1,
      .record_current_page_slots = 1,
  };
  html_render_blocks(&hw, 1, 0);
  out_toc->url_slots = hw.url_slots;
  out_toc->url_slots_used = hw.url_slots_used;
  hw.url_slots = nullptr;
  html_writer_free_scratch(&hw);

  if (hw.failed) {
    mmdoc_toc_html_free(out_toc);
    return -1;
  }
  return 0;
}

int mmdoc_render_toc_multipage(const char *file_path,
                               AnchorLocationArray anchor_locations,
                               MmdocTocHtml *out_toc) {
  *out_toc = (MmdocTocHtml){};
  MdDoc doc;
  if (md_parse_file(&doc, file_path, false) != 0)
    return -1;
  int rc = mmdoc_render_toc_multipage_from_doc(&doc, file_path,
                                               anchor_locations, out_toc);
  md_doc_free(&doc);
  return rc;
}

static int render_doc_to_buf_impl(const MdDoc *doc, const char *file_path,
                                  render_type type,
                                  AnchorLocationArray anchor_locations,
                                  const char *multipage_url, MmdocBuf *out_html,
                                  int balance_raw_html, int toc_mode) {
  *out_html = (MmdocBuf){};
  mmdoc_buf_init(out_html, doc->src_len * 2 + 256);
  HtmlWriter hw = {
      .doc = doc,
      .html = out_html,
      .input_file_path = file_path,
      .anchors = &anchor_locations,
      .fixed_multi_prefix =
          type == RENDER_TYPE_MULTIPAGE ? multipage_url : nullptr,
      .heading_prefix = (multipage_url != nullptr && multipage_url[0] != '\0')
                            ? multipage_url
                            : nullptr,
      .dual_mode = 0,
      .print_warnings_stderr = 1,
      .balance_raw_html = balance_raw_html,
      .toc_mode = toc_mode,
  };
  html_render_blocks(&hw, 1, 0);
  html_writer_free_scratch(&hw);

  if (hw.failed) {
    mmdoc_buf_free(out_html);
    return -1;
  }
  return 0;
}

static int render_to_buf_impl(const char *file_path, render_type type,
                              AnchorLocationArray anchor_locations,
                              const char *multipage_url, MmdocBuf *out_html,
                              int balance_raw_html, int toc_mode) {
  *out_html = (MmdocBuf){};
  MdDoc doc;
  if (md_parse_file(&doc, file_path, false) != 0)
    return -1;
  int rc = render_doc_to_buf_impl(&doc, file_path, type, anchor_locations,
                                  multipage_url, out_html, balance_raw_html,
                                  toc_mode);
  md_doc_free(&doc);
  return rc;
}

static int write_buf_and_free(MmdocBuf *html, FILE *output_file) {
  bool write_failed = (html->len > 0 && fwrite(html->data, 1, html->len,
                                               output_file) != html->len) ||
                      ferror(output_file) != 0;
  mmdoc_buf_free(html);
  return write_failed ? -1 : 0;
}

int mmdoc_render_to_buf(const char *file_path, render_type type,
                        AnchorLocationArray anchor_locations,
                        const char *multipage_url, MmdocBuf *out_html) {
  return render_to_buf_impl(file_path, type, anchor_locations, multipage_url,
                            out_html, 0, 0);
}

int mmdoc_render_part(const char *file_path, FILE *output_file,
                      render_type type, AnchorLocationArray anchor_locations,
                      const char *multipage_url) {
  MmdocBuf html;
  if (mmdoc_render_to_buf(file_path, type, anchor_locations, multipage_url,
                          &html) != 0)
    return -1;
  return write_buf_and_free(&html, output_file);
}

int mmdoc_render_toc_single_from_doc(const MdDoc *doc, const char *file_path,
                                     FILE *output_file,
                                     AnchorLocationArray anchor_locations) {
  MmdocBuf html;
  if (render_doc_to_buf_impl(doc, file_path, RENDER_TYPE_SINGLE,
                             anchor_locations, "", &html, 1, 1) != 0)
    return -1;
  return write_buf_and_free(&html, output_file);
}

int mmdoc_render_toc_single(const char *file_path, FILE *output_file,
                            AnchorLocationArray anchor_locations) {
  MmdocBuf html;
  if (render_to_buf_impl(file_path, RENDER_TYPE_SINGLE, anchor_locations, "",
                         &html, 1, 1) != 0)
    return -1;
  return write_buf_and_free(&html, output_file);
}
