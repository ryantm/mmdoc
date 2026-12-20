/* SPDX-License-Identifier: CC0-1.0 */
#include "single.h"
#include "files.h"
#include "html.h"
#include "mkdir_p.h"
#include "render.h"
#include <stdlib.h>

static int write_single_header(FILE *index_file, Inputs inputs,
                               const MdDoc *toc_doc,
                               AnchorLocationArray anchor_locations,
                               bool *has_code_block) {
  if (fputs("<!doctype html>\n"
            "<html lang='en'>\n"
            "  <head>\n"
            "    <meta charset='utf-8'>\n"
            "    <meta name='viewport' content='width=device-width, "
            "initial-scale=1.0, viewport-fit=cover'>\n",
            index_file) == EOF ||
      html_theme_init(index_file) != 0 ||
      fputs("    <meta name='description' content='", index_file) == EOF ||
      html_write_escaped(index_file, inputs.project_name) != 0 ||
      fputs(" documentation'>\n"
            "    <link rel='icon' href='favicon.svg'>\n",
            index_file) == EOF ||
      html_css(index_file) != 0 || fputs("    <title>", index_file) == EOF ||
      html_write_escaped(index_file, inputs.project_name) != 0 ||
      fputs("</title>\n"
            "  </head>\n"
            "  <body>\n"
            "  <a class='skip-link' href='#main-content'>Skip to main "
            "content</a>\n"
            "  <input type='checkbox' id='sidebar-checkbox' aria-hidden='true' "
            "tabindex='-1' style='display: none;'>\n"
            "    <div class='body'>\n"
            "      <header class='nav-top-container'>\n"
            "    <nav class='nav-top' aria-label='Documentation controls'>\n"
            "      <button type='button' class='sidebar-toggle' "
            "title='Toggle table of contents' "
            "aria-label='Toggle table of contents' aria-controls='sidebar' "
            "aria-expanded='true'></button>"
            "    <button type='button' class='theme-toggle' "
            "title='Switch to dark theme' "
            "aria-label='Switch to dark theme' "
            "aria-pressed='false'></button>"
            "    </nav>\n"
            "    </header>\n"
            "    <nav id='sidebar' class='sidebar' "
            "aria-label='Table of contents'>\n",
            index_file) == EOF)
    return -1;

  int toc_code =
      toc_doc != nullptr
          ? mmdoc_render_toc_single_from_doc(toc_doc, inputs.toc_path,
                                             index_file, anchor_locations)
          : mmdoc_render_toc_single(inputs.toc_path, index_file,
                                    anchor_locations);
  if (toc_code < 0)
    return -1;
  *has_code_block = toc_code != 0;

  if (fputs("    </nav>\n"
            "    <section id='main'>\n"
            "      <div class='main-scroll'>\n"
            "        <main id='main-content' tabindex='-1'>\n",
            index_file) == EOF)
    return -1;
  return 0;
}

static int write_single_footer(FILE *index_file) {
  if (fputs("        </main>\n"
            "      </div>\n"
            "      </section>\n"
            "    </div>\n",
            index_file) == EOF ||
      html_js(index_file) != 0 ||
      fputs("  </body>\n"
            "</html>\n",
            index_file) == EOF)
    return -1;
  return 0;
}

static FILE *open_single_index(const char *out) {
  if (mkdir_p(out) != 0) {
    fprintf(stderr, "Error recursively making single directory %s\n", out);
    return nullptr;
  }
  char *index_path = mmdoc_file_path(out, "index.html");
  if (index_path == nullptr)
    return nullptr;
  FILE *index_file = fopen(index_path, "wb");
  free(index_path);
  return index_file;
}

int mmdoc_single_stream_open(MmdocSingleStream *stream, Inputs inputs,
                             const MdDoc *toc_doc,
                             AnchorLocationArray anchor_locations) {
  *stream = (MmdocSingleStream){};
  stream->file = open_single_index(inputs.out_single);
  if (stream->file == nullptr)
    return -1;
  stream->io_buf = malloc(65536);
  if (stream->io_buf != nullptr)
    setvbuf(stream->file, stream->io_buf, _IOFBF, 65536);

  if (write_single_header(stream->file, inputs, toc_doc, anchor_locations,
                          &stream->has_code_block) != 0) {
    mmdoc_single_stream_abort(stream);
    return -1;
  }
  return 0;
}

int mmdoc_single_stream_write_chapter(MmdocSingleStream *stream,
                                      const MmdocBuf *single_html,
                                      bool has_code_block) {
  if (stream->failed || stream->file == nullptr)
    return -1;
  if (single_html->len > 0) {
    if (fputs("<div class='mmdoc-chapter'>\n", stream->file) == EOF ||
        fwrite(single_html->data, 1, single_html->len, stream->file) !=
            single_html->len ||
        fputs("</div>\n", stream->file) == EOF) {
      stream->failed = true;
      return -1;
    }
  }
  stream->has_code_block = stream->has_code_block || has_code_block;
  return 0;
}

int mmdoc_single_stream_finish(MmdocSingleStream *stream) {
  if (stream->file == nullptr)
    return -1;
  bool failed = stream->failed;
  if (!failed && write_single_footer(stream->file) != 0)
    failed = true;
  if (ferror(stream->file))
    failed = true;
  if (fclose(stream->file) != 0)
    failed = true;
  free(stream->io_buf);
  *stream = (MmdocSingleStream){};
  return failed ? -1 : 0;
}

void mmdoc_single_stream_abort(MmdocSingleStream *stream) {
  if (stream->file != nullptr)
    fclose(stream->file);
  free(stream->io_buf);
  *stream = (MmdocSingleStream){};
}
