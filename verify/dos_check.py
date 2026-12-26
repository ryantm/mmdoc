#!/usr/bin/env python3
# SPDX-License-Identifier: CC0-1.0
"""Verify O(N) linear-time scaling across adversarial Markdown inputs."""

import pathlib
import subprocess
import sys
import tempfile
import time

MMDOC = sys.argv[1] if len(sys.argv) > 1 else "/home/ryantm/p/mmdoc/build/src/mmdoc"


def gen_cases(n: int) -> dict[str, str]:
    return {
        "nested_brackets": "[" * n + "a" + "]" * n + "\n",
        "backtick_runs": "`a" * (n // 2) + "\n",
        "emph_runs": "*a_" * (n // 3) + "\n",
        "deep_blockquotes": ("> " * min(n, 2000)) + "leaf\n",
        "many_links": "[x](y) " * (n // 7) + "\n",
        "raw_html_unclosed": "<b>" * (n // 3) + "text\n",
        "raw_html_closers": "</main></div></section>" * (n // 23) + "\n",
        "escaped_pipes_table": "| a |\n| - |\n| " + "\\| " * (n // 3) + "|\n",
        "hl_nix_nested_interp": "```nix\n" + '"${' * (n // 4) + "x" + '}"' * (n // 4) + "\n```\n",
        "hl_nix_dotted_chain": "```nix\n" + "a." * (n // 2) + "b\n```\n",
        "hl_rust_raw_unclosed": "```rust\nr" + "#" * 64 + '"' + ('"' + "#" * 63) * (n // 64) + "\n```\n",
        "hl_bash_cmd_subst": "```bash\n" + "$(" * (n // 4) + "x" + ")" * (n // 4) + "\n```\n",
        "hl_xml_comment_dash": "```xml\n<!--" + "-- " * (n // 3) + "\n```\n",
        "math_deep_braces": "$$\n" + "{" * (n // 4) + "x" + "}" * (n // 4) + "\n$$\n",
        "math_unclosed_dollars": "$a " * (n // 3) + "\n",
        "math_many_inline": "$x_1 + y^2$ " * (n // 12) + "\n",
        "math_macro_bomb": "$$\\def\\a{\\a\\a}\\a$$\n" * min(n // 20, 200),
        "math_large_matrix": "$$\n\\begin{pmatrix}" + "a & b \\\\ " * (n // 10) + "\\end{pmatrix}\n$$\n",
    }


def measure(content: str) -> float:
    with tempfile.TemporaryDirectory() as td:
        src = pathlib.Path(td) / "src"
        out = pathlib.Path(td) / "out"
        src.mkdir()
        (src / "toc.md").write_text("* [Doc](#doc)\n")
        (src / "doc.md").write_text("# Doc {#doc}\n\n" + content)
        t0 = time.perf_counter()
        r = subprocess.run([MMDOC, "DoS", str(src), str(out)], capture_output=True)
        t1 = time.perf_counter()
        if r.returncode != 0:
            raise RuntimeError(f"mmdoc failed: {r.stderr.decode()}")
        return (t1 - t0) * 1000.0


def main() -> int:
    sizes = [4000, 16000, 64000]
    failed = 0
    for name in gen_cases(100):
        times = []
        for n in sizes:
            # Median of 3 runs to filter scheduling jitter
            samples = sorted(measure(gen_cases(n)[name]) for _ in range(3))
            times.append(samples[1])
        # Going 4x in size (16k -> 64k) must stay well below 10x time (quadratic would be ~16x)
        ratio = times[2] / max(times[1], 1.0)
        ok = times[2] < 500.0 and ratio < 10.0
        status = "PASS" if ok else "FAIL"
        print(f"[{status}] {name:20s}: 4k={times[0]:6.2f}ms  16k={times[1]:6.2f}ms  64k={times[2]:6.2f}ms  (64k/16k={ratio:.2f}x)")
        if not ok:
            failed += 1
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
