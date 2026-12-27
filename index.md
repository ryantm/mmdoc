# Introduction {#introduction}

> Minimal Markdown Documentation

Given a table of contents Markdown file, and some other Markdown files, generate:

- A single-page HTML document
- Multi-page HTML documents, with full-text search
- Markdown chapters, an index for agents, and a full manual in one text file

``` ShellSession
$ mmdoc project_name src_dir out_dir
```

For example:

``` ShellSession
$ mmdoc mmdoc doc out
```

takes a directory like

``` text
doc
├── contributing.md
├── features.md
├── install.md
├── introduction.md
├── license.md
├── toc.md
├── usage.md
└── users.md
```

and outputs

``` text
out
├── multi
│   ├── contributing
│   │   ├── index.html
│   │   └── index.md
│   ├── favicon.svg
│   ├── features
│   │   ├── index.html
│   │   └── index.md
│   ├── fuse.basic.min.<hash>.js
│   ├── index.html
│   ├── index.md
│   ├── install
│   │   ├── index.html
│   │   └── index.md
│   ├── license
│   │   ├── index.html
│   │   └── index.md
│   ├── llms-full.txt
│   ├── llms.txt
│   ├── mmdoc.<hash>.css
│   ├── mmdoc.<hash>.js
│   ├── mmdoc_search.<hash>.js
│   ├── search_index.<hash>.js
│   ├── usage
│   │   ├── index.html
│   │   └── index.md
│   └── users
│       ├── index.html
│       └── index.md
└── single
    └── index.html
```

The multi-page output uses shared assets with content hashes in their names so
browsers can cache them without serving stale content. The single-page output
embeds its styling and scripts in `index.html` so it remains portable as one
file. Images (`.svg`, `.png`, `.jpg`, `.jpeg`, `.webp`, `.gif`, `.bmp`) are
copied to matching relative paths under both `out/multi/` and `out/single/`.
