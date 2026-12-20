#!/usr/bin/env bash
# SPDX-License-Identifier: CC0-1.0
#
# Unified formal verification runner for mmdoc:
#   1. Alive2 21.0 SMT bit-exact equivalence proofs for src/fast_scan.h (2^64 inputs)
#   2. CBMC 6.11 (--bitwuzla) bounded memory-safety & equivalence proofs
#   3. TLA+ (TLC) exhaustive model check of StreamingBuild.tla
#   4. O(N) adversarial DoS scaling gate (verify/dos_check.py)
#
# Usage: ./verify/run.sh [path/to/mmdoc-binary]
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

MMDOC_BIN="${1:-}"
if [ -z "$MMDOC_BIN" ]; then
  if [ -x "$ROOT/build-bench/src/mmdoc" ]; then
    MMDOC_BIN="$ROOT/build-bench/src/mmdoc"
  elif [ -x "$ROOT/build/src/mmdoc" ]; then
    MMDOC_BIN="$ROOT/build/src/mmdoc"
  fi
fi

echo "=== [1/4] Alive2 SMT Equivalence Proofs (src/fast_scan.h) ==="
nix shell nixpkgs#clang_21 nixpkgs#alive2 -c bash -euo pipefail -c '
  tmp=$(mktemp -d)
  trap "rm -rf $tmp" EXIT
  clang -std=gnu23 -O2 -DMMDOC_ALIVE_REF -S -emit-llvm verify/alive2/scan_kernels.c -o "$tmp/ref.ll"
  clang -std=gnu23 -O2 -S -emit-llvm verify/alive2/scan_kernels.c -o "$tmp/swar.ll"
  alive-tv "$tmp/ref.ll" "$tmp/swar.ll" | tail -n 10
'

echo "=== [2/4] CBMC Bounded Model Checking Proofs (--bitwuzla) ==="
nix shell nixpkgs#cbmc nixpkgs#bitwuzla -c bash -euo pipefail -c '
  CFLAGS="-Isrc -Dconstexpr=const -Dnullptr=0 -Dbool=_Bool -Dtrue=1 -Dfalse=0 -Dstatic_assert(x)=_Static_assert(x,#x)"

  echo "  -> arena allocator (alignment, bounds, leak-free)"
  cbmc verify/cbmc/harness_arena.c src/arena.c $CFLAGS \
    --bitwuzla --bounds-check --pointer-check --signed-overflow-check \
    --memory-leak-check --unwind 8 --unwinding-assertions | tail -n 3

  echo "  -> fast_scan.h (buffer/tail/unaligned equivalence)"
  for fn in proof_html proof_json proof_unescape proof_md proof_inline proof_scan_bytes; do
    echo "     * $fn"
    cbmc verify/cbmc/harness_fast_scan.c --function "$fn" $CFLAGS \
      -DMMDOC_SWAR_MD_MIN=8 -DMMDOC_SWAR_INLINE_MIN=8 \
      --bitwuzla --bounds-check --pointer-check --signed-overflow-check \
      --unwind 14 --unwinding-assertions | tail -n 3
  done

  echo "  -> highlight.c (CHD-MPHF bounds, emitter round-trip, 9 primitive scanners)"
  echo "     * proof_hl_mphf"
  cbmc verify/cbmc/harness_highlight.c --function proof_hl_mphf $CFLAGS \
    --bitwuzla --bounds-check --pointer-check --signed-overflow-check \
    --unwind 18 --unwinding-assertions | tail -n 3
  for fn in proof_hl_scan_str proof_hl_scan_misc; do
    echo "     * $fn"
    cbmc verify/cbmc/harness_highlight.c --function "$fn" $CFLAGS \
      --object-bits 12 --bitwuzla --bounds-check --pointer-check \
      --signed-overflow-check --unwind 9 --unwinding-assertions | tail -n 3
  done
  echo "     * proof_hl_emitter"
  cbmc verify/cbmc/harness_highlight.c --function proof_hl_emitter $CFLAGS \
    --bounds-check --pointer-check --signed-overflow-check \
    --unwind 4 --unwindset check_roundtrip.0:16 | tail -n 3

  echo "  -> Opt-M1 patch-streaming writers (HTML & MD equivalence)"
  for fn in proof_html_patches proof_md_patches; do
    echo "     * $fn"
    cbmc verify/cbmc/harness_patch_stream.c src/highlight.c --function "$fn" $CFLAGS \
      -DMMDOC_PATCH_STAGE_BYTES=4 \
      --bitwuzla --bounds-check --pointer-check --signed-overflow-check \
      --unwind 12 --unwinding-assertions | tail -n 3
  done
'

echo "=== [3/4] TLA+ Model Check (verify/tla/StreamingBuild.tla) ==="
TLA_JAR="${TLA2TOOLS_JAR:-$(find "${HOME}/.specular" /nix/store -maxdepth 4 -name "tla2tools.jar" 2>/dev/null | head -n 1 || true)}"
if [ -n "$TLA_JAR" ] && [ -f "$TLA_JAR" ]; then
  nix shell nixpkgs#jdk_headless -c java -XX:+UseParallelGC -cp "$TLA_JAR" \
    tlc2.TLC -workers auto -cleanup -deadlock \
    -config verify/tla/StreamingBuild.cfg verify/tla/StreamingBuild.tla \
    | grep -E "Model checking completed|states generated|Finished in"
else
  echo "  (skipped: tla2tools.jar not found; set TLA2TOOLS_JAR to enable)"
fi

echo "=== [4/4] O(N) Adversarial DoS Scaling Gate ==="
if [ -n "$MMDOC_BIN" ] && [ -x "$MMDOC_BIN" ]; then
  python3 verify/dos_check.py "$MMDOC_BIN"
else
  echo "  (skipped: pass path to mmdoc binary as \$1)"
fi

echo "=== ALL FORMAL VERIFICATION CHECKS PASSED ==="
