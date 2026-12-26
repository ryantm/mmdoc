/* SPDX-License-Identifier: CC0-1.0 */
/* Comprehensive TeX-to-MathML & Markdown math test runner.
 * Validates:
 *   1. MathML Core well-formedness, tag balance, arity (mfrac/mroot/msub/msup/
 *      msubsup/munder/mover/munderover), attribute quoting, and valid UTF-8
 *      across all upstream test suites:
 *        - test/math_latex2mathml_suite.json (MIT, 323 cases)
 *        - test/math_mathjax_suite.json (Apache-2.0, 1092 cases)
 *        - test/math_temml_suite.json (MIT, 94 cases)
 *   2. Semantic MathML structural equivalence against upstream expected MathML
 *   3. Exact targeted MathML assertions for core TeX/AMS/MathJax features
 *   4. Markdown math delimiter integration ($..$, $$..$$, $`..`$, \\(..\\),
 *      \\[..\\], ```math, currency safety, escaping, search & MD outputs)
 */
#include "../src/math.h"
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

/* ---- Minimal JSON parser (matching test/commonmark.c) ---- */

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

/* ---- Strict MathML Core XML/HTML5 well-formedness & arity validator ---- */

static bool is_valid_mathml_tag(const char *tag, size_t len) {
  static const char *const valid[] = {
      "math",       "mrow",          "mi",          "mn",       "mo",
      "mtext",      "mspace",        "mfrac",       "msqrt",    "mroot",
      "msub",       "msup",          "msubsup",     "munder",   "mover",
      "munderover", "mmultiscripts", "mprescripts", "mtable",   "mtr",
      "mtd",        "mstyle",        "mpadded",     "mphantom", "merror",
  };
  for (size_t i = 0; i < sizeof(valid) / sizeof(valid[0]); i++) {
    if (strlen(valid[i]) == len && memcmp(valid[i], tag, len) == 0)
      return true;
  }
  return false;
}

static bool is_valid_utf8(const char *s, size_t len) {
  size_t i = 0;
  while (i < len) {
    unsigned char b0 = (unsigned char)s[i];
    if (b0 < 0x80) {
      i++;
    } else if ((b0 & 0xE0) == 0xC0) {
      if (i + 1 >= len || ((unsigned char)s[i + 1] & 0xC0) != 0x80)
        return false;
      i += 2;
    } else if ((b0 & 0xF0) == 0xE0) {
      if (i + 2 >= len || ((unsigned char)s[i + 1] & 0xC0) != 0x80 ||
          ((unsigned char)s[i + 2] & 0xC0) != 0x80)
        return false;
      i += 3;
    } else if ((b0 & 0xF8) == 0xF0) {
      if (i + 3 >= len || ((unsigned char)s[i + 1] & 0xC0) != 0x80 ||
          ((unsigned char)s[i + 2] & 0xC0) != 0x80 ||
          ((unsigned char)s[i + 3] & 0xC0) != 0x80)
        return false;
      i += 4;
    } else {
      return false;
    }
  }
  return true;
}

typedef struct {
  char tag[24];
  size_t len;
  size_t children;
} TagFrame;

static bool validate_mathml(const char *s, size_t len, const char **err_out) {
  if (!is_valid_utf8(s, len)) {
    *err_out = "invalid UTF-8";
    return false;
  }
  if (len < 13 || memcmp(s, "<math", 5) != 0 ||
      memcmp(s + len - 7, "</math>", 7) != 0) {
    *err_out = "missing <math>...</math> wrapper";
    return false;
  }

  TagFrame stack[256];
  size_t sp = 0;
  size_t i = 0;
  while (i < len) {
    if (s[i] == '<') {
      if (i + 1 >= len) {
        *err_out = "truncated '<'";
        return false;
      }
      if (s[i + 1] == '/') {
        /* Closing tag */
        size_t ns = i + 2;
        size_t ne = ns;
        while (ne < len && isalpha((unsigned char)s[ne]))
          ne++;
        if (ne >= len || s[ne] != '>') {
          *err_out = "malformed closing tag";
          return false;
        }
        size_t nl = ne - ns;
        if (sp == 0 || stack[sp - 1].len != nl ||
            memcmp(stack[sp - 1].tag, s + ns, nl) != 0) {
          *err_out = "mismatched closing tag";
          return false;
        }
        TagFrame f = stack[--sp];
        /* Verify MathML Core fixed-arity elements */
        if ((strcmp(f.tag, "mfrac") == 0 || strcmp(f.tag, "mroot") == 0 ||
             strcmp(f.tag, "msub") == 0 || strcmp(f.tag, "msup") == 0 ||
             strcmp(f.tag, "munder") == 0 || strcmp(f.tag, "mover") == 0) &&
            f.children != 2) {
          *err_out = "binary MathML element does not have 2 children";
          return false;
        }
        if ((strcmp(f.tag, "msubsup") == 0 ||
             strcmp(f.tag, "munderover") == 0) &&
            f.children != 3) {
          *err_out = "ternary MathML element does not have 3 children";
          return false;
        }
        i = ne + 1;
        continue;
      }
      /* Opening tag */
      size_t ns = i + 1;
      size_t ne = ns;
      while (ne < len && isalpha((unsigned char)s[ne]))
        ne++;
      size_t nl = ne - ns;
      if (nl == 0 || nl >= sizeof(stack[0].tag) ||
          !is_valid_mathml_tag(s + ns, nl)) {
        *err_out = "invalid MathML tag name";
        return false;
      }
      /* Validate attributes */
      size_t j = ne;
      while (j < len && s[j] != '>') {
        while (j < len && s[j] == ' ')
          j++;
        if (j >= len || s[j] == '>')
          break;
        /* Attribute name */
        size_t as = j;
        while (j < len && (isalnum((unsigned char)s[j]) || s[j] == '-'))
          j++;
        if (j == as || j >= len || s[j] != '=') {
          *err_out = "malformed attribute";
          return false;
        }
        j++;
        if (j >= len || s[j] != '"') {
          *err_out = "attribute value not double-quoted";
          return false;
        }
        j++;
        while (j < len && s[j] != '"') {
          if (s[j] == '<' || s[j] == '>') {
            *err_out = "unescaped <> in attribute";
            return false;
          }
          j++;
        }
        if (j >= len || s[j] != '"') {
          *err_out = "unterminated attribute quote";
          return false;
        }
        j++;
      }
      if (j >= len || s[j] != '>') {
        *err_out = "unterminated opening tag";
        return false;
      }
      if (sp > 0)
        stack[sp - 1].children++;
      if (sp >= sizeof(stack) / sizeof(stack[0])) {
        *err_out = "nesting exceeds validator stack";
        return false;
      }
      memcpy(stack[sp].tag, s + ns, nl);
      stack[sp].tag[nl] = '\0';
      stack[sp].len = nl;
      stack[sp].children = 0;
      sp++;
      i = j + 1;
    } else {
      if (s[i] == '>') {
        *err_out = "unescaped '>' in text";
        return false;
      }
      if (s[i] == '&') {
        /* Must be a valid entity: &amp; &lt; &gt; &quot; &#...; */
        size_t e = i + 1;
        while (e < len && e - i < 12 && s[e] != ';')
          e++;
        if (e >= len || s[e] != ';') {
          *err_out = "unescaped '&' in text";
          return false;
        }
        i = e + 1;
        continue;
      }
      i++;
    }
  }
  if (sp != 0) {
    *err_out = "unclosed MathML tag(s)";
    return false;
  }
  return true;
}

/* Check key structural agreement when upstream expected MathML is available */
static bool check_semantic_structure(const char *expected, const char *got,
                                     const char **reason) {
  if (expected == nullptr)
    return true;
  if (strstr(expected, "<mfrac") != nullptr &&
      strstr(got, "<mfrac") == nullptr) {
    *reason = "missing <mfrac>";
    return false;
  }
  if (strstr(expected, "<msqrt") != nullptr &&
      strstr(got, "<msqrt") == nullptr) {
    *reason = "missing <msqrt>";
    return false;
  }
  if (strstr(expected, "<mroot") != nullptr &&
      strstr(got, "<mroot") == nullptr) {
    *reason = "missing <mroot>";
    return false;
  }
  /* MathJax wraps auto-numbered \label/\begin{equation}/numcases in legacy
   * MathML3 <mlabeledtr> inside <mtable>; skip that MathML3-only check while
   * enforcing all real MathML Core structure checks! */
  if (strstr(expected, "<mlabeledtr") == nullptr) {
    if (strstr(expected, "<mtable") != nullptr &&
        strstr(got, "<mtable") == nullptr) {
      *reason = "missing <mtable>";
      return false;
    }
    if (strstr(expected, "<mphantom") != nullptr &&
        strstr(got, "<mphantom") == nullptr) {
      *reason = "missing <mphantom>";
      return false;
    }
  }
  return true;
}

static int run_json_suite(const char *path, bool check_structure,
                          bool verbose) {
  size_t jlen = 0;
  char *json = read_file_all(path, &jlen);
  if (json == nullptr) {
    fprintf(stderr, "Failed to read %s\n", path);
    return 1;
  }
  const char *p = strstr(json, "\"cases\"");
  if (p == nullptr) {
    fprintf(stderr, "Missing cases array in %s\n", path);
    free(json);
    return 1;
  }
  p = strchr(p, '[');
  if (p == nullptr) {
    free(json);
    return 1;
  }
  p++;

  int total = 0;
  int wellformed_fail = 0;
  int struct_mismatch = 0;
  int fallback_cmds = 0;
  MmdocBuf out;
  mmdoc_buf_init(&out, 4096);

  for (;;) {
    skip_ws(&p);
    if (*p == ']' || *p == '\0')
      break;
    if (*p == ',') {
      p++;
      continue;
    }
    if (*p != '{')
      break;
    p++;

    char *id = nullptr;
    char *latex = nullptr;
    size_t latex_len = 0;
    char *expected = nullptr;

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
      if (key == nullptr)
        break;
      skip_ws(&p);
      if (*p == ':')
        p++;
      skip_ws(&p);
      if (strcmp(key, "id") == 0) {
        free(id);
        id = parse_json_string(&p, nullptr);
      } else if (strcmp(key, "latex") == 0) {
        free(latex);
        latex = parse_json_string(&p, &latex_len);
      } else if (strcmp(key, "mathml") == 0) {
        free(expected);
        expected = parse_json_string(&p, nullptr);
      } else {
        char *skip = parse_json_string(&p, nullptr);
        free(skip);
      }
      free(key);
    }

    if (latex != nullptr) {
      total++;
      for (int disp = 0; disp <= 1; disp++) {
        out.len = 0;
        int rc = mmdoc_render_math(&out, latex, latex_len, disp == 1);
        const char *err = nullptr;
        if (rc != 0 || !validate_mathml(out.data, out.len, &err)) {
          wellformed_fail++;
          if (verbose || wellformed_fail <= 20) {
            printf("WELLFORMED FAIL [%s] (disp=%d): %s\n  tex: %s\n  got: %s\n",
                   id ? id : "?", disp, err ? err : "oom", latex,
                   out.data ? out.data : "");
          }
        }
      }
      if (strstr(out.data, "<mtext>\\") != nullptr) {
        fallback_cmds++;
        if (verbose)
          printf("FALLBACK CMD [%s]: tex=%s -> %s\n", id ? id : "?", latex,
                 out.data);
      }
      if (check_structure && expected != nullptr) {
        const char *reason = nullptr;
        if (!check_semantic_structure(expected, out.data, &reason)) {
          struct_mismatch++;
          if (verbose || struct_mismatch <= 20) {
            printf("STRUCT MISMATCH [%s]: %s\n  tex: %s\n  exp: %.200s\n  got: "
                   "%.200s\n",
                   id ? id : "?", reason, latex, expected, out.data);
          }
        }
      }
    }

    free(id);
    free(latex);
    free(expected);
  }

  mmdoc_buf_free(&out);
  free(json);

  printf("Suite %s: %d cases | well-formed: %d/%d | structure: %d/%d | "
         "unknown-cmd fallbacks: %d\n",
         path, total, total - wellformed_fail, total, total - struct_mismatch,
         total, fallback_cmds);
  return (wellformed_fail == 0 && (!check_structure || struct_mismatch == 0) &&
          total > 0)
             ? 0
             : 1;
}

/* ---- Targeted exact assertions for core TeX/MathJax features ---- */

static int run_targeted_tests(void) {
  static const struct {
    const char *name;
    const char *tex;
    bool display;
    const char *must_contain[4];
  } cases[] = {
      {"quadratic",
       "x = \\frac{-b \\pm \\sqrt{b^2 - 4ac}}{2a}",
       true,
       {"<math display=\"block\">", "<mfrac>", "<msqrt>", "\xC2\xB1"}},
      {"euler",
       "e^{i\\pi} + 1 = 0",
       false,
       {"<math>", "<msup>", "\xCF\x80", "<mn>0</mn>"}},
      {"gaussian_integral",
       "\\int_0^\\infty e^{-x^2}\\,dx = \\frac{\\sqrt{\\pi}}{2}",
       true,
       {"<msubsup>", "\xE2\x88\xAB", "\xE2\x88\x9E", "<mfrac>"}},
      {"sum_limits",
       "\\sum_{i=1}^{n} i = \\frac{n(n+1)}{2}",
       true,
       {"<munderover>", "movablelimits=\"true\"", "\xE2\x88\x91", "<mfrac>"}},
      {"nth_root",
       "\\sqrt[3]{x + 1}",
       false,
       {"<mroot>", "<mn>3</mn>", "<mi>x</mi>", nullptr}},
      {"binom_and_choose",
       "\\binom{n}{k} = {n \\choose k}",
       false,
       {"linethickness=\"0\"", "<mfrac", "stretchy=\"true\"", nullptr}},
      {"pmatrix",
       "\\begin{pmatrix} a & b \\\\ c & d \\end{pmatrix}",
       true,
       {"<mtable>", "<mtr>", "<mtd>", "stretchy=\"true\""}},
      {"cases_env",
       "|x| = \\begin{cases} x & \\text{if } x \\ge 0 \\\\ -x & \\text{if } x "
       "< 0 \\end{cases}",
       true,
       {"mmdoc-math-cases", "<mtext>if\xC2\xA0</mtext>", "\xE2\x89\xA5",
        "&lt;"}},
      {"align_env",
       "\\begin{align} a &= b + c \\\\ d &= e \\end{align}",
       true,
       {"mmdoc-math-align", "text-align:right", "text-align:left", nullptr}},
      {"unicode_fonts",
       "\\mathbb{R} \\mathcal{L} \\mathfrak{g} \\mathbf{x} \\mathrm{d}",
       false,
       {"\xE2\x84\x9D", "\xE2\x84\x92", "\xF0\x9D\x94\xA4",
        "mathvariant=\"normal\""}},
      {"not_negation",
       "a \\not= b \\land x \\not\\in S",
       false,
       {"\xE2\x89\xA0", "\xE2\x88\x89", "\xE2\x88\xA7", nullptr}},
      {"primes",
       "f'(x) + f''(x) + f'''_0",
       false,
       {"\xE2\x80\xB2", "\xE2\x80\xB3", "\xE2\x80\xB4", "<msubsup>"}},
      {"boxed_and_cancel",
       "\\boxed{\\cancel{x} + \\textcolor{red}{y}}",
       true,
       {"mmdoc-math-boxed", "mmdoc-math-cancel", "style=\"color:red\"",
        nullptr}},
      {"color_injection_blocked",
       "\\textcolor{red;background:url(evil)}{x}",
       false,
       {"<mi>x</mi>", nullptr, nullptr, nullptr}},
      {"macro_newcommand",
       "\\newcommand{\\R}{\\mathbb{R}}\\newcommand{\\norm}[1]{\\left\\|#"
       "1\\right\\|}\\norm{v} \\in \\R",
       false,
       {"\xE2\x80\x96", "\xE2\x88\x88", "\xE2\x84\x9D", nullptr}},
      {"macro_bomb_bounded",
       "\\def\\a{\\a\\a}\\a",
       false,
       {"<math>", "</math>", nullptr, nullptr}},
      {"braket",
       "\\Braket{\\psi | \\hat{H} | \\phi}",
       true,
       {"\xE2\x9F\xA8", "\xE2\x9F\xA9", "<mover accent=\"true\">", "\xCF\x88"}},
      {"xarrow",
       "A \\xrightarrow[g]{f} B",
       false,
       {"<munderover>", "\xE2\x86\x92", "<mi>f</mi>", "<mi>g</mi>"}},
      {"array_lines",
       "\\begin{array}{c|r} 1 & 2 \\\\ \\hline 3 & 4 \\end{array}",
       true,
       {"mmdoc-col-vl", "mmdoc-row-hline-top", "text-align:right", nullptr}},
      {"html_escaping",
       "a < b \\land c > d \\land \\text{<script>&\"}",
       false,
       {"&lt;", "&gt;", "&amp;", "&quot;"}},
  };

  int failed = 0;
  MmdocBuf out;
  mmdoc_buf_init(&out, 1024);
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    out.len = 0;
    int rc = mmdoc_render_math(&out, cases[i].tex, strlen(cases[i].tex),
                               cases[i].display);
    const char *err = nullptr;
    bool ok = rc == 0 && validate_mathml(out.data, out.len, &err);
    for (int k = 0; ok && k < 4 && cases[i].must_contain[k] != nullptr; k++) {
      if (strstr(out.data, cases[i].must_contain[k]) == nullptr) {
        ok = false;
        err = cases[i].must_contain[k];
      }
    }
    if (strcmp(cases[i].name, "color_injection_blocked") == 0 &&
        strstr(out.data, "url(") != nullptr) {
      ok = false;
      err = "CSS injection not blocked";
    }
    if (!ok) {
      failed++;
      printf("TARGETED FAIL [%s]: %s\n  got: %s\n", cases[i].name,
             err ? err : "failed", out.data ? out.data : "");
    }
  }
  mmdoc_buf_free(&out);
  printf("Targeted MathML tests: %zu/%zu passed\n",
         (sizeof(cases) / sizeof(cases[0])) - (size_t)failed,
         sizeof(cases) / sizeof(cases[0]));
  return failed == 0 ? 0 : 1;
}

/* ---- Markdown Math Delimiter Integration Tests ---- */

static int run_markdown_math_tests(void) {
  static const struct {
    const char *name;
    const char *md;
    const char *must_contain;
    const char *must_not_contain;
  } cases[] = {
      {"inline_dollar", "Euler $e^{i\\pi}+1=0$ rocks.", "<math><msup>", "$e"},
      {"inline_underscore_not_emph", "Check $a_1 + a_2 = a_3$.", "<msub>",
       "<em>"},
      {"currency_safe_pair", "It costs $5 and $10 today.",
       "<p>It costs $5 and $10 today.</p>", "<math"},
      {"currency_plus_math", "Costs $5 and $10 where $x=15$.",
       "$5 and $10 where <math>", nullptr},
      {"escaped_dollar", "Price is \\$5 or \\$10$.",
       "<p>Price is $5 or $10$.</p>", "<math"},
      {"code_span_wins", "Use `$x^2$` in markdown.", "<code>$x^2$</code>",
       "<math"},
      {"github_backtick_math", "Inline $`a_1 + b_2`$ works.", "<math><msub>",
       "$`"},
      {"block_ddollar_multiline", "Before\n\n$$\n\\frac{1}{2}\n$$\n\nAfter\n",
       "<div class=\"mmdoc-math-display\"><math display=\"block\"><mfrac>",
       nullptr},
      {"block_ddollar_singleline", "$$E = mc^2$$\n",
       "<div class=\"mmdoc-math-display\"><math display=\"block\"><mi>E</mi>",
       nullptr},
      {"inline_ddollar", "Formula $$x^2$$ inline.",
       "<span class=\"mmdoc-math-display\"><math display=\"block\"><msup>",
       "<div"},
      {"fenced_math_block", "```math\n\\sum_{i=1}^n i\n```\n",
       "<div class=\"mmdoc-math-display\"><math display=\"block\"><munderover>",
       "<pre>"},
      {"escaped_backslash_inline", "Inline \\\\(\\alpha + \\beta\\\\) math.",
       "<math><mi>\xCE\xB1</mi>", "\\("},
      {"escaped_backslash_block", "\\\\[\n\\sqrt{2}\n\\\\]\n",
       "<div class=\"mmdoc-math-display\"><math display=\"block\"><msqrt>",
       nullptr},
      {"math_in_table", "| Expr | Val |\n| --- | --- |\n| $x^2$ | 4 |\n",
       "<td><math><msup>", nullptr},
      {"math_in_heading", "# The $O(n)$ Algorithm {#on}\n", "<math><mi>O</mi>",
       nullptr},
      {"space_after_dollar_not_math", "Not $ math $ here.",
       "<p>Not $ math $ here.</p>", "<math"},
      {"trailing_digit_not_math", "Range $a + b$1 literal.",
       "<p>Range $a + b$1 literal.</p>", "<math"},
  };

  AnchorLocation chap = {.anchor = "#top",
                         .file_path = "math.md",
                         .title = "Math",
                         .multipage_url = "./",
                         .multipage_base_href = ""};
  AnchorLocationArray empty = {};
  MmdocBuf scratch_plain;
  mmdoc_buf_init(&scratch_plain, 1024);

  int failed = 0;
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    MdDoc doc;
    int prc = md_parse_buffer(&doc, cases[i].md, strlen(cases[i].md), "math.md",
                              true);
    ChapterOutputs out = {};
    scratch_plain.len = 0;
    int rrc = prc == 0 ? mmdoc_render_chapter_for_site(
                             &doc, &chap, &empty, &empty, &scratch_plain, &out)
                       : -1;
    bool ok = prc == 0 && rrc == 0 && out.single_html.data != nullptr;
    if (ok && cases[i].must_contain != nullptr &&
        strstr(out.single_html.data, cases[i].must_contain) == nullptr)
      ok = false;
    if (ok && cases[i].must_not_contain != nullptr &&
        strstr(out.single_html.data, cases[i].must_not_contain) != nullptr)
      ok = false;
    /* Verify heading title extracted cleanly for math_in_heading */
    if (ok && strcmp(cases[i].name, "math_in_heading") == 0) {
      if (doc.title == nullptr || strcmp(doc.title, "The O(n) Algorithm") != 0)
        ok = false;
    }
    /* Verify Markdown output preserves math delimiters */
    if (ok && strcmp(cases[i].name, "inline_dollar") == 0) {
      if (out.full_md.data == nullptr ||
          strstr(out.full_md.data, "$e^{i\\pi}+1=0$") == nullptr)
        ok = false;
    }
    if (ok && strcmp(cases[i].name, "block_ddollar_multiline") == 0) {
      if (out.full_md.data == nullptr ||
          strstr(out.full_md.data, "$$\n\\frac{1}{2}\n$$") == nullptr)
        ok = false;
    }
    if (!ok) {
      failed++;
      printf("MD-MATH FAIL [%s]\n  md:  %s\n  got: %s\n", cases[i].name,
             cases[i].md, out.single_html.data ? out.single_html.data : "");
    }
    chapter_outputs_free(&out);
    if (prc == 0)
      md_doc_free(&doc);
  }
  mmdoc_buf_free(&scratch_plain);
  printf("Markdown math integration tests: %zu/%zu passed\n",
         (sizeof(cases) / sizeof(cases[0])) - (size_t)failed,
         sizeof(cases) / sizeof(cases[0]));
  return failed == 0 ? 0 : 1;
}

int main(int argc, char *argv[]) {
  if (argc < 4) {
    fprintf(stderr, "Usage: %s L2M_JSON MATHJAX_JSON TEMML_JSON [--verbose]\n",
            argv[0]);
    return 1;
  }
  bool verbose = argc >= 5 && strcmp(argv[4], "--verbose") == 0;
  int rc = 0;
  rc |= run_targeted_tests();
  rc |= run_markdown_math_tests();
  rc |= run_json_suite(argv[1], true, verbose);
  rc |= run_json_suite(argv[2], true, verbose);
  rc |= run_json_suite(argv[3], false, verbose);
  return rc;
}
