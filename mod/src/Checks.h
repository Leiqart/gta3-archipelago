#pragma once
#include <string>
#include <vector>

// The missions the player passes, sent to the GTA3 Client as "check <key>" (see docs/protocol.md), which knows which ones are locations.
namespace Checks {
    // Listens to the missions passed and sends the checks again whenever the room connects; call it once, from DllMain, after Missions::Install.
    void Install();
    // The text keys of the missions passed in this game, the loaded save's included, as the room's save keeps them.
    const std::vector<std::string>& Passed();
    // True when this game has passed the mission that registers this text key.
    bool IsPassed(const std::string& key);
    // The missions a loaded save had passed: counted as passed, so their checks are sent again with the others when the room connects, on the game's first frame at the latest.
    void Restore(const std::vector<std::string>& keys);
}
