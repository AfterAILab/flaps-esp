// Run: c++ -std=c++17 -o out/extraTurn_test test/extraTurn_test.cpp && out/extraTurn_test
#include <cassert>
#include <cstdio>
#include <vector>
#include "../extraTurn.h"

// A unit as in AVR.ino: takes the latest letter when it is not moving, 12 RPM, waits 2 s after a start before it moves again
struct Unit
{
  int shown = 0, wanted = 0, going = 0;
  long busyUntil = 0, lastStart = -10000;
  bool rotating = false;
  std::vector<int> moves;
  void run(long now)
  {
    if (now < busyUntil) return;
    if (rotating) { rotating = false; shown = going; }
    if (wanted == shown) return;
    if (now - lastStart < 2000) { busyUntil = now + 2000; return; }
    int distance = (wanted - shown + NUM_FLAPS) % NUM_FLAPS;
    moves.push_back(distance);
    going = wanted; lastStart = now; rotating = true;
    busyUntil = now + distance * 5000L / NUM_FLAPS + 100;
  }
};

int main()
{
  // Every start and target, a change of text at various moments: always ends on the target and never makes a short move
  for (int minDirectMove : {1, 2, DEFAULT_MIN_DIRECT_MOVE, MAX_MIN_DIRECT_MOVE})
    for (int first = 0; first < NUM_FLAPS; first++)
      for (int second = 0; second < NUM_FLAPS; second++)
        for (long changeAt = 1000; changeAt <= 12000; changeAt += 500)
        {
          Unit unit;
          UnitMove move = {};
          for (long now = 0; now < 40000; now += 20)
          {
            unit.run(now);
            if (now % 1000 == 0)
              unit.wanted = nextLetterToSend(move, now < changeAt ? first : second, minDirectMove, unit.rotating, now);
          }
          assert(unit.shown == second && !unit.rotating);
          for (int distance : unit.moves) assert(distance >= minDirectMove);
        }

  // 7 flaps goes by a far letter, 8 goes direct
  UnitMove move = {};
  assert(nextLetterToSend(move, 7, 8, false, 0) == 7 + NUM_FLAPS / 2);
  move = {};
  assert(nextLetterToSend(move, 8, 8, false, 0) == 8);

  // A unit that is never seen moving still gets the target
  move = {};
  nextLetterToSend(move, 1, 8, false, 0);
  assert(nextLetterToSend(move, 1, 8, false, MOVE_START_TIMEOUT_MILLIS) == 1);
  puts("ok");
}
