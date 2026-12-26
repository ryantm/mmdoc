# Features {#features}

* No options.
* Fast and dependency-free: written in pure C23 with an in-tree linear-time Markdown engine and zero external runtime libraries.
* 100% compatible with the official [CommonMark 0.31.2](https://spec.commonmark.org/0.31.2/) specification test suite (all 652 test cases verified in `meson test`), plus documentation extensions for cross-reference anchors, GFM tables, admonitions, and definition lists.
* The HTML documents have zero-JavaScript build-time syntax highlighting across 22 languages powered by an in-tree linear-time SWAR/PDA lexer with compact HTML5 markup and WCAG AA+ light and dark palettes.
* Build-time TeX/MathJax math pre-rendering (`$...$`, `$$...$$`, `` $`...`$ ``, `\\(...\\)`, `\\[...\\]`, and fenced `math` blocks) compiled directly to native HTML5 MathML Core with zero browser math JavaScript and zero external dependencies.
* Nested sidebar table-of-contents entries automatically collapse when nested lists become long, with per-entry toggle controls and `localStorage` persistence across refreshes and chapter navigation.
* The multi-page HTML documents have full-text search via [fuse.js](https://fusejs.io/).
* The multi-page documents share cacheable style and script assets, while the single-page document is self-contained.
* The generated interface includes keyboard-operable controls, a skip link, labelled navigation, and light and dark themes.
