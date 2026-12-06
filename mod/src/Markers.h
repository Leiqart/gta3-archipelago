#pragma once
#include "Islands.h"

// Shows only the markers of unlocked missions whose island is open: another is hidden, and walking onto it starts nothing; one shown works in any order, its trigger started and its contact marked if the story has not done it yet.
namespace Markers {
    // Hooks the game's frame; call it once, from DllMain.
    void Install();
    // Unlocks a mission by its number in main.scm: its trigger runs (started by this module if need be) and its marker shows; call it on the game thread.
    void Unlock(unsigned char number);
    // The island of the mission with this number, the farthest one it is played on; Portland for a mission this module leaves alone.
    Islands::Island IslandOf(unsigned char number);
    // True when the mission with this number can be started now: unlocked, its island open and its trigger waiting on its marker; true too for a mission this module leaves alone.
    bool IsPlayable(unsigned char number);
    // Why the mission with this number can or cannot be started now, for the logs: "locked", "island closed", "no trigger", "another mission leads its marker" or "playable".
    const char* StateOf(unsigned char number);
}
