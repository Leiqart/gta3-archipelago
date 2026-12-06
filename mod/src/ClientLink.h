#pragma once
#include <functional>
#include <string>

// Our link to the GTA3 Client on 127.0.0.1:2727 (see docs/protocol.md); all of the mod's networking lives here.
namespace ClientLink {
    // Starts the network thread, which connects to the client and keeps retrying while it is missing.
    void Start();
    // True while the client says it is connected to the room.
    bool IsConnected();
    // Sends one line to the client (see docs/protocol.md); false when the client is not running.
    bool Send(const std::string& message);
    // Hands every line from the client starting with this command ("item", "option", "kill") to this handler, on the game thread; call it from a module's Install.
    // Lines wait for a game to run, unless beforeGame is set: those also reach their handler at the main menu, before any game is loaded.
    void On(const std::string& command, std::function<void(const std::string& line)> handler, bool beforeGame = false);
    // Calls this function on the game thread each time the room connects while a game runs, or on a game's first frame if it connected at the menu; call it from a module's Install.
    void OnRoomConnected(std::function<void()> callback);
    // Hooks the game's frame and the menu's, where the handlers run; call it once, from DllMain.
    void Install();
}
