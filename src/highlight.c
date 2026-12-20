/* SPDX-License-Identifier: CC0-1.0 */
#include "highlight.h"
#include "fast_scan.h"
#include <ctype.h>
#include <stdint.h>
#include <string.h>

typedef enum : uint8_t {
  HL_PLAIN = 0,
  HL_NIX,
  HL_SHELL,
  HL_C_LIKE,
  HL_PYTHON,
  HL_JSON,
  HL_YAML,
  HL_TOML,
  HL_XML,
  HL_CSS,
  HL_DIFF,
  HL_SQL,
  HL_HASKELL,
  HL_MARKDOWN,
} HlLang;

typedef struct {
  const char *name;
  HlLang lang;
} LangAlias;

static HlLang classify_lang(const char *lang, size_t len) {
  if (lang == nullptr || len == 0 || len > 24)
    return HL_PLAIN;
  char lower[32];
  for (size_t i = 0; i < len; i++)
    lower[i] = (char)tolower((unsigned char)lang[i]);
  lower[len] = '\0';

  static const LangAlias aliases[] = {
      {"nix", HL_NIX},
      {"bash", HL_SHELL},
      {"sh", HL_SHELL},
      {"shell", HL_SHELL},
      {"zsh", HL_SHELL},
      {"console", HL_SHELL},
      {"shellsession", HL_SHELL},
      {"fish", HL_SHELL},
      {"makefile", HL_SHELL},
      {"make", HL_SHELL},
      {"dockerfile", HL_SHELL},
      {"cmake", HL_SHELL},
      {"c", HL_C_LIKE},
      {"h", HL_C_LIKE},
      {"cpp", HL_C_LIKE},
      {"c++", HL_C_LIKE},
      {"cc", HL_C_LIKE},
      {"cxx", HL_C_LIKE},
      {"hpp", HL_C_LIKE},
      {"rust", HL_C_LIKE},
      {"rs", HL_C_LIKE},
      {"go", HL_C_LIKE},
      {"golang", HL_C_LIKE},
      {"java", HL_C_LIKE},
      {"kotlin", HL_C_LIKE},
      {"scala", HL_C_LIKE},
      {"js", HL_C_LIKE},
      {"javascript", HL_C_LIKE},
      {"ts", HL_C_LIKE},
      {"typescript", HL_C_LIKE},
      {"jsx", HL_C_LIKE},
      {"tsx", HL_C_LIKE},
      {"php", HL_C_LIKE},
      {"swift", HL_C_LIKE},
      {"zig", HL_C_LIKE},
      {"cs", HL_C_LIKE},
      {"csharp", HL_C_LIKE},
      {"python", HL_PYTHON},
      {"py", HL_PYTHON},
      {"ruby", HL_PYTHON},
      {"rb", HL_PYTHON},
      {"perl", HL_PYTHON},
      {"pl", HL_PYTHON},
      {"r", HL_PYTHON},
      {"json", HL_JSON},
      {"jsonc", HL_JSON},
      {"yaml", HL_YAML},
      {"yml", HL_YAML},
      {"toml", HL_TOML},
      {"ini", HL_TOML},
      {"conf", HL_TOML},
      {"properties", HL_TOML},
      {"systemd", HL_TOML},
      {"dosini", HL_TOML},
      {"xml", HL_XML},
      {"html", HL_XML},
      {"svg", HL_XML},
      {"xhtml", HL_XML},
      {"css", HL_CSS},
      {"scss", HL_CSS},
      {"less", HL_CSS},
      {"diff", HL_DIFF},
      {"patch", HL_DIFF},
      {"sql", HL_SQL},
      {"haskell", HL_HASKELL},
      {"hs", HL_HASKELL},
      {"lua", HL_HASKELL},
      {"elm", HL_HASKELL},
      {"markdown", HL_MARKDOWN},
      {"md", HL_MARKDOWN},
  };
  for (size_t i = 0; i < sizeof(aliases) / sizeof(aliases[0]); i++) {
    if (strcmp(lower, aliases[i].name) == 0)
      return aliases[i].lang;
  }
  return HL_PLAIN;
}

static inline bool is_ident_start(unsigned char c) {
  return isalpha(c) || c == '_';
}

static inline bool is_ident_cont(unsigned char c) {
  return isalnum(c) || c == '_';
}

static bool word_in_list(const char *s, size_t len, const char *const *list) {
  for (size_t i = 0; list[i] != nullptr; i++) {
    if (strlen(list[i]) == len && memcmp(list[i], s, len) == 0)
      return true;
  }
  return false;
}

static bool word_in_list_ci(const char *s, size_t len,
                            const char *const *list) {
  for (size_t i = 0; list[i] != nullptr; i++) {
    const char *w = list[i];
    if (strlen(w) != len)
      continue;
    bool ok = true;
    for (size_t k = 0; k < len; k++) {
      if (tolower((unsigned char)s[k]) != tolower((unsigned char)w[k])) {
        ok = false;
        break;
      }
    }
    if (ok)
      return true;
  }
  return false;
}

static int emit_span(MmdocBuf *out, const char *cls, const char *s,
                     size_t len) {
  if (len == 0)
    return 0;
  if (mmdoc_buf_append(out, "<span class=\"", 13) != 0 ||
      mmdoc_buf_append(out, cls, strlen(cls)) != 0 ||
      mmdoc_buf_append(out, "\">", 2) != 0 ||
      mmdoc_buf_append_html_escaped(out, s, len, false) != 0 ||
      mmdoc_buf_append(out, "</span>", 7) != 0)
    return -1;
  return 0;
}

static size_t scan_quoted(const char *s, size_t len, size_t i, char q,
                          bool multiline) {
  size_t j = i + 1;
  while (j < len) {
    if (s[j] == '\\' && j + 1 < len) {
      j += 2;
      continue;
    }
    if (!multiline && s[j] == '\n')
      break;
    if (s[j] == q) {
      j++;
      break;
    }
    j++;
  }
  return j;
}

static size_t scan_number(const char *s, size_t len, size_t i) {
  size_t j = i;
  if (j + 1 < len && s[j] == '0' &&
      (s[j + 1] == 'x' || s[j + 1] == 'X' || s[j + 1] == 'b' ||
       s[j + 1] == 'B' || s[j + 1] == 'o' || s[j + 1] == 'O')) {
    j += 2;
    while (j < len && (isxdigit((unsigned char)s[j]) || s[j] == '_'))
      j++;
    return j;
  }
  while (j < len && (isdigit((unsigned char)s[j]) || s[j] == '_'))
    j++;
  if (j + 1 < len && s[j] == '.' && isdigit((unsigned char)s[j + 1])) {
    j++;
    while (j < len && (isdigit((unsigned char)s[j]) || s[j] == '_'))
      j++;
  }
  if (j < len && (s[j] == 'e' || s[j] == 'E')) {
    size_t k = j + 1;
    if (k < len && (s[k] == '+' || s[k] == '-'))
      k++;
    if (k < len && isdigit((unsigned char)s[k])) {
      j = k;
      while (j < len && (isdigit((unsigned char)s[j]) || s[j] == '_'))
        j++;
    }
  }
  while (j < len && (s[j] == 'u' || s[j] == 'U' || s[j] == 'l' || s[j] == 'L' ||
                     s[j] == 'f' || s[j] == 'F'))
    j++;
  return j;
}

static int flush_plain(MmdocBuf *out, const char *s, size_t start, size_t end) {
  if (end <= start)
    return 0;
  return mmdoc_buf_append_html_escaped(out, s + start, end - start, false);
}

/* ---- Nix highlighter ---- */

static int highlight_nix(MmdocBuf *out, const char *s, size_t len) {
  static const char *const kw[] = {"rec",     "with",   "let",  "in",
                                   "inherit", "assert", "if",   "else",
                                   "then",    "or",     nullptr};
  static const char *const lit[] = {"true", "false", "null", nullptr};
  static const char *const bi[] = {
      "import",      "builtins",   "derivation", "fetchurl", "fetchTarball",
      "fetchGit",    "toString",   "map",        "filter",   "throw",
      "abort",       "baseNameOf", "dirOf",      "isNull",   "removeAttrs",
      "placeholder", nullptr};
  size_t i = 0;
  size_t plain = 0;
  while (i < len) {
    char c = s[i];
    /* Line comment # ... */
    if (c == '#') {
      if (flush_plain(out, s, plain, i) != 0)
        return -1;
      size_t j = i + 1;
      while (j < len && s[j] != '\n')
        j++;
      if (emit_span(out, "hljs-comment", s + i, j - i) != 0)
        return -1;
      i = plain = j;
      continue;
    }
    /* Block comment */
    if (c == '/' && i + 1 < len && s[i + 1] == '*') {
      if (flush_plain(out, s, plain, i) != 0)
        return -1;
      size_t j = i + 2;
      while (j + 1 < len && !(s[j] == '*' && s[j + 1] == '/'))
        j++;
      j = (j + 1 < len) ? j + 2 : len;
      if (emit_span(out, "hljs-comment", s + i, j - i) != 0)
        return -1;
      i = plain = j;
      continue;
    }
    /* Indented multiline string '' ... '' */
    if (c == '\'' && i + 1 < len && s[i + 1] == '\'') {
      if (flush_plain(out, s, plain, i) != 0)
        return -1;
      size_t j = i + 2;
      while (j < len) {
        if (s[j] == '\'' && j + 1 < len && s[j + 1] == '\'') {
          if (j + 2 < len &&
              (s[j + 2] == '\'' || s[j + 2] == '$' || s[j + 2] == '\\')) {
            j += 3;
            continue;
          }
          j += 2;
          break;
        }
        j++;
      }
      if (emit_span(out, "hljs-string", s + i, j - i) != 0)
        return -1;
      i = plain = j;
      continue;
    }
    /* Double-quoted string */
    if (c == '"') {
      if (flush_plain(out, s, plain, i) != 0)
        return -1;
      size_t j = scan_quoted(s, len, i, '"', true);
      if (emit_span(out, "hljs-string", s + i, j - i) != 0)
        return -1;
      i = plain = j;
      continue;
    }
    /* Angle-bracket channel path <nixpkgs> */
    if (c == '<' && i + 1 < len && is_ident_start((unsigned char)s[i + 1])) {
      size_t j = i + 1;
      while (j < len && (isalnum((unsigned char)s[j]) || s[j] == '_' ||
                         s[j] == '-' || s[j] == '.' || s[j] == '/'))
        j++;
      if (j < len && s[j] == '>') {
        if (flush_plain(out, s, plain, i) != 0)
          return -1;
        j++;
        if (emit_span(out, "hljs-string", s + i, j - i) != 0)
          return -1;
        i = plain = j;
        continue;
      }
    }
    /* Numbers */
    if (isdigit((unsigned char)c) &&
        (i == 0 || (!is_ident_cont((unsigned char)s[i - 1]) &&
                    s[i - 1] != '-' && s[i - 1] != '.'))) {
      if (flush_plain(out, s, plain, i) != 0)
        return -1;
      size_t j = scan_number(s, len, i);
      if (emit_span(out, "hljs-number", s + i, j - i) != 0)
        return -1;
      i = plain = j;
      continue;
    }
    /* Identifiers / keywords / attrs */
    if (is_ident_start((unsigned char)c)) {
      size_t j = i + 1;
      while (j < len && (is_ident_cont((unsigned char)s[j]) || s[j] == '-' ||
                         s[j] == '\''))
        j++;
      size_t wlen = j - i;
      const char *cls = nullptr;
      if (word_in_list(s + i, wlen, kw))
        cls = "hljs-keyword";
      else if (word_in_list(s + i, wlen, lit))
        cls = "hljs-literal";
      else if (word_in_list(s + i, wlen, bi))
        cls = "hljs-built_in";
      else {
        size_t k = j;
        while (k < len && (s[k] == ' ' || s[k] == '\t'))
          k++;
        if (k < len && s[k] == '=' && (k + 1 >= len || s[k + 1] != '='))
          cls = "hljs-attr";
      }
      if (cls != nullptr) {
        if (flush_plain(out, s, plain, i) != 0 ||
            emit_span(out, cls, s + i, wlen) != 0)
          return -1;
        plain = j;
      }
      i = j;
      continue;
    }
    i++;
  }
  return flush_plain(out, s, plain, len);
}

/* ---- Shell / Console highlighter ---- */

static int highlight_shell(MmdocBuf *out, const char *s, size_t len) {
  static const char *const kw[] = {
      "if",       "then",     "else",       "elif",     "fi",      "for",
      "in",       "do",       "done",       "while",    "until",   "case",
      "esac",     "function", "select",     "return",   "exit",    "break",
      "continue", "local",    "export",     "readonly", "declare", "typeset",
      "unset",    "shift",    "trap",       "eval",     "exec",    "source",
      "FROM",     "RUN",      "CMD",        "COPY",     "ADD",     "ENV",
      "WORKDIR",  "EXPOSE",   "ENTRYPOINT", "ARG",      nullptr};
  static const char *const lit[] = {"true", "false", nullptr};
  static const char *const bi[] = {"echo", "printf", "cd",   "pwd", "test",
                                   "set",  "read",   "sudo", "git", "nix",
                                   "curl", "mkdir",  "rm",   "cp",  "mv",
                                   "cat",  "grep",   "sed",  "awk", nullptr};
  size_t i = 0;
  size_t plain = 0;
  bool at_line_start = true;
  while (i < len) {
    char c = s[i];
    if (at_line_start) {
      at_line_start = false;
      /* Prompt marker: "$ ", "# " (only when not a comment like "# foo" if
       * preceded by nothing? Keep "$ " and "nix-repl> " as hljs-meta prompt) */
      if (c == '$' && i + 1 < len && s[i + 1] == ' ') {
        if (flush_plain(out, s, plain, i) != 0 ||
            emit_span(out, "hljs-meta", s + i, 2) != 0)
          return -1;
        i = plain = i + 2;
        continue;
      }
      if (i + 10 <= len && memcmp(s + i, "nix-repl> ", 10) == 0) {
        if (flush_plain(out, s, plain, i) != 0 ||
            emit_span(out, "hljs-meta", s + i, 10) != 0)
          return -1;
        i = plain = i + 10;
        continue;
      }
    }
    if (c == '\n') {
      at_line_start = true;
      i++;
      continue;
    }
    /* Comment # ... */
    if (c == '#' && (i == 0 || s[i - 1] == ' ' || s[i - 1] == '\t' ||
                     s[i - 1] == '\n' || s[i - 1] == ';')) {
      if (flush_plain(out, s, plain, i) != 0)
        return -1;
      size_t j = i + 1;
      while (j < len && s[j] != '\n')
        j++;
      if (emit_span(out, "hljs-comment", s + i, j - i) != 0)
        return -1;
      i = plain = j;
      continue;
    }
    /* Strings */
    if (c == '\'' || c == '"') {
      if (flush_plain(out, s, plain, i) != 0)
        return -1;
      size_t j = i + 1;
      if (c == '\'') {
        while (j < len && s[j] != '\'')
          j++;
        if (j < len)
          j++;
      } else {
        j = scan_quoted(s, len, i, '"', true);
      }
      if (emit_span(out, "hljs-string", s + i, j - i) != 0)
        return -1;
      i = plain = j;
      continue;
    }
    /* Variables $VAR or ${VAR} or $(VAR) */
    if (c == '$' && i + 1 < len &&
        (is_ident_start((unsigned char)s[i + 1]) || s[i + 1] == '{' ||
         s[i + 1] == '(')) {
      size_t j = i + 1;
      if (s[j] == '{' || s[j] == '(') {
        char close_c = s[j] == '{' ? '}' : ')';
        j++;
        while (j < len && s[j] != close_c && s[j] != '\n')
          j++;
        if (j < len && s[j] == close_c)
          j++;
      } else {
        while (j < len && is_ident_cont((unsigned char)s[j]))
          j++;
      }
      if (flush_plain(out, s, plain, i) != 0 ||
          emit_span(out, "hljs-variable", s + i, j - i) != 0)
        return -1;
      i = plain = j;
      continue;
    }
    if (is_ident_start((unsigned char)c) &&
        (i == 0 || (!is_ident_cont((unsigned char)s[i - 1]) &&
                    s[i - 1] != '-' && s[i - 1] != '/' && s[i - 1] != '.'))) {
      size_t j = i + 1;
      while (j < len && (is_ident_cont((unsigned char)s[j]) || s[j] == '-'))
        j++;
      const char *cls = nullptr;
      if (word_in_list(s + i, j - i, kw))
        cls = "hljs-keyword";
      else if (word_in_list(s + i, j - i, lit))
        cls = "hljs-literal";
      else if (word_in_list(s + i, j - i, bi))
        cls = "hljs-built_in";
      if (cls != nullptr) {
        if (flush_plain(out, s, plain, i) != 0 ||
            emit_span(out, cls, s + i, j - i) != 0)
          return -1;
        plain = j;
      }
      i = j;
      continue;
    }
    i++;
  }
  return flush_plain(out, s, plain, len);
}

/* ---- C / C++ / Rust / Go / JS / TS / Java / Python / Ruby / SQL / Haskell
 * ---- */

static int highlight_generic(MmdocBuf *out, const char *s, size_t len,
                             HlLang lang) {
  static const char *const kw_c[] = {
      "auto",       "break",    "case",      "char",     "const",
      "constexpr",  "continue", "default",   "do",       "double",
      "else",       "enum",     "extern",    "float",    "for",
      "goto",       "if",       "inline",    "int",      "long",
      "register",   "restrict", "return",    "short",    "signed",
      "sizeof",     "static",   "struct",    "switch",   "typedef",
      "union",      "unsigned", "void",      "volatile", "while",
      "bool",       "class",    "namespace", "template", "typename",
      "public",     "private",  "protected", "virtual",  "override",
      "new",        "delete",   "try",       "catch",    "throw",
      "fn",         "let",      "mut",       "pub",      "impl",
      "trait",      "match",    "use",       "mod",      "crate",
      "where",      "unsafe",   "async",     "await",    "loop",
      "move",       "ref",      "type",      "func",     "package",
      "import",     "defer",    "go",        "chan",     "select",
      "interface",  "map",      "range",     "var",      "function",
      "export",     "from",     "of",        "in",       "extends",
      "implements", "finally",  "yield",     "typeof",   "instanceof",
      nullptr};
  static const char *const kw_py[] = {
      "def",     "class",    "if",      "elif",  "else",   "for",    "while",
      "break",   "continue", "return",  "yield", "import", "from",   "as",
      "try",     "except",   "finally", "raise", "with",   "pass",   "lambda",
      "and",     "or",       "not",     "in",    "is",     "global", "nonlocal",
      "assert",  "del",      "async",   "await", "end",    "do",     "module",
      "require", "unless",   "until",   "begin", "rescue", "ensure", "sub",
      "my",      "our",      "use",     nullptr};
  static const char *const kw_sql[] = {
      "SELECT",  "FROM",  "WHERE",   "INSERT",     "INTO",  "VALUES",
      "UPDATE",  "SET",   "DELETE",  "CREATE",     "TABLE", "DROP",
      "ALTER",   "INDEX", "JOIN",    "LEFT",       "RIGHT", "INNER",
      "OUTER",   "ON",    "AS",      "AND",        "OR",    "NOT",
      "IN",      "IS",    "NULL",    "ORDER",      "BY",    "GROUP",
      "HAVING",  "LIMIT", "OFFSET",  "DISTINCT",   "UNION", "ALL",
      "PRIMARY", "KEY",   "FOREIGN", "REFERENCES", "CASE",  "WHEN",
      "THEN",    "ELSE",  "END",     nullptr};
  static const char *const kw_hs[] = {
      "module",   "import",   "qualified", "as",     "hiding",  "where",
      "let",      "in",       "do",        "case",   "of",      "if",
      "then",     "else",     "data",      "type",   "newtype", "class",
      "instance", "deriving", "infix",     "infixl", "infixr",  "local",
      "function", "end",      "for",       "while",  "repeat",  "until",
      "return",   "and",      "or",        "not",    nullptr};
  static const char *const lit[] = {
      "true",  "false",     "null", "nullptr", "NULL", "nil",  "None", "True",
      "False", "undefined", "NaN",  "self",    "Self", "this", nullptr};
  static const char *const bi[] = {
      "size_t",  "uint8_t", "uint16_t", "uint32_t", "uint64_t", "int32_t",
      "int64_t", "usize",   "isize",    "u8",       "u16",      "u32",
      "u64",     "i32",     "i64",      "f32",      "f64",      "str",
      "String",  "Option",  "Result",   "Vec",      "print",    "len",
      "range",   "error",   "string",   "console",  nullptr};

  bool hash_comment = (lang == HL_PYTHON);
  bool slash_comment = (lang == HL_C_LIKE);
  bool dash_comment = (lang == HL_SQL || lang == HL_HASKELL);
  bool c_preproc = (lang == HL_C_LIKE);
  const char *const *kws = lang == HL_PYTHON    ? kw_py
                           : lang == HL_SQL     ? kw_sql
                           : lang == HL_HASKELL ? kw_hs
                                                : kw_c;

  size_t i = 0;
  size_t plain = 0;
  while (i < len) {
    char c = s[i];
    /* Line comments */
    if ((slash_comment && c == '/' && i + 1 < len && s[i + 1] == '/') ||
        (hash_comment && c == '#') ||
        (dash_comment && c == '-' && i + 1 < len && s[i + 1] == '-')) {
      if (flush_plain(out, s, plain, i) != 0)
        return -1;
      size_t j = i + 1;
      while (j < len && s[j] != '\n')
        j++;
      if (emit_span(out, "hljs-comment", s + i, j - i) != 0)
        return -1;
      i = plain = j;
      continue;
    }
    /* Block comments */
    if ((slash_comment || lang == HL_SQL) && c == '/' && i + 1 < len &&
        s[i + 1] == '*') {
      if (flush_plain(out, s, plain, i) != 0)
        return -1;
      size_t j = i + 2;
      while (j + 1 < len && !(s[j] == '*' && s[j + 1] == '/'))
        j++;
      j = (j + 1 < len) ? j + 2 : len;
      if (emit_span(out, "hljs-comment", s + i, j - i) != 0)
        return -1;
      i = plain = j;
      continue;
    }
    /* C preprocessor directives (#include, #define, etc.) */
    if (c_preproc && c == '#' &&
        (i == 0 || s[i - 1] == '\n' || s[i - 1] == ' ' || s[i - 1] == '\t')) {
      size_t k = i + 1;
      while (k < len && (s[k] == ' ' || s[k] == '\t'))
        k++;
      if (k < len && (isalpha((unsigned char)s[k]) || s[k] == '[')) {
        if (flush_plain(out, s, plain, i) != 0)
          return -1;
        size_t j = i + 1;
        while (j < len && s[j] != '\n')
          j++;
        if (emit_span(out, "hljs-meta", s + i, j - i) != 0)
          return -1;
        i = plain = j;
        continue;
      }
    }
    /* Strings */
    if (c == '"' || c == '\'' || (lang == HL_C_LIKE && c == '`')) {
      if (flush_plain(out, s, plain, i) != 0)
        return -1;
      size_t j = scan_quoted(s, len, i, c, c == '`');
      if (emit_span(out, "hljs-string", s + i, j - i) != 0)
        return -1;
      i = plain = j;
      continue;
    }
    /* Numbers */
    if (isdigit((unsigned char)c) &&
        (i == 0 || !is_ident_cont((unsigned char)s[i - 1]))) {
      if (flush_plain(out, s, plain, i) != 0)
        return -1;
      size_t j = scan_number(s, len, i);
      if (emit_span(out, "hljs-number", s + i, j - i) != 0)
        return -1;
      i = plain = j;
      continue;
    }
    /* Identifiers */
    if (is_ident_start((unsigned char)c)) {
      size_t j = i + 1;
      while (j < len && is_ident_cont((unsigned char)s[j]))
        j++;
      const char *cls = nullptr;
      if (lang == HL_SQL ? word_in_list_ci(s + i, j - i, kws)
                         : word_in_list(s + i, j - i, kws))
        cls = "hljs-keyword";
      else if (word_in_list(s + i, j - i, lit))
        cls = "hljs-literal";
      else if (word_in_list(s + i, j - i, bi))
        cls = "hljs-built_in";
      if (cls != nullptr) {
        if (flush_plain(out, s, plain, i) != 0 ||
            emit_span(out, cls, s + i, j - i) != 0)
          return -1;
        plain = j;
      }
      i = j;
      continue;
    }
    i++;
  }
  return flush_plain(out, s, plain, len);
}

/* ---- JSON highlighter ---- */

static int highlight_json(MmdocBuf *out, const char *s, size_t len) {
  static const char *const lit[] = {"true", "false", "null", nullptr};
  size_t i = 0;
  size_t plain = 0;
  while (i < len) {
    char c = s[i];
    if (c == '/' && i + 1 < len && s[i + 1] == '/') {
      if (flush_plain(out, s, plain, i) != 0)
        return -1;
      size_t j = i + 2;
      while (j < len && s[j] != '\n')
        j++;
      if (emit_span(out, "hljs-comment", s + i, j - i) != 0)
        return -1;
      i = plain = j;
      continue;
    }
    if (c == '"') {
      if (flush_plain(out, s, plain, i) != 0)
        return -1;
      size_t j = scan_quoted(s, len, i, '"', false);
      size_t k = j;
      while (k < len && (s[k] == ' ' || s[k] == '\t'))
        k++;
      const char *cls = (k < len && s[k] == ':') ? "hljs-attr" : "hljs-string";
      if (emit_span(out, cls, s + i, j - i) != 0)
        return -1;
      i = plain = j;
      continue;
    }
    if (isdigit((unsigned char)c) ||
        (c == '-' && i + 1 < len && isdigit((unsigned char)s[i + 1]))) {
      if (flush_plain(out, s, plain, i) != 0)
        return -1;
      size_t j = scan_number(s, len, c == '-' ? i + 1 : i);
      if (emit_span(out, "hljs-number", s + i, j - i) != 0)
        return -1;
      i = plain = j;
      continue;
    }
    if (is_ident_start((unsigned char)c)) {
      size_t j = i + 1;
      while (j < len && is_ident_cont((unsigned char)s[j]))
        j++;
      if (word_in_list(s + i, j - i, lit)) {
        if (flush_plain(out, s, plain, i) != 0 ||
            emit_span(out, "hljs-literal", s + i, j - i) != 0)
          return -1;
        plain = j;
      }
      i = j;
      continue;
    }
    i++;
  }
  return flush_plain(out, s, plain, len);
}

/* ---- YAML / TOML / INI highlighter ---- */

static int highlight_config(MmdocBuf *out, const char *s, size_t len,
                            bool is_toml) {
  static const char *const lit[] = {"true", "false", "null",
                                    "yes",  "no",    nullptr};
  size_t i = 0;
  size_t plain = 0;
  bool at_line_start = true;
  while (i < len) {
    char c = s[i];
    if (c == '\n') {
      at_line_start = true;
      i++;
      continue;
    }
    if (at_line_start && (c == ' ' || c == '\t' || c == '-')) {
      i++;
      continue;
    }
    if (c == '#' || (is_toml && c == ';')) {
      if (flush_plain(out, s, plain, i) != 0)
        return -1;
      size_t j = i + 1;
      while (j < len && s[j] != '\n')
        j++;
      if (emit_span(out, "hljs-comment", s + i, j - i) != 0)
        return -1;
      i = plain = j;
      at_line_start = false;
      continue;
    }
    if (at_line_start && is_toml && c == '[') {
      size_t j = i + 1;
      while (j < len && s[j] != ']' && s[j] != '\n')
        j++;
      if (j < len && s[j] == ']') {
        j++;
        if (j < len && s[j] == ']')
          j++;
        if (flush_plain(out, s, plain, i) != 0 ||
            emit_span(out, "hljs-section", s + i, j - i) != 0)
          return -1;
        i = plain = j;
        at_line_start = false;
        continue;
      }
    }
    if (at_line_start && is_ident_start((unsigned char)c)) {
      size_t j = i + 1;
      while (j < len &&
             (is_ident_cont((unsigned char)s[j]) || s[j] == '-' || s[j] == '.'))
        j++;
      size_t k = j;
      while (k < len && (s[k] == ' ' || s[k] == '\t'))
        k++;
      if (k < len && ((!is_toml && s[k] == ':') || (is_toml && s[k] == '='))) {
        if (flush_plain(out, s, plain, i) != 0 ||
            emit_span(out, "hljs-attr", s + i, j - i) != 0)
          return -1;
        i = plain = j;
        at_line_start = false;
        continue;
      }
    }
    at_line_start = false;
    if (c == '"' || c == '\'') {
      if (flush_plain(out, s, plain, i) != 0)
        return -1;
      size_t j = scan_quoted(s, len, i, c, false);
      if (emit_span(out, "hljs-string", s + i, j - i) != 0)
        return -1;
      i = plain = j;
      continue;
    }
    if (isdigit((unsigned char)c) &&
        (i == 0 || !is_ident_cont((unsigned char)s[i - 1]))) {
      if (flush_plain(out, s, plain, i) != 0)
        return -1;
      size_t j = scan_number(s, len, i);
      if (emit_span(out, "hljs-number", s + i, j - i) != 0)
        return -1;
      i = plain = j;
      continue;
    }
    if (is_ident_start((unsigned char)c)) {
      size_t j = i + 1;
      while (j < len && is_ident_cont((unsigned char)s[j]))
        j++;
      if (word_in_list(s + i, j - i, lit)) {
        if (flush_plain(out, s, plain, i) != 0 ||
            emit_span(out, "hljs-literal", s + i, j - i) != 0)
          return -1;
        plain = j;
      }
      i = j;
      continue;
    }
    i++;
  }
  return flush_plain(out, s, plain, len);
}

/* ---- XML / HTML highlighter ---- */

static int highlight_xml(MmdocBuf *out, const char *s, size_t len) {
  size_t i = 0;
  size_t plain = 0;
  while (i < len) {
    if (s[i] != '<') {
      i++;
      continue;
    }
    if (i + 4 <= len && memcmp(s + i, "<!--", 4) == 0) {
      if (flush_plain(out, s, plain, i) != 0)
        return -1;
      size_t j = i + 4;
      while (j + 2 < len &&
             !(s[j] == '-' && s[j + 1] == '-' && s[j + 2] == '>'))
        j++;
      j = (j + 2 < len) ? j + 3 : len;
      if (emit_span(out, "hljs-comment", s + i, j - i) != 0)
        return -1;
      i = plain = j;
      continue;
    }
    if (i + 1 < len && (s[i + 1] == '!' || s[i + 1] == '?')) {
      if (flush_plain(out, s, plain, i) != 0)
        return -1;
      size_t j = i + 2;
      while (j < len && s[j] != '>')
        j++;
      if (j < len)
        j++;
      if (emit_span(out, "hljs-meta", s + i, j - i) != 0)
        return -1;
      i = plain = j;
      continue;
    }
    if (i + 1 < len && (isalpha((unsigned char)s[i + 1]) || s[i + 1] == '/')) {
      if (flush_plain(out, s, plain, i) != 0)
        return -1;
      size_t j = i + 1;
      if (mmdoc_buf_append(out, "<span class=\"hljs-tag\">&lt;", 27) != 0)
        return -1;
      if (s[j] == '/') {
        if (mmdoc_buf_append(out, "/", 1) != 0)
          return -1;
        j++;
      }
      size_t ns = j;
      while (j < len && (isalnum((unsigned char)s[j]) || s[j] == '-' ||
                         s[j] == ':' || s[j] == '_'))
        j++;
      if (j > ns && emit_span(out, "hljs-name", s + ns, j - ns) != 0)
        return -1;
      while (j < len && s[j] != '>') {
        if (s[j] == '"' || s[j] == '\'') {
          size_t qs = j;
          j = scan_quoted(s, len, j, s[j], true);
          if (emit_span(out, "hljs-string", s + qs, j - qs) != 0)
            return -1;
        } else if (isalpha((unsigned char)s[j])) {
          size_t as = j;
          while (j < len && (isalnum((unsigned char)s[j]) || s[j] == '-' ||
                             s[j] == ':' || s[j] == '_'))
            j++;
          if (emit_span(out, "hljs-attr", s + as, j - as) != 0)
            return -1;
        } else {
          if (mmdoc_buf_append_html_escaped(out, s + j, 1, false) != 0)
            return -1;
          j++;
        }
      }
      if (j < len && s[j] == '>') {
        if (mmdoc_buf_append(out, "&gt;", 4) != 0)
          return -1;
        j++;
      }
      if (mmdoc_buf_append(out, "</span>", 7) != 0)
        return -1;
      i = plain = j;
      continue;
    }
    i++;
  }
  return flush_plain(out, s, plain, len);
}

/* ---- CSS highlighter ---- */

static int highlight_css(MmdocBuf *out, const char *s, size_t len) {
  size_t i = 0;
  size_t plain = 0;
  while (i < len) {
    char c = s[i];
    if (c == '/' && i + 1 < len && s[i + 1] == '*') {
      if (flush_plain(out, s, plain, i) != 0)
        return -1;
      size_t j = i + 2;
      while (j + 1 < len && !(s[j] == '*' && s[j + 1] == '/'))
        j++;
      j = (j + 1 < len) ? j + 2 : len;
      if (emit_span(out, "hljs-comment", s + i, j - i) != 0)
        return -1;
      i = plain = j;
      continue;
    }
    if (c == '"' || c == '\'') {
      if (flush_plain(out, s, plain, i) != 0)
        return -1;
      size_t j = scan_quoted(s, len, i, c, false);
      if (emit_span(out, "hljs-string", s + i, j - i) != 0)
        return -1;
      i = plain = j;
      continue;
    }
    if (c == '@' && i + 1 < len && isalpha((unsigned char)s[i + 1])) {
      if (flush_plain(out, s, plain, i) != 0)
        return -1;
      size_t j = i + 1;
      while (j < len && (isalnum((unsigned char)s[j]) || s[j] == '-'))
        j++;
      if (emit_span(out, "hljs-keyword", s + i, j - i) != 0)
        return -1;
      i = plain = j;
      continue;
    }
    i++;
  }
  return flush_plain(out, s, plain, len);
}

/* ---- Diff / Markdown line-based highlighters ---- */

static int highlight_diff(MmdocBuf *out, const char *s, size_t len) {
  size_t i = 0;
  while (i < len) {
    size_t j = i;
    while (j < len && s[j] != '\n')
      j++;
    size_t line_end = j;
    const char *cls = nullptr;
    if (line_end > i) {
      if ((line_end - i >= 3 &&
           (memcmp(s + i, "+++", 3) == 0 || memcmp(s + i, "---", 3) == 0)) ||
          (line_end - i >= 2 && memcmp(s + i, "@@", 2) == 0))
        cls = "hljs-meta";
      else if (s[i] == '+')
        cls = "hljs-addition";
      else if (s[i] == '-')
        cls = "hljs-deletion";
    }
    if (cls != nullptr) {
      if (emit_span(out, cls, s + i, line_end - i) != 0)
        return -1;
    } else if (mmdoc_buf_append_html_escaped(out, s + i, line_end - i, false) !=
               0) {
      return -1;
    }
    if (j < len && s[j] == '\n') {
      if (mmdoc_buf_append(out, "\n", 1) != 0)
        return -1;
      j++;
    }
    i = j;
  }
  return 0;
}

static int highlight_markdown(MmdocBuf *out, const char *s, size_t len) {
  size_t i = 0;
  while (i < len) {
    size_t j = i;
    while (j < len && s[j] != '\n')
      j++;
    if (j > i && s[i] == '#') {
      if (emit_span(out, "hljs-section", s + i, j - i) != 0)
        return -1;
    } else if (mmdoc_buf_append_html_escaped(out, s + i, j - i, false) != 0) {
      return -1;
    }
    if (j < len && s[j] == '\n') {
      if (mmdoc_buf_append(out, "\n", 1) != 0)
        return -1;
      j++;
    }
    i = j;
  }
  return 0;
}

int mmdoc_highlight_code(MmdocBuf *out, const char *lang, size_t lang_len,
                         const char *code, size_t code_len) {
  if (code_len == 0)
    return 0;
  HlLang hl = classify_lang(lang, lang_len);
  switch (hl) {
  case HL_NIX:
    return highlight_nix(out, code, code_len);
  case HL_SHELL:
    return highlight_shell(out, code, code_len);
  case HL_C_LIKE:
  case HL_PYTHON:
  case HL_SQL:
  case HL_HASKELL:
    return highlight_generic(out, code, code_len, hl);
  case HL_JSON:
    return highlight_json(out, code, code_len);
  case HL_YAML:
    return highlight_config(out, code, code_len, false);
  case HL_TOML:
    return highlight_config(out, code, code_len, true);
  case HL_XML:
    return highlight_xml(out, code, code_len);
  case HL_CSS:
    return highlight_css(out, code, code_len);
  case HL_DIFF:
    return highlight_diff(out, code, code_len);
  case HL_MARKDOWN:
    return highlight_markdown(out, code, code_len);
  case HL_PLAIN:
  default:
    return mmdoc_buf_append_html_escaped(out, code, code_len, false);
  }
}
