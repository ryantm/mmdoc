/* SPDX-License-Identifier: CC0-1.0 */
#include "single.h"
#include "files.h"
#include "html.h"
#include "mkdir_p.h"
#include "render.h"
#include <stdlib.h>

static int write_single_header(FILE *index_file, Inputs inputs,
                               const MdDoc *toc_doc,
                               AnchorLocationArray anchor_locations) {
  if (html_write_head_start(index_file, nullptr, inputs.project_name,
                            " documentation") != 0 ||
      html_css(index_file) != 0 || fputs("    <title>", index_file) == EOF ||
      html_write_escaped(index_file, inputs.project_name) != 0 ||
      fputs("</title>\n", index_file) == EOF ||
      html_write_body_nav_start(index_file, nullptr, false) != 0 ||
      html_write_sidebar_start(index_file) != 0)
    return -1;

  int toc_rc = toc_doc != nullptr
                   ? mmdoc_render_toc_single_from_doc(
                         toc_doc, inputs.toc_path, index_file, anchor_locations)
                   : mmdoc_render_toc_single(inputs.toc_path, index_file,
                                             anchor_locations);
  if (toc_rc != 0)
    return -1;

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

  if (write_single_header(stream->file, inputs, toc_doc, anchor_locations) !=
      0) {
    mmdoc_single_stream_abort(stream);
    return -1;
  }
  return 0;
}

int mmdoc_single_stream_write_chapter(MmdocSingleStream *stream,
                                      const MmdocBuf *single_html) {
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
