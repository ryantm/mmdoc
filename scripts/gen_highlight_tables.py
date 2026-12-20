#!/usr/bin/env python3
# SPDX-License-Identifier: CC0-1.0
"""Generate compact, zero-relocation tables for src/highlight.c into
src/highlight_tables.h:
  1. 256-byte direct-dispatch action table (HL_BYTE_ACT)
  2. 256-byte character equivalence-class bitmask table (HL_CHAR_MASK)
  3. O(1) CHD Minimal Perfect Hash table for 16 unpolluted keyword groups
  4. O(1) CHD Minimal Perfect Hash table for 86 language aliases (22 languages)
"""

from pathlib import Path

KW_GROUPS = [
    "KW_NIX",      # 0
    "KW_SHELL",    # 1
    "KW_C",        # 2
    "KW_RUST",     # 3
    "KW_GO",       # 4
    "KW_JS",       # 5
    "KW_JAVA",     # 6
    "KW_PYTHON",   # 7
    "KW_RUBY",     # 8
    "KW_SQL",      # 9 (case-insensitive, stored lowercase)
    "KW_HASKELL",  # 10
    "KW_LUA",      # 11
    "KW_MAKE",     # 12
    "KW_JSON",     # 13
    "KW_YAML",     # 14
    "KW_TOML",     # 15
]

# role: 1 = keyword (<h-k>), 2 = literal (<h-n>), 3 = builtin/type (<h-n>)
LANG_WORDS = {
    "KW_NIX": {
        1: [
            "rec", "with", "let", "in", "inherit", "assert", "if", "else",
            "then", "or",
        ],
        2: ["true", "false", "null"],
        3: [
            "import", "builtins", "derivation", "fetchurl", "fetchTarball",
            "fetchGit", "toString", "map", "filter", "throw", "abort",
            "baseNameOf", "dirOf", "isNull", "removeAttrs", "placeholder",
        ],
    },
    "KW_SHELL": {
        1: [
            "if", "then", "else", "elif", "fi", "for", "in", "do", "done",
            "while", "until", "case", "esac", "function", "select", "return",
            "exit", "break", "continue", "local", "export", "readonly",
            "declare", "typeset", "unset", "shift", "trap", "eval", "exec",
            "source",
        ],
        2: ["true", "false"],
        3: [
            "echo", "printf", "cd", "pwd", "test", "set", "read", "sudo",
            "git", "nix", "curl", "mkdir", "rm", "cp", "mv", "cat", "grep",
            "sed", "awk", "find", "chmod", "ln", "tar", "env",
        ],
    },
    "KW_C": {
        1: [
            "auto", "bool", "break", "case", "catch", "char", "class",
            "const", "constexpr", "continue", "default", "delete", "do",
            "double", "else", "enum", "explicit", "extern", "final", "float",
            "for", "goto", "if", "inline", "int", "long", "namespace", "new",
            "noexcept", "operator", "override", "private", "protected",
            "public", "register", "restrict", "return", "short", "signed",
            "sizeof", "static", "static_assert", "struct", "switch",
            "template", "throw", "try", "typedef", "typename", "typeof",
            "union", "unsigned", "using", "virtual", "void", "volatile",
            "while",
        ],
        2: ["true", "false", "nullptr", "NULL", "this"],
        3: [
            "size_t", "ssize_t", "int8_t", "int16_t", "int32_t", "int64_t",
            "uint8_t", "uint16_t", "uint32_t", "uint64_t", "FILE", "std",
        ],
    },
    "KW_RUST": {
        1: [
            "as", "async", "await", "break", "const", "continue", "crate",
            "dyn", "else", "enum", "extern", "fn", "for", "if", "impl", "in",
            "let", "loop", "match", "mod", "move", "mut", "pub", "ref",
            "return", "static", "struct", "super", "trait", "type", "unsafe",
            "use", "where", "while",
        ],
        2: ["true", "false", "self", "Self", "Some", "None", "Ok", "Err"],
        3: [
            "bool", "char", "str", "u8", "u16", "u32", "u64", "usize",
            "i8", "i16", "i32", "i64", "isize", "f32", "f64",
            "String", "Vec", "Option", "Result", "Box",
        ],
    },
    "KW_GO": {
        1: [
            "break", "case", "chan", "const", "continue", "default", "defer",
            "else", "fallthrough", "for", "func", "go", "goto", "if",
            "import", "interface", "map", "package", "range", "return",
            "select", "struct", "switch", "type", "var",
        ],
        2: ["true", "false", "nil", "iota"],
        3: [
            "any", "bool", "byte", "error", "float32", "float64", "int",
            "int32", "int64", "rune", "string", "uint", "uint32", "uint64",
            "append", "cap", "close", "copy", "delete", "len", "make", "new",
            "panic",
        ],
    },
    "KW_JS": {
        1: [
            "as", "async", "await", "break", "case", "catch", "class",
            "const", "continue", "debugger", "declare", "default", "delete",
            "do", "else", "enum", "export", "extends", "finally", "for",
            "from", "function", "if", "implements", "import", "in",
            "instanceof", "interface", "let", "namespace", "new", "of",
            "private", "protected", "public", "readonly", "return", "static",
            "super", "switch", "throw", "try", "type", "typeof", "var",
            "void", "while", "with", "yield",
        ],
        2: ["true", "false", "null", "undefined", "NaN", "Infinity", "this"],
        3: [
            "any", "boolean", "never", "number", "object", "string",
            "unknown", "Array", "console", "Error", "JSON", "Map", "Math",
            "Object", "Promise", "Set", "String", "window", "document",
        ],
    },
    "KW_JAVA": {
        1: [
            "abstract", "as", "assert", "async", "await", "break", "case",
            "catch", "class", "comptime", "const", "continue", "data", "def",
            "default", "defer", "do", "echo", "else", "enum", "extends",
            "extern", "final", "finally", "fn", "for", "fun", "func",
            "function", "guard", "if", "implements", "import", "in", "inline",
            "instanceof", "interface", "is", "let", "match", "namespace",
            "new", "object", "override", "package", "private", "protected",
            "pub", "public", "record", "return", "sealed", "static", "struct",
            "super", "switch", "throw", "throws", "trait", "try", "type",
            "union", "use", "using", "val", "var", "virtual", "void",
            "volatile", "when", "where", "while", "yield",
        ],
        2: ["true", "false", "null", "nil", "this", "self", "Self"],
        3: [
            "boolean", "byte", "char", "double", "float", "int", "long",
            "short", "bool", "u8", "u16", "u32", "u64", "usize", "i32", "i64",
            "String", "Object", "List", "Map", "Set", "Option", "Result",
        ],
    },
    "KW_PYTHON": {
        1: [
            "and", "as", "assert", "async", "await", "break", "case", "class",
            "continue", "def", "del", "elif", "else", "except", "finally",
            "for", "from", "global", "if", "import", "in", "is", "lambda",
            "match", "nonlocal", "not", "or", "pass", "raise", "return",
            "try", "while", "with", "yield",
        ],
        2: ["True", "False", "None", "self"],
        3: [
            "bool", "bytes", "dict", "float", "int", "isinstance", "len",
            "list", "map", "open", "print", "range", "set", "str", "super",
            "tuple", "type", "zip",
        ],
    },
    "KW_RUBY": {
        1: [
            "alias", "and", "begin", "break", "case", "class", "def", "do",
            "else", "elsif", "end", "ensure", "for", "foreach", "function",
            "if", "in", "local", "module", "my", "next", "not", "or", "our",
            "package", "require", "rescue", "return", "sub", "super", "then",
            "unless", "until", "use", "when", "while", "yield",
        ],
        2: ["true", "false", "nil", "NULL", "TRUE", "FALSE", "self"],
        3: ["puts", "print", "die", "warn", "shift", "push", "pop"],
    },
    "KW_SQL": {
        1: [
            "add", "all", "alter", "and", "as", "asc", "between", "by",
            "case", "check", "column", "create", "default", "delete", "desc",
            "distinct", "drop", "else", "end", "exists", "foreign", "from",
            "full", "grant", "group", "having", "in", "index", "inner",
            "insert", "into", "is", "join", "key", "left", "like", "limit",
            "not", "offset", "on", "or", "order", "outer", "primary",
            "references", "returning", "right", "schema", "select", "set",
            "table", "then", "union", "unique", "update", "using", "values",
            "view", "when", "where", "with",
        ],
        2: ["null", "true", "false"],
        3: [
            "bigint", "boolean", "char", "count", "date", "float", "int",
            "integer", "json", "jsonb", "max", "min", "numeric", "serial",
            "sum", "text", "timestamp", "uuid", "varchar",
        ],
    },
    "KW_HASKELL": {
        1: [
            "as", "assert", "case", "class", "data", "default", "deriving",
            "do", "else", "exposing", "forall", "hiding", "if", "import",
            "in", "infix", "infixl", "infixr", "instance", "let", "merge",
            "missing", "module", "newtype", "of", "qualified", "then",
            "toMap", "type", "using", "where", "with",
        ],
        2: ["True", "False", "Nothing", "Just", "Left", "Right", "None", "Some"],
        3: [
            "Bool", "Char", "Double", "Either", "Float", "IO", "Int",
            "Integer", "List", "Maybe", "Natural", "Optional", "String",
            "Text", "Type",
        ],
    },
    "KW_LUA": {
        1: [
            "and", "break", "do", "else", "elseif", "end", "for", "function",
            "goto", "if", "in", "local", "not", "or", "repeat", "return",
            "then", "until", "while",
        ],
        2: ["true", "false", "nil"],
        3: [
            "assert", "error", "ipairs", "next", "pairs", "pcall", "print",
            "require", "select", "tonumber", "tostring", "type", "string",
            "table", "math",
        ],
    },
    "KW_MAKE": {
        1: [
            "ADD", "ARG", "CMD", "COPY", "ENTRYPOINT", "ENV", "EXPOSE",
            "FROM", "LABEL", "RUN", "SHELL", "USER", "VOLUME", "WORKDIR",
            "define", "else", "endef", "endif", "export", "ifdef", "ifeq",
            "ifndef", "ifneq", "include", "override", "if", "elseif",
            "foreach", "endforeach", "function", "endfunction", "set",
            "project", "option",
        ],
        2: ["ON", "OFF", "TRUE", "FALSE", "true", "false"],
        3: ["PHONY", "DEFAULT"],
    },
    "KW_JSON": {1: [], 2: ["true", "false", "null"], 3: []},
    "KW_YAML": {
        1: [],
        2: ["true", "false", "null", "yes", "no", "on", "off", "True", "False", "Null", "NULL"],
        3: [],
    },
    "KW_TOML": {1: [], 2: ["true", "false", "inf", "nan"], 3: []},
}

LANG_ALIASES = {
    "nix": "HL_NIX",
    "bash": "HL_SHELL",
    "sh": "HL_SHELL",
    "shell": "HL_SHELL",
    "zsh": "HL_SHELL",
    "fish": "HL_SHELL",
    "env": "HL_SHELL",
    "console": "HL_SHELLSESSION",
    "shellsession": "HL_SHELLSESSION",
    "shell-session": "HL_SHELLSESSION",
    "makefile": "HL_MAKE",
    "make": "HL_MAKE",
    "dockerfile": "HL_MAKE",
    "docker": "HL_MAKE",
    "cmake": "HL_MAKE",
    "c": "HL_C",
    "h": "HL_C",
    "cpp": "HL_C",
    "c++": "HL_C",
    "cc": "HL_C",
    "cxx": "HL_C",
    "hpp": "HL_C",
    "hh": "HL_C",
    "rust": "HL_RUST",
    "rs": "HL_RUST",
    "go": "HL_GO",
    "golang": "HL_GO",
    "js": "HL_JS",
    "javascript": "HL_JS",
    "mjs": "HL_JS",
    "cjs": "HL_JS",
    "ts": "HL_JS",
    "typescript": "HL_JS",
    "jsx": "HL_JS",
    "tsx": "HL_JS",
    "java": "HL_JAVA",
    "kotlin": "HL_JAVA",
    "kt": "HL_JAVA",
    "scala": "HL_JAVA",
    "cs": "HL_JAVA",
    "csharp": "HL_JAVA",
    "swift": "HL_JAVA",
    "zig": "HL_JAVA",
    "php": "HL_JAVA",
    "gradle": "HL_JAVA",
    "groovy": "HL_JAVA",
    "python": "HL_PYTHON",
    "py": "HL_PYTHON",
    "python3": "HL_PYTHON",
    "ruby": "HL_RUBY",
    "rb": "HL_RUBY",
    "perl": "HL_RUBY",
    "pl": "HL_RUBY",
    "r": "HL_RUBY",
    "json": "HL_JSON",
    "jsonc": "HL_JSON",
    "yaml": "HL_YAML",
    "yml": "HL_YAML",
    "toml": "HL_TOML",
    "ini": "HL_INI",
    "conf": "HL_INI",
    "cfg": "HL_INI",
    "properties": "HL_INI",
    "systemd": "HL_INI",
    "dosini": "HL_INI",
    "xml": "HL_XML",
    "html": "HL_XML",
    "svg": "HL_XML",
    "xhtml": "HL_XML",
    "css": "HL_CSS",
    "scss": "HL_CSS",
    "less": "HL_CSS",
    "diff": "HL_DIFF",
    "patch": "HL_DIFF",
    "sql": "HL_SQL",
    "postgresql": "HL_SQL",
    "postgres": "HL_SQL",
    "sqlite": "HL_SQL",
    "mysql": "HL_SQL",
    "haskell": "HL_HASKELL",
    "hs": "HL_HASKELL",
    "elm": "HL_HASKELL",
    "dhall": "HL_HASKELL",
    "lua": "HL_LUA",
    "markdown": "HL_MARKDOWN",
    "md": "HL_MARKDOWN",
}


def fast_hash(bs: bytes, seed: int) -> int:
    """Portable 4-byte-chunked multiplicative hash (matches C hl_hash_cs/ci)."""
    h = (seed ^ len(bs)) & 0xFFFFFFFF
    i = 0
    n = len(bs)
    while i + 4 <= n:
        w = bs[i] | (bs[i + 1] << 8) | (bs[i + 2] << 16) | (bs[i + 3] << 24)
        h = ((h ^ w) * 0x9E3779B1) & 0xFFFFFFFF
        i += 4
    while i < n:
        h = ((h ^ bs[i]) * 0x01000193) & 0xFFFFFFFF
        i += 1
    h ^= (h >> 16)
    return h & 0xFFFFFFFF


def fast_slot(h: int, d: int, n: int) -> int:
    x = ((h ^ ((d * 0x9E3779B1) & 0xFFFFFFFF)) * 0x85EBCA6B) & 0xFFFFFFFF
    x ^= (x >> 13)
    return (x * n) >> 32


def build_chd(keys: list[bytes], n_buckets: int, max_d: int = 65536, seed_start: int = 0x811C9DC5):
    n = len(keys)
    bmask = n_buckets - 1
    for seed_try in range(256):
        seed = (seed_start + seed_try * 0x27D4EB2D) & 0xFFFFFFFF
        buckets = [[] for _ in range(n_buckets)]
        seen = set()
        ok = True
        for idx, k in enumerate(keys):
            h = fast_hash(k, seed)
            if h in seen:
                ok = False
                break
            seen.add(h)
            buckets[h & bmask].append((idx, h))
        if not ok:
            continue
        order = sorted(range(n_buckets), key=lambda b: -len(buckets[b]))
        used = [False] * n
        disp = [0] * n_buckets
        slot_to_key = [-1] * n
        failed = False
        for b in order:
            items = buckets[b]
            if not items:
                continue
            found = False
            for d in range(max_d):
                slots = []
                clash = False
                for _, h in items:
                    s = fast_slot(h, d, n)
                    if used[s] or s in slots:
                        clash = True
                        break
                    slots.append(s)
                if not clash:
                    disp[b] = d
                    for (idx, _), s in zip(items, slots):
                        used[s] = True
                        slot_to_key[s] = idx
                    found = True
                    break
            if not found:
                failed = True
                break
        if not failed:
            for idx, k in enumerate(keys):
                h = fast_hash(k, seed)
                assert slot_to_key[fast_slot(h, disp[h & bmask], n)] == idx
            return seed, disp, slot_to_key
    raise RuntimeError("Failed to find CHD MPHF")


def pack_pool(words: list[bytes]) -> tuple[bytes, dict[bytes, int]]:
    pool = bytearray()
    offsets: dict[bytes, int] = {}
    for w in sorted(set(words), key=lambda x: (-len(x), x)):
        pos = pool.find(w)
        if pos != -1:
            offsets[w] = pos
        else:
            offsets[w] = len(pool)
            pool.extend(w)
    return bytes(pool), offsets


def build_byte_tables():
    # Direct-dispatch action IDs (0..15):
    # 0=PLAIN(HTML-safe!) 1=WS 2=NL 3=ALPHA 4=DIGIT 5=DQ 6=SQ 7=BT 8=HASH
    # 9=SLASH 10=DASH 11=SEMI 12=DOLLAR 13=LT 14=AT_BANG 15=SPECIAL
    # Note: '&' and '>' go in SPECIAL so BA_PLAIN+BA_WS+BA_NL are 100% HTML-text-safe!
    act = [0] * 256
    for c in b" \t\r":
        act[c] = 1
    act[ord("\n")] = 2
    for c in range(ord("A"), ord("Z") + 1):
        act[c] = 3
    for c in range(ord("a"), ord("z") + 1):
        act[c] = 3
    act[ord("_")] = 3
    for c in range(ord("0"), ord("9") + 1):
        act[c] = 4
    act[ord('"')] = 5
    act[ord("'")] = 6
    act[ord("`")] = 7
    act[ord("#")] = 8
    act[ord("/")] = 9
    act[ord("-")] = 10
    act[ord(";")] = 11
    act[ord("$")] = 12
    act[ord("<")] = 13
    act[ord("@")] = 14
    act[ord("!")] = 14
    for c in b"{}()[].,~\\&>":
        act[c] = 15

    # Character equivalence bitmask (8 bits):
    # b0: ALPHA (A-Za-z_)
    # b1: DIGIT (0-9)
    # b2: HEX   (0-9A-Fa-f)
    # b3: WS    ( \t\r)
    # b4: DASH  (-)
    # b5: PRIME (')
    # b6: DOT   (.)
    # b7: PATH_EXTRA (+/~:)
    # Notice:
    #   ID       = b0|b1
    #   NIX_ID   = b0|b1|b4|b5
    #   SH_ID    = b0|b1|b4
    #   CFG_ID   = b0|b1|b4|b6
    #   HASK_ID  = b0|b1|b5
    #   XML_ID   = b0|b1|b4|b6 (plus ':')
    #   PATH     = b0|b1|b4|b6|b7 (minus ':')
    cm = [0] * 256
    for c in range(ord("A"), ord("Z") + 1):
        cm[c] |= 1
    for c in range(ord("a"), ord("z") + 1):
        cm[c] |= 1
    cm[ord("_")] |= 1
    for c in range(ord("0"), ord("9") + 1):
        cm[c] |= 2 | 4
    for c in b"ABCDEFabcdef":
        cm[c] |= 4
    for c in b" \t\r":
        cm[c] |= 8
    cm[ord("-")] |= 16
    cm[ord("'")] |= 32
    cm[ord(".")] |= 64
    for c in b"+/~":
        cm[c] |= 128
    return act, cm


def c_str_chunks(data: bytes, chunk: int = 64) -> str:
    return "\n".join(
        f'    "{data[i : i + chunk].decode("ascii")}"'
        for i in range(0, len(data), chunk)
    )


def main():
    word_roles: dict[bytes, int] = {}
    for g_idx, g_name in enumerate(KW_GROUPS):
        for role, words in LANG_WORDS[g_name].items():
            for w in words:
                wb = w.encode("ascii")
                prev = word_roles.get(wb, 0)
                if ((prev >> (g_idx * 2)) & 3) == 0:
                    word_roles[wb] = prev | (role << (g_idx * 2))

    kw_keys = sorted(word_roles.keys())
    kw_pool, kw_offs = pack_pool(kw_keys)
    kw_buckets = 128
    kw_seed, kw_disp, kw_slot_to_key = build_chd(kw_keys, kw_buckets)
    kw_disp_t = "uint8_t" if max(kw_disp) < 256 else "uint16_t"
    kw_disp_sz = 1 if kw_disp_t == "uint8_t" else 2

    # Per-group 64-bit first-char Bloom mask for O(1) 2-cycle non-keyword reject
    # Bit index = (c - 'A') for c in 'A'..'z' (65..122 -> 0..57).
    kw_fmask = [0] * len(KW_GROUPS)
    for g_idx, g_name in enumerate(KW_GROUPS):
        ci = (g_name == "KW_SQL")
        for words in LANG_WORDS[g_name].values():
            for w in words:
                c = ord(w[0])
                kw_fmask[g_idx] |= 1 << (c - ord("A"))
                if ci and ord("a") <= c <= ord("z"):
                    kw_fmask[g_idx] |= 1 << (c - 32 - ord("A"))

    alias_keys = sorted(k.lower().encode("ascii") for k in LANG_ALIASES.keys())
    alias_pool, alias_offs = pack_pool(alias_keys)
    alias_buckets = 32
    alias_seed, alias_disp, alias_slot_to_key = build_chd(alias_keys, alias_buckets)
    alias_disp_t = "uint8_t" if max(alias_disp) < 256 else "uint16_t"
    alias_disp_sz = 1 if alias_disp_t == "uint8_t" else 2

    byte_act, char_mask = build_byte_tables()

    out_path = Path(__file__).resolve().parent.parent / "src" / "highlight_tables.h"
    lines = [
        "/* SPDX-License-Identifier: CC0-1.0 */",
        "/* Auto-generated by scripts/gen_highlight_tables.py — DO NOT EDIT. */",
        "#pragma once",
        "#include <stddef.h>",
        "#include <stdint.h>",
        "",
        "typedef enum : uint8_t {",
        "  HL_PLAIN = 0,", "  HL_NIX,", "  HL_SHELL,", "  HL_SHELLSESSION,",
        "  HL_MAKE,", "  HL_C,", "  HL_RUST,", "  HL_GO,", "  HL_JS,",
        "  HL_JAVA,", "  HL_PYTHON,", "  HL_RUBY,", "  HL_JSON,", "  HL_YAML,",
        "  HL_TOML,", "  HL_INI,", "  HL_XML,", "  HL_CSS,", "  HL_DIFF,",
        "  HL_SQL,", "  HL_HASKELL,", "  HL_LUA,", "  HL_MARKDOWN,",
        "} HlLang;",
        "",
        "typedef enum : uint8_t {",
        *[f"  {g} = {i}," for i, g in enumerate(KW_GROUPS)],
        "  KW_NONE = 255,",
        "} HlKwGroup;",
        "",
        "enum : uint8_t {",
        "  BA_PLAIN = 0, BA_WS, BA_NL, BA_ALPHA, BA_DIGIT, BA_DQ, BA_SQ, BA_BT,",
        "  BA_HASH, BA_SLASH, BA_DASH, BA_SEMI, BA_DOLLAR, BA_LT, BA_AT_BANG,",
        "  BA_SPECIAL,",
        "};",
        "",
        "enum : uint8_t {",
        "  CM_ALPHA = 1u << 0, CM_DIGIT = 1u << 1, CM_HEX = 1u << 2,",
        "  CM_WS = 1u << 3, CM_DASH = 1u << 4, CM_PRIME = 1u << 5,",
        "  CM_DOT = 1u << 6, CM_PATHX = 1u << 7,",
        "  CM_ID = CM_ALPHA | CM_DIGIT,",
        "  CM_NIX = CM_ID | CM_DASH | CM_PRIME,",
        "  CM_SH = CM_ID | CM_DASH,",
        "  CM_CFG = CM_ID | CM_DASH | CM_DOT,",
        "  CM_HASK = CM_ID | CM_PRIME,",
        "  CM_PATH = CM_ID | CM_DASH | CM_DOT | CM_PATHX,",
        "};",
        "",
        "static constexpr uint8_t HL_BYTE_ACT[256] = {",
    ]
    for i in range(0, 256, 16):
        lines.append("    " + ", ".join(f"{x:2d}" for x in byte_act[i : i + 16]) + ",")
    lines.append("};")
    lines.append("")
    lines.append("static constexpr uint8_t HL_CHAR_MASK[256] = {")
    for i in range(0, 256, 16):
        lines.append("    " + ", ".join(f"0x{x:02X}" for x in char_mask[i : i + 16]) + ",")
    lines.append("};")
    lines.append("")
    lines.append("static constexpr uint64_t HL_KW_FMASK[16] = {")
    for i in range(0, 16, 2):
        lines.append(f"    0x{kw_fmask[i]:016X}ULL, 0x{kw_fmask[i + 1]:016X}ULL,")
    lines.extend([
        "};",
        "",
        "enum : uint32_t {",
        "  LF_CMT_HASH = 1u << 0,       LF_CMT_HASH_WS = 1u << 1,",
        "  LF_CMT_SLASH = 1u << 2,      LF_CMT_DASH = 1u << 3,",
        "  LF_CMT_SEMI = 1u << 4,       LF_CMT_BLOCK = 1u << 5,",
        "  LF_CMT_BLOCK_NEST = 1u << 6, LF_CMT_HASK_BLOCK = 1u << 7,",
        "  LF_CMT_LUA_BLOCK = 1u << 8,  LF_STR_DQ = 1u << 9,",
        "  LF_STR_SQ = 1u << 10,        LF_STR_SQ_RAW = 1u << 11,",
        "  LF_STR_SQ_DOUBLED = 1u << 12, LF_STR_TRIPLE = 1u << 13,",
        "  LF_STR_NIX_IND = 1u << 14,   LF_STR_BT_RAW = 1u << 15,",
        "  LF_STR_BT_INTERP = 1u << 16, LF_STR_DQ_INTERP = 1u << 17,",
        "  LF_STR_SH_INTERP = 1u << 18, LF_STR_RUST_RAW = 1u << 19,",
        "  LF_STR_CPP_RAW = 1u << 20,   LF_STR_ML_DQ = 1u << 21,",
        "  LF_NIX_EXT = 1u << 22,       LF_SHELL_EXT = 1u << 23,",
        "  LF_C_PREPROC = 1u << 24,     LF_AT_META = 1u << 25,",
        "  LF_KW_CI = 1u << 26,         LF_JSON_KEY = 1u << 27,",
        "  LF_CONFIG_YAML = 1u << 28,   LF_CONFIG_TOML = 1u << 29,",
        "  LF_CSS_EXT = 1u << 30,",
        "};",
        "",
        "typedef struct {",
        "  uint32_t flags;",
        "  uint8_t kw_grp;",
        "  uint8_t id_mask;",
        "} HlLangSpec;",
        "",
        "static constexpr HlLangSpec HL_LANG_SPECS[] = {",
        "    [HL_PLAIN] = {0, KW_NONE, CM_ID},",
        "    [HL_NIX] = {LF_CMT_HASH | LF_CMT_BLOCK | LF_STR_DQ | LF_STR_ML_DQ |",
        "                    LF_STR_DQ_INTERP | LF_STR_NIX_IND | LF_NIX_EXT,",
        "                KW_NIX, CM_NIX},",
        "    [HL_SHELL] = {LF_CMT_HASH | LF_CMT_HASH_WS | LF_STR_DQ | LF_STR_ML_DQ |",
        "                      LF_STR_SH_INTERP | LF_STR_SQ | LF_STR_SQ_RAW |",
        "                      LF_SHELL_EXT,",
        "                  KW_SHELL, CM_SH},",
        "    [HL_SHELLSESSION] = {0, KW_NONE, CM_ID},",
        "    [HL_MAKE] = {LF_CMT_HASH | LF_STR_DQ | LF_STR_SQ | LF_SHELL_EXT, KW_MAKE,",
        "                 CM_SH},",
        "    [HL_C] = {LF_CMT_SLASH | LF_CMT_BLOCK | LF_STR_DQ | LF_STR_SQ |",
        "                  LF_C_PREPROC | LF_STR_CPP_RAW,",
        "              KW_C, CM_ID},",
        "    [HL_RUST] = {LF_CMT_SLASH | LF_CMT_BLOCK | LF_CMT_BLOCK_NEST | LF_STR_DQ |",
        "                     LF_STR_ML_DQ | LF_STR_SQ | LF_STR_RUST_RAW,",
        "                 KW_RUST, CM_ID},",
        "    [HL_GO] = {LF_CMT_SLASH | LF_CMT_BLOCK | LF_STR_DQ | LF_STR_SQ |",
        "                   LF_STR_BT_RAW,",
        "               KW_GO, CM_ID},",
        "    [HL_JS] = {LF_CMT_SLASH | LF_CMT_BLOCK | LF_STR_DQ | LF_STR_SQ |",
        "                   LF_STR_BT_INTERP,",
        "               KW_JS, CM_ID},",
        "    [HL_JAVA] = {LF_CMT_SLASH | LF_CMT_BLOCK | LF_STR_DQ | LF_STR_SQ |",
        "                     LF_STR_TRIPLE | LF_AT_META,",
        "                 KW_JAVA, CM_ID},",
        "    [HL_PYTHON] = {LF_CMT_HASH | LF_STR_DQ | LF_STR_SQ | LF_STR_TRIPLE |",
        "                       LF_AT_META,",
        "                   KW_PYTHON, CM_ID},",
        "    [HL_RUBY] = {LF_CMT_HASH | LF_STR_DQ | LF_STR_SQ, KW_RUBY, CM_ID},",
        "    [HL_JSON] = {LF_CMT_SLASH | LF_CMT_BLOCK | LF_STR_DQ | LF_JSON_KEY,",
        "                 KW_JSON, CM_ID},",
        "    [HL_YAML] = {LF_CMT_HASH | LF_CMT_HASH_WS | LF_STR_DQ | LF_STR_SQ |",
        "                     LF_STR_SQ_RAW | LF_STR_SQ_DOUBLED | LF_CONFIG_YAML,",
        "                 KW_YAML, CM_CFG},",
        "    [HL_TOML] = {LF_CMT_HASH | LF_STR_DQ | LF_STR_SQ | LF_STR_SQ_RAW |",
        "                     LF_STR_TRIPLE | LF_CONFIG_TOML,",
        "                 KW_TOML, CM_CFG},",
        "    [HL_INI] = {LF_CMT_HASH | LF_CMT_SEMI | LF_STR_DQ | LF_STR_SQ |",
        "                    LF_CONFIG_TOML,",
        "                KW_TOML, CM_CFG},",
        "    [HL_XML] = {0, KW_NONE, CM_ID},",
        "    [HL_CSS] = {LF_CMT_BLOCK | LF_STR_DQ | LF_STR_SQ | LF_AT_META | LF_CSS_EXT,",
        "                KW_NONE, CM_SH},",
        "    [HL_DIFF] = {0, KW_NONE, CM_ID},",
        "    [HL_SQL] = {LF_CMT_DASH | LF_CMT_BLOCK | LF_STR_SQ | LF_STR_SQ_RAW |",
        "                    LF_STR_SQ_DOUBLED | LF_STR_DQ | LF_KW_CI,",
        "                KW_SQL, CM_ID},",
        "    [HL_HASKELL] = {LF_CMT_DASH | LF_CMT_HASK_BLOCK | LF_STR_DQ | LF_STR_SQ,",
        "                    KW_HASKELL, CM_HASK},",
        "    [HL_LUA] = {LF_CMT_DASH | LF_CMT_LUA_BLOCK | LF_STR_DQ | LF_STR_SQ, KW_LUA,",
        "                CM_ID},",
        "    [HL_MARKDOWN] = {0, KW_NONE, CM_ID},",
        "};",
    ])
    lines.append("")
    assert len(kw_pool) < 2048, f"kw_pool {len(kw_pool)} >= 2048"
    assert max(len(k) for k in kw_keys) < 32
    assert len(alias_pool) < 2048
    assert max(len(k) for k in alias_keys) < 32

    lines.extend([
        "",
        f"static constexpr uint32_t HL_KW_SEED = 0x{kw_seed:08X}u;",
        f"static constexpr uint32_t HL_KW_COUNT = {len(kw_keys)}u;",
        f"static constexpr uint32_t HL_KW_BMASK = {kw_buckets - 1}u;",
        f"static constexpr size_t HL_KW_MIN_LEN = {min(len(k) for k in kw_keys)};",
        f"static constexpr size_t HL_KW_MAX_LEN = {max(len(k) for k in kw_keys)};",
        "",
        "static constexpr char HL_KW_POOL[] =",
        c_str_chunks(kw_pool) + ";",
        "",
        f"static constexpr {kw_disp_t} HL_KW_DISP[{kw_buckets}] = {{",
    ])
    for i in range(0, kw_buckets, 12):
        lines.append("    " + ", ".join(f"{x}u" for x in kw_disp[i : i + 12]) + ",")
    lines.append("};")
    lines.append("")
    # SoA layout: HL_KW_ROLES packs 16 entries per 64B cache line for fast miss reject!
    lines.append(f"static constexpr uint32_t HL_KW_ROLES[{len(kw_keys)}] = {{")
    roles_arr = [word_roles[kw_keys[kw_slot_to_key[s]]] for s in range(len(kw_keys))]
    for i in range(0, len(roles_arr), 6):
        lines.append("    " + ", ".join(f"0x{x:08X}u" for x in roles_arr[i : i + 6]) + ",")
    lines.append("};")
    lines.append("")
    lines.append(f"static constexpr uint16_t HL_KW_META[{len(kw_keys)}] = {{")
    meta_arr = [
        (kw_offs[kw_keys[kw_slot_to_key[s]]] << 5) | len(kw_keys[kw_slot_to_key[s]])
        for s in range(len(kw_keys))
    ]
    for i in range(0, len(meta_arr), 10):
        lines.append("    " + ", ".join(f"0x{x:04X}u" for x in meta_arr[i : i + 10]) + ",")
    lines.extend([
        "};",
        "",
        f"static constexpr uint32_t HL_LANG_SEED = 0x{alias_seed:08X}u;",
        f"static constexpr uint32_t HL_LANG_COUNT = {len(alias_keys)}u;",
        f"static constexpr uint32_t HL_LANG_BMASK = {alias_buckets - 1}u;",
        f"static constexpr size_t HL_LANG_MAX_LEN = {max(len(k) for k in alias_keys)};",
        "",
        "static constexpr char HL_LANG_POOL[] =",
        c_str_chunks(alias_pool) + ";",
        "",
        f"static constexpr {alias_disp_t} HL_LANG_DISP[{alias_buckets}] = {{",
    ])
    for i in range(0, alias_buckets, 12):
        lines.append("    " + ", ".join(f"{x}u" for x in alias_disp[i : i + 12]) + ",")
    lines.append("};")
    lines.append("")
    lines.append(f"static constexpr uint16_t HL_LANG_META[{len(alias_keys)}] = {{")
    lmeta_arr = [
        (alias_offs[alias_keys[alias_slot_to_key[s]]] << 5) | len(alias_keys[alias_slot_to_key[s]])
        for s in range(len(alias_keys))
    ]
    for i in range(0, len(lmeta_arr), 10):
        lines.append("    " + ", ".join(f"0x{x:04X}u" for x in lmeta_arr[i : i + 10]) + ",")
    lines.append("};")
    lines.append("")
    lines.append(f"static constexpr uint8_t HL_LANG_ID[{len(alias_keys)}] = {{")
    lid_arr = [LANG_ALIASES[alias_keys[alias_slot_to_key[s]].decode("ascii")] for s in range(len(alias_keys))]
    for i in range(0, len(lid_arr), 6):
        lines.append("    " + ", ".join(lid_arr[i : i + 6]) + ",")
    lines.append("};")
    lines.append("")

    out_path.write_text("\n".join(lines), encoding="utf-8")
    kw_b = len(kw_pool) + kw_buckets * kw_disp_sz + len(kw_keys) * 6
    lang_b = len(alias_pool) + alias_buckets * alias_disp_sz + len(alias_keys) * 3
    print(
        f"Generated {out_path}:\n"
        f"  Byte+Bloom : 640B (256B action + 256B char-mask + 128B first-char Bloom)\n"
        f"  Keywords   : {len(kw_keys)} words | pool={len(kw_pool)}B + disp={kw_buckets*kw_disp_sz}B + SoA={len(kw_keys)*6}B = {kw_b}B\n"
        f"  Aliases    : {len(alias_keys)} aliases | pool={len(alias_pool)}B + disp={alias_buckets*alias_disp_sz}B + SoA={len(alias_keys)*3}B = {lang_b}B\n"
        f"  Total .rodata = {640 + kw_b + lang_b} bytes (0B .data, 0 relocations!)"
    )


if __name__ == "__main__":
    main()
