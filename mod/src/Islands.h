#pragma once
#include <string>

// The islands past Portland: Last Requests opens Staunton Island and A Drop in the Ocean Shoreside Vale, as in the game, or with island_unlocks items the Progressive Island items do, replaying those openings.
namespace Islands {
    // The three islands, in the order they open; a mission's island is the farthest one it is played on, as missions.py says.
    enum Island : unsigned char { kPortland, kStaunton, kShoreside };
    // Hooks the game's script start, the missions' start and the frame; call it once, from DllMain, after Missions::Install.
    void Install();
    // An "island <count>" item: with island_unlocks items, the islands up to this one open (1 Staunton Island, 2 Shoreside Vale) once the player is free between missions; call it on the game thread.
    void Unlock(int count);
    // True when this island is open in the game being played: Portland always, the others once their opening has run (CStats' IndustrialPassed and CommercialPassed, which the save keeps).
    bool IsOpen(Island island);
    // True when this island is closed and no item received opens it: in the story, until its mission is passed.
    bool StaysClosed(Island island);
    // The island's name as the player reads it ("Staunton Island").
    std::string Name(Island island);
    // True while an island an item opens waits for the player to be free between missions: the game is not saved before it opens.
    bool Pending();
}
