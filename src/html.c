/* SPDX-License-Identifier: CC0-1.0 */
#include "html.h"
#include "asset.h"
#include "fast_scan.h"
#include <stdlib.h>
#include <string.h>

static const char *html_escape_entity(char c, size_t *len) {
  switch (c) {
  case '&':
    *len = 5;
    return "&amp;";
  case '<':
    *len = 4;
    return "&lt;";
  case '>':
    *len = 4;
    return "&gt;";
  case '\'':
    *len = 5;
    return "&#39;";
  case '"':
    *len = 6;
    return "&quot;";
  default:
    return nullptr;
  }
}

int html_write_escaped(FILE *file, const char *text) {
  size_t len = strlen(text);
  size_t pos = 0;
  while (pos < len) {
    size_t clean = mmdoc_scan_html_clean(text + pos, len - pos, true);
    if (clean > 0 && fwrite(text + pos, 1, clean, file) != clean)
      return -1;
    pos += clean;
    if (pos < len) {
      size_t entity_len = 0;
      const char *entity = html_escape_entity(text[pos], &entity_len);
      if (entity == nullptr ||
          fwrite(entity, 1, entity_len, file) != entity_len)
        return -1;
      pos++;
    }
  }
  return 0;
}

char *mmdoc_url_encode_path(const char *path) {
  static constexpr char hex[] = "0123456789ABCDEF";
  size_t len = strlen(path);
  char *out = malloc(len * 3 + 1);
  if (out == nullptr)
    return nullptr;
  char *dst = out;
  for (const unsigned char *p = (const unsigned char *)path; *p != '\0'; p++) {
    unsigned char c = *p;
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_' ||
        c == '~' || c == '/') {
      *dst++ = (char)c;
    } else {
      *dst++ = '%';
      *dst++ = hex[c >> 4];
      *dst++ = hex[c & 0x0f];
    }
  }
  *dst = '\0';
  return out;
}

static int html_theme_init(FILE *file) {
  return fputs("    <script>\n"
               "      (() => {\n"
               "        let theme = null\n"
               "        try { theme = localStorage.getItem('theme') } catch "
               "(error) {}\n"
               "        if (theme !== 'light' && theme !== 'dark')\n"
               "          theme = window.matchMedia('(prefers-color-scheme: "
               "dark)').matches ? 'dark' : 'light'\n"
               "        document.documentElement.classList.add(theme + "
               "'-theme')\n"
               "        const ua = navigator.userAgent || ''\n"
               "        const isWebView = /;\\s*wv\\)|Twitter|FBAN|FBAV|"
               "Instagram|LinkedInApp|BytedanceWebview|musical_ly|Line\\/|"
               "MicroMessenger/i.test(ua) || (/(iPhone|iPad|iPod)/i.test(ua) "
               "&& /AppleWebKit/i.test(ua) && !/Safari\\//i.test(ua))\n"
               "        const fromX = /^https?:\\/\\/([a-z0-9-]+\\.)?(t\\.co|"
               "x\\.com|twitter\\.com)(\\/|$)/i.test(document.referrer || '')\n"
               "        let topNav = isWebView || fromX\n"
               "        try {\n"
               "          if (topNav) sessionStorage.setItem('mmdoc-top-nav', "
               "'1')\n"
               "          else if (sessionStorage.getItem('mmdoc-top-nav') === "
               "'1') topNav = true\n"
               "        } catch (error) {}\n"
               "        if (topNav) "
               "document.documentElement.classList.add('mobile-top-nav')\n"
               "      })()\n"
               "    </script>\n",
               file) == EOF
             ? -1
             : 0;
}

int html_write_head_start(FILE *file, const char *base_href, const char *desc,
                          const char *desc_suffix) {
  if (fputs("<!doctype html>\n"
            "<html lang='en'>\n"
            "  <head>\n",
            file) == EOF)
    return -1;
  if (base_href != nullptr &&
      (fputs("    <base href='", file) == EOF ||
       fputs(base_href, file) == EOF || fputs("'>\n", file) == EOF))
    return -1;
  if (fputs("    <meta charset='utf-8'>\n"
            "    <meta name='viewport' content='width=device-width, "
            "initial-scale=1.0, viewport-fit=cover'>\n",
            file) == EOF ||
      html_theme_init(file) != 0 ||
      fputs("    <meta name='description' content='", file) == EOF ||
      html_write_escaped(file, desc) != 0 ||
      (desc_suffix != nullptr && fputs(desc_suffix, file) == EOF) ||
      fputs("'>\n"
            "    <link rel='icon' href='favicon.svg'>\n",
            file) == EOF)
    return -1;
  return 0;
}

int html_write_body_nav_start(FILE *file, const char *skip_prefix,
                              bool with_search) {
  if (fputs("  </head>\n"
            "  <body>\n"
            "  <a class='skip-link' href='",
            file) == EOF ||
      (skip_prefix != nullptr && fputs(skip_prefix, file) == EOF) ||
      fputs("#main-content'>Skip to main content</a>\n"
            "  <input type='checkbox' id='sidebar-checkbox' aria-hidden='true' "
            "tabindex='-1' style='display: none;'>\n"
            "  <div class='body'>\n"
            "    <header class='nav-top-container'>\n"
            "    <nav class='nav-top' aria-label='Documentation controls'>\n"
            "      <button type='button' class='sidebar-toggle' "
            "title='Toggle table of contents' "
            "aria-label='Toggle table of contents' aria-controls='sidebar' "
            "aria-expanded='true'></button>",
            file) == EOF)
    return -1;
  if (with_search &&
      fputs("    <button type='button' class='search-toggle' "
            "title='Open search (/)' "
            "aria-label='Open search' aria-controls='search-panel' "
            "aria-expanded='false'></button>",
            file) == EOF)
    return -1;
  return fputs("    <button type='button' class='theme-toggle' "
               "title='Switch to dark theme' "
               "aria-label='Switch to dark theme' "
               "aria-pressed='false'></button>",
               file) == EOF
             ? -1
             : 0;
}

int html_write_sidebar_start(FILE *file) {
  return fputs("    </nav>\n"
               "    </header>\n"
               "    <nav id='sidebar' class='sidebar' "
               "aria-label='Table of contents'>\n",
               file) == EOF
             ? -1
             : 0;
}

int html_js(FILE *file) {
  if (fputs("<script>\n", file) == EOF)
    return -1;
  if (asset_write_to_file(file, ASSET_MMDOC_JS) != 0)
    return -1;
  return fputs("</script>\n", file) == EOF ? -1 : 0;
}

int html_css(FILE *file) {
  if (fputs("<style>\n", file) == EOF)
    return -1;
  if (asset_write_to_file(file, ASSET_MMDOC_CSS) != 0)
    return -1;
  return fputs("</style>\n", file) == EOF ? -1 : 0;
}
