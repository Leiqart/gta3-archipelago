#pragma once

// Our slot's options that change how the game plays, as the client sends them from the room's slot data; the game's way until it does.
namespace Options {
    // Takes the client's "option <name> <value>" lines, at the main menu too, so a game starts knowing them; call it once, from DllMain.
    void Install();
    // need_money: Bomb Da Base: Act II and The Exchange ask for their money, as in the game; true until the client says otherwise.
    bool NeedMoney();
    // island_unlocks: the Progressive Island items open the islands, and Last Requests and A Drop in the Ocean open none; false (the story opens them) until the client says otherwise.
    bool IslandItems();
}
