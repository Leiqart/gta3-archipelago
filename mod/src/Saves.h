#pragma once

// The room's one save: GTA III's own save of the whole city (GTA3sf1.b, in the room's folder the GTA3 Client gives with "save_dir"), made after each mission passed,
// and loaded by Continue Archipelago; next to it, GTA3sf1.ap keeps what Archipelago needs of that moment: the count of items applied and the missions passed.
namespace Saves {
    // Takes the client's "save_dir" line and hooks the game's frames and saves; call it once, from DllMain, before ClientLink::Install, so a frame classifies its game first.
    void Install();
    // True once the client has said where the room's save lives; until then the main menu shows Processing.
    bool Ready();
    // True when the room has its save, so the main menu offers Continue Archipelago.
    bool HasSave();
    // True when the game being played was loaded from the room's save, not started anew: it keeps its own money and weapons, and its items count from SavedGivenIndex.
    bool GameLoaded();
    // The count of items the loaded save had applied when it was made.
    int SavedGivenIndex();
    // True while a mission is passed and its save waits for the player to be free and on foot.
    bool Pending();
    // How many saves this session has made after missions.
    int SavedThisSession();
}
