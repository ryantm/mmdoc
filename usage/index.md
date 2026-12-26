# Usage {#usage}

## toc.md

The cross-references in `toc.md` select the source files to publish and set their reading order.

## Reading the manual as Markdown {#agent-markdown}

The usual `mmdoc PROJECT SRC OUT` command writes `llms.txt` at the root of
`OUT/multi/`. An agent can read this index and follow a chapter link, such as
`usage/index.md`, to fetch just the relevant text. For the whole manual in one
request, fetch `llms-full.txt` from the same directory.

Both forms keep code examples, tables, and mmdoc's explicit `{#id}` anchors.
Cross-chapter links in individual chapters point to the corresponding Markdown
file. In the full manual they point to an anchor within that file.

When publishing from a branch on GitHub Pages, add an empty `.nojekyll` file
at the published root so Pages serves the Markdown chapters at their original URLs.

## Extensions beyond CommonMark

In order to be useful for Documentation, it uses several CommonMark extensions available in GitHub-flavored Markdown and [Pandoc](https://pandoc.org/).

- Cross references

  Made with:

  ``` text
  # Heading {#heading-anchor-id}
  [inline]{#inline-anchor-id}
  ```

  Referenced with:

  ``` text
  [heading](#heading-anchor-id)
  [inline](#inline-anchor-id)
  ```

- GitHub tables

  ``` text
  | foo | bar |
  | --- | --- |
  | baz | bim |
  ```

- Admonitions

  ``` text
  ::: warning
  this is your last warning
  :::
  ```

  ::: warning
  this is your last warning
  :::

  ``` text
  ::: {.example #anchor}
  this is your last warning
  :::
  ```

  ::: {.example #anchor}
  this is your last warning
  :::

- Definition lists

  ``` text
  term 1
  
  : definition 1
  
  term 2
  
  : definition 2
  ```

- Math (TeX / MathJax), pre-rendered to native HTML5 MathML at build time with zero browser math JavaScript:

  ```` text
  Inline math like $e^{i\pi} + 1 = 0$ (or $`a_1 + b_2`$, or \\(\alpha + \beta\\)) stays inline, while currency like $5 and $10 stays plain text.
  
  $$
  \int_0^\infty e^{-x^2}\,dx = \frac{\sqrt{\pi}}{2}
  $$
  
  ```math
  |x| = \begin{cases}
    x  & \text{if } x \ge 0 \\
    -x & \text{if } x < 0
  \end{cases}
  ```
  ````

  Inline math like $e^{i\pi} + 1 = 0$ stays inline, while currency like $5 and $10 stays plain text.

  $$
  \int_0^\infty e^{-x^2}\,dx = \frac{\sqrt{\pi}}{2}
  $$

  ``` math
  |x| = \begin{cases}
    x  & \text{if } x \ge 0 \\
    -x & \text{if } x < 0
  \end{cases}
  ```

## Output & CLI contract

- The first anchor referenced in `toc.md` becomes the root page (`OUT/multi/index.html` and `OUT/multi/index.md`). Every other chapter is written to `OUT/multi/<relative-path-without-extensions>/index.html` and `index.md`.
- `OUT/single/index.html` contains the entire manual in one self-contained HTML file (with CSS and JavaScript inlined).
- Output is deterministic across runs.
- Normal builds write nothing to standard output; all warnings and errors are written to standard error, and errors exit with status `1`.

## Generated interface

The table of contents, search, theme, and chapter navigation controls are
available from the top navigation bar. Press `/` or
<kbd>Control</kbd>/<kbd>Command</kbd>+<kbd>K</kbd> to open search, then use
the up and down arrow keys to cycle through results. Outside interactive
controls, the left and right arrow keys (`ArrowLeft` / `ArrowRight`) move
between chapters. A skip link appears when focused so keyboard users can move
directly to the main content. Long nested lists in the sidebar table of
contents auto-collapse and remember each entry's collapsed state in
`localStorage` across refreshes and chapter navigation.
