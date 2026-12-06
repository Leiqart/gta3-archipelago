#pragma once

// The player's state, which the slot's save file keeps between sessions ("player" and "progress" lines of docs/protocol.md): money, health, armour, weapons and their ammo, the weapon in hand.
// A game that starts takes the whole saved state on its first frame, before its items; then each change is sent to the GTA3 Client with the count of items applied,
// all read on the same frame, so that the save file always holds values that go together.
namespace Player {
    // True when the player is in the game and free: alive, not arrested, no cutscene or menu, not held by a script.
    bool IsFree();
    // Takes the client's "player" lines and hooks the game's frame; call it once, from DllMain.
    void Install();
    // Puts this weapon (eWeaponType) in the player's hands with the ammo the game's shops give with it, as soon as he is free; false for a number that is no weapon he can hold.
    // Call it on the game thread, for an item received.
    bool GiveWeapon(int weapon);
    // True while weapons received wait to be put in the player's hands: the items count holds them and the player not yet, so the game is not saved then.
    bool HasPendingGifts();
}
