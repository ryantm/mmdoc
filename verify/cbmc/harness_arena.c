/* SPDX-License-Identifier: CC0-1.0 */
/* CBMC bounded model checking harness for src/arena.c. */
#include "arena.h"
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>

size_t nondet_size_t(void);
char nondet_char(void);

int main(void) {
  MmdocArena arena;
  mmdoc_arena_init(&arena, 4096);
  arena.default_slab_size =
      128; /* keep CBMC SAT slab small while exercising multi-slab growth */

  /* Overflowing allocation request must return nullptr safely. */
  void *huge = mmdoc_arena_alloc(&arena, SIZE_MAX);
  assert(huge == nullptr);
  void *near_max = mmdoc_arena_alloc(&arena, SIZE_MAX - 8);
  assert(near_max == nullptr);

  /* Valid allocations must have 16-byte aligned offsets and be non-overlapping.
   */
  size_t s1 = nondet_size_t();
  size_t s2 = nondet_size_t();
  __CPROVER_assume(s1 >= 1 && s1 <= 64);
  __CPROVER_assume(s2 >= 1 && s2 <= 64);

  unsigned char *p1 = mmdoc_arena_alloc(&arena, s1);
  if (p1 != nullptr) {
    assert(offsetof(MmdocArenaSlab, data) % 16 == 0);
    assert((arena.current->used & 15u) == 0);
    p1[0] = 0xAA;
    if (s1 > 1)
      p1[s1 - 1] = 0xBB;
  }

  unsigned char *p2 = mmdoc_arena_alloc(&arena, s2);
  if (p2 != nullptr) {
    assert((arena.current->used & 15u) == 0);
    p2[0] = 0xCC;
    if (s2 > 1)
      p2[s2 - 1] = 0xDD;
    if (p1 != nullptr) {
      assert(p1[0] == 0xAA);
      if (s1 > 1)
        assert(p1[s1 - 1] == 0xBB);
    }
  }

  /* Strdup preserves NUL termination and contents. */
  char buf[5];
  for (int i = 0; i < 4; i++) {
    buf[i] = nondet_char();
    if (buf[i] == '\0')
      buf[i] = 'a';
  }
  buf[4] = '\0';
  char *dup = mmdoc_arena_strdup(&arena, buf);
  if (dup != nullptr) {
    assert(dup[0] == buf[0]);
    assert(dup[3] == buf[3]);
    assert(dup[4] == '\0');
  }

  mmdoc_arena_destroy(&arena);
  assert(arena.head == nullptr);
  assert(arena.current == nullptr);
  return 0;
}
