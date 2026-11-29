/* SPDX-License-Identifier: CC0-1.0 */
/* Runs all 652 examples from the official CommonMark 0.31.2 spec.json
 * (https://spec.commonmark.org/0.31.2/spec.json, CC-BY-SA 4.0). */
#include "../src/md.h"
#include "../src/render.h"
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *read_file_all(const char *path, size_t *out_len) {
  FILE *f = fopen(path, "rb");
  if (f == nullptr)
    return nullptr;
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return nullptr;
  }
  long sz = ftell(f);
  if (sz < 0 || fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return nullptr;
  }
  char *buf = malloc((size_t)sz + 1);
  if (buf == nullptr) {
    fclose(f);
    return nullptr;
  }
  size_t n = fread(buf, 1, (size_t)sz, f);
  bool failed = n != (size_t)sz || ferror(f) != 0;
  if (fclose(f) != 0 || failed) {
    free(buf);
    return nullptr;
  }
  buf[n] = '\0';
  *out_len = n;
  return buf;
}

static void skip_ws(const char **p) {
  while (**p == ' ' || **p == '\t' || **p == '\r' || **p == '\n')
    (*p)++;
}

static int hex_val(char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return 10 + (c - 'a');
  if (c >= 'A' && c <= 'F')
    return 10 + (c - 'A');
  return -1;
}

static size_t append_utf8(char *dst, uint32_t cp) {
  if (cp <= 0x7F) {
    dst[0] = (char)cp;
    return 1;
  }
  if (cp <= 0x7FF) {
    dst[0] = (char)(0xC0 | (cp >> 6));
    dst[1] = (char)(0x80 | (cp & 0x3F));
    return 2;
  }
  if (cp <= 0xFFFF) {
    dst[0] = (char)(0xE0 | (cp >> 12));
    dst[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
    dst[2] = (char)(0x80 | (cp & 0x3F));
    return 3;
  }
  dst[0] = (char)(0xF0 | (cp >> 18));
  dst[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
  dst[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
  dst[3] = (char)(0x80 | (cp & 0x3F));
  return 4;
}

static bool parse_u4(const char **p, uint32_t *out) {
  uint32_t v = 0;
  for (int i = 0; i < 4; i++) {
    int h = hex_val((*p)[i]);
    if (h < 0)
      return false;
    v = (v << 4) | (uint32_t)h;
  }
  *p += 4;
  *out = v;
  return true;
}

static char *parse_json_string(const char **p, size_t *out_len) {
  skip_ws(p);
  if (**p != '"')
    return nullptr;
  (*p)++;
  const char *start = *p;
  /* Compute upper bound on decoded byte length. */
  const char *scan = start;
  while (*scan != '\0' && *scan != '"') {
    if (*scan == '\\' && scan[1] != '\0')
      scan += 2;
    else
      scan++;
  }
  if (*scan != '"')
    return nullptr;
  size_t max_len = (size_t)(scan - start) + 8;
  char *out = malloc(max_len);
  if (out == nullptr)
    return nullptr;
  size_t len = 0;
  while (**p != '\0' && **p != '"') {
    if (**p != '\\') {
      out[len++] = *(*p)++;
      continue;
    }
    (*p)++;
    char esc = *(*p)++;
    switch (esc) {
    case '"':
    case '\\':
    case '/':
      out[len++] = esc;
      break;
    case 'b':
      out[len++] = '\b';
      break;
    case 'f':
      out[len++] = '\f';
      break;
    case 'n':
      out[len++] = '\n';
      break;
    case 'r':
      out[len++] = '\r';
      break;
    case 't':
      out[len++] = '\t';
      break;
    case 'u': {
      uint32_t cp = 0;
      if (!parse_u4(p, &cp)) {
        free(out);
        return nullptr;
      }
      if (cp >= 0xD800 && cp <= 0xDBFF && (*p)[0] == '\\' && (*p)[1] == 'u') {
        const char *q = *p + 2;
        uint32_t low = 0;
        if (parse_u4(&q, &low) && low >= 0xDC00 && low <= 0xDFFF) {
          cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
          *p = q;
        }
      }
      len += append_utf8(out + len, cp);
      break;
    }
    default:
      free(out);
      return nullptr;
    }
  }
  if (**p != '"') {
    free(out);
    return nullptr;
  }
  (*p)++;
  out[len] = '\0';
  if (out_len != nullptr)
    *out_len = len;
  return out;
}

static bool skip_json_value(const char **p) {
  skip_ws(p);
  if (**p == '"') {
    char *s = parse_json_string(p, nullptr);
    if (s == nullptr)
      return false;
    free(s);
    return true;
  }
  if (**p == '-' || isdigit((unsigned char)**p)) {
    if (**p == '-')
      (*p)++;
    while (isdigit((unsigned char)**p))
      (*p)++;
    return true;
  }
  if (strncmp(*p, "true", 4) == 0) {
    *p += 4;
    return true;
  }
  if (strncmp(*p, "false", 5) == 0) {
    *p += 5;
    return true;
  }
  if (strncmp(*p, "null", 4) == 0) {
    *p += 4;
    return true;
  }
  return false;
}

static void print_escaped(const char *s, size_t len) {
  for (size_t i = 0; i < len; i++) {
    unsigned char c = (unsigned char)s[i];
    if (c == '\n')
      fputs("\\n", stdout);
    else if (c == '\t')
      fputs("\\t", stdout);
    else if (c == '\r')
      fputs("\\r", stdout);
    else if (c < 0x20 || c == 0x7F)
      printf("\\x%02x", c);
    else
      putchar((int)c);
  }
}

int main(int argc, char *argv[]) {
  if (argc < 2) {
    fprintf(stderr, "Usage: %s SPEC_JSON [--verbose]\n", argv[0]);
    return 1;
  }
  bool verbose = argc >= 3 && strcmp(argv[2], "--verbose") == 0;

  size_t json_len = 0;
  char *json = read_file_all(argv[1], &json_len);
  if (json == nullptr) {
    fprintf(stderr, "Failed to read %s\n", argv[1]);
    return 1;
  }

  const char *p = json;
  skip_ws(&p);
  if (*p != '[') {
    fprintf(stderr, "Expected JSON array in %s\n", argv[1]);
    free(json);
    return 1;
  }
  p++;

  AnchorLocation chap = {.anchor = "#top",
                         .file_path = "spec.md",
                         .title = "Spec",
                         .multipage_url = "./",
                         .multipage_base_href = ""};
  AnchorLocationArray empty = {};
  MmdocBuf scratch_plain;
  mmdoc_buf_init(&scratch_plain, 4096);

  int total = 0;
  int failed = 0;

  for (;;) {
    skip_ws(&p);
    if (*p == ']')
      break;
    if (*p == ',') {
      p++;
      continue;
    }
    if (*p != '{') {
      fprintf(stderr, "Malformed JSON object at offset %zu\n",
              (size_t)(p - json));
      failed++;
      break;
    }
    p++;

    char *md = nullptr;
    size_t md_len = 0;
    char *expected_html = nullptr;
    size_t html_len = 0;
    char *section = nullptr;
    int example = 0;

    for (;;) {
      skip_ws(&p);
      if (*p == '}') {
        p++;
        break;
      }
      if (*p == ',') {
        p++;
        continue;
      }
      char *key = parse_json_string(&p, nullptr);
      if (key == nullptr) {
        failed++;
        break;
      }
      skip_ws(&p);
      if (*p != ':') {
        free(key);
        failed++;
        break;
      }
      p++;
      skip_ws(&p);

      if (strcmp(key, "markdown") == 0) {
        free(md);
        md = parse_json_string(&p, &md_len);
      } else if (strcmp(key, "html") == 0) {
        free(expected_html);
        expected_html = parse_json_string(&p, &html_len);
      } else if (strcmp(key, "section") == 0) {
        free(section);
        section = parse_json_string(&p, nullptr);
      } else if (strcmp(key, "example") == 0) {
        example = (int)strtol(p, (char **)&p, 10);
      } else {
        if (!skip_json_value(&p)) {
          free(key);
          failed++;
          break;
        }
      }
      free(key);
    }

    if (md == nullptr || expected_html == nullptr) {
      fprintf(stderr, "Missing markdown/html for example %d\n", example);
      free(md);
      free(expected_html);
      free(section);
      failed++;
      break;
    }

    total++;
    MdDoc doc;
    int parse_rc = md_parse_buffer(&doc, md, md_len, "spec.md", false);
    ChapterOutputs out = {};
    scratch_plain.len = 0;
    int render_rc = parse_rc == 0
                        ? mmdoc_render_chapter_from_mddoc(
                              &doc, &chap, &empty, &empty, &scratch_plain, &out)
                        : -1;

    bool ok = parse_rc == 0 && render_rc == 0 &&
              out.single_html.len == html_len &&
              (html_len == 0 ||
               memcmp(out.single_html.data, expected_html, html_len) == 0);
    if (!ok) {
      failed++;
      if (verbose || failed <= 30) {
        printf("FAIL #%d (%s)\n  md:  \"", example, section ? section : "");
        print_escaped(md, md_len);
        printf("\"\n  exp: \"");
        print_escaped(expected_html, html_len);
        printf("\"\n  got: \"");
        print_escaped(out.single_html.data ? out.single_html.data : "",
                      out.single_html.len);
        printf("\"\n");
      }
    }

    chapter_outputs_free(&out);
    if (parse_rc == 0)
      md_doc_free(&doc);
    free(md);
    free(expected_html);
    free(section);
  }

  mmdoc_buf_free(&scratch_plain);
  free(json);

  printf("CommonMark 0.31.2: %d of %d tests passed.\n", total - failed, total);
  return (failed == 0 && total == 652) ? 0 : 1;
}
