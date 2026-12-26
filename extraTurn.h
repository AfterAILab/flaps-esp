#ifndef EXTRATURN_H
#define EXTRATURN_H

#include "env.h"

/**
 * @purpose What the leader last asked of one unit. All zeros means blank, where units stop after power-up and calibration.
 */
struct UnitMove
{
  int letter;                 // letter index last sent
  bool pending;               // the unit has not been seen moving to it yet
  unsigned long sentAtMillis; // when it was first sent
};

/**
 * @caller showMessage()
 * @purpose Pick the letter to send so that the unit ends up on target. The reels have play on the motor shafts, so a flap often does
 * not drop after a short move. A move of fewer than minDirectMove flaps goes to a letter half a turn past the target first, then on to
 * the target.
 */
inline int nextLetterToSend(UnitMove &move, int target, int minDirectMove, bool rotating, unsigned long currentMillis)
{
  if (rotating)
  {
    move.pending = false;
  }
  if (rotating || (move.pending && currentMillis - move.sentAtMillis < MOVE_START_TIMEOUT_MILLIS))
  {
    return move.letter; // A new letter would replace one that the unit has not started on, which could leave a short move
  }

  int distance = (target - move.letter + NUM_FLAPS) % NUM_FLAPS;
  move.pending = distance != 0;
  move.sentAtMillis = currentMillis;
  move.letter = distance == 0 || distance >= minDirectMove ? target : (target + NUM_FLAPS / 2) % NUM_FLAPS;
  return move.letter;
}

#endif // EXTRATURN_H
