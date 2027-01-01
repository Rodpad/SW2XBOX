// The L2 block backing handed out per guest page, taken back in turn when full
// (FEX Interface/Core/SW2L2Backing.h, used by LookupCache.h on Horizon).
#include "SW2L2Backing.h"
#include <cstdio>
#include <vector>

static int fails, checks;
#define CHECK(c, m) do { checks++; if (!(c)) { fails++; printf("FAIL: %s\n", m); } } while (0)

int main() {
  const size_t Slots = 4, Size = 64, Pages = 100;
  std::vector<uintptr_t> ptr(Pages, 0);
  std::vector<unsigned char> mem(Slots * Size, 0);
  std::vector<uint32_t> owner(Slots, 0);
  SW2L2Backing b;
  b.Pointers = ptr.data(), b.Memory = reinterpret_cast<uintptr_t>(mem.data()), b.SizePerPage = Size, b.Slots = Slots, b.Owner = owner.data();
  auto give = [&](uint64_t page, bool evict) {
    uintptr_t p = b.Allocate(page, evict);
    if (p) {
      ptr[page] = p;
      memset(reinterpret_cast<void*>(p), 0xAB, Size);   // entries written into it
    }
    return p;
  };
  for (uint64_t pg = 10; pg < 14; pg++) {
    CHECK(give(pg, true) == b.Memory + (pg - 10) * Size, "fresh pieces in order");
  }
  CHECK(b.Used == 4 && b.Evictions == 0, "full, nothing taken back yet");
  CHECK(!b.Allocate(50, false), "full and not evicting: 0 (the caller clears)");
  CHECK(ptr[10] != 0, "a refused allocation takes nothing back");
  // evicting: the oldest (page 10) gives its piece to page 20, emptied
  uintptr_t p20 = b.Allocate(20, true);
  CHECK(p20 == b.Memory, "page 20 gets page 10's piece");
  CHECK(ptr[10] == 0, "page 10's pointer cleared");
  bool zero = true;
  for (size_t i = 0; i < Size; i++) zero &= mem[i] == 0;
  CHECK(zero, "the piece handed over is emptied");
  ptr[20] = p20;
  CHECK(ptr[11] && ptr[12] && ptr[13], "the other pages keep theirs");
  // in turn: 11, 12, 13, then 20 (the piece given first again)
  for (uint64_t pg = 21; pg < 24; pg++) {
    give(pg, true);
  }
  CHECK(!ptr[11] && !ptr[12] && !ptr[13], "taken back in turn");
  CHECK(give(30, true) == b.Memory && ptr[20] == 0, "round again: page 20's piece");
  CHECK(b.Evictions == 5, "five taken back");
  // never two pages on one piece
  size_t live = 0;
  for (uint64_t pg = 0; pg < Pages; pg++) live += ptr[pg] != 0;
  CHECK(live == Slots, "exactly one page per piece");
  b.Reset();
  CHECK(b.Used == 0 && owner[0] == 0, "reset: all free");
  CHECK(b.Allocate(40, true) == b.Memory && b.Evictions == 5, "after a reset pieces are fresh again");
  printf("l2 backing: %d passed, %d failed\n", checks - fails, fails);
  return fails != 0;
}
