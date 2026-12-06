#pragma once
#include <string>
#include <vector>
#include "CVector.h"
#include "eScriptCommands.h"

// The game's own data/main.scm, read once on first use: the main part, which the game loads at ScriptSpace[0], then each mission's code.
namespace MainScript {
    // The type byte main.scm writes before an argument's value: a 32-bit number, a global variable, an 8-bit number, a coordinate (16 bits, in sixteenths).
    constexpr char kInt32 = 1, kGlobal = 2, kInt8 = 4, kCoordinate = 6;
    // LOAD_AND_LAUNCH_MISSION copies a mission to ScriptSpace[SIZE_MAIN_SCRIPT]: a negative jump counts from there, a positive one from ScriptSpace[0].
    constexpr unsigned int kMissionBase = 131072;
    // A command as main.scm stores it, to search the file for: its opcode in 2 bytes, low byte first, then its arguments.
    std::string Command(eScriptCommands opcode, const std::string& arguments = "");
    // A global variable argument, by the byte offset in ScriptSpace main.scm numbers it with (g528 is 528).
    std::string Global(unsigned short offset);
    // An 8-bit number argument.
    std::string Int8(signed char value);
    // A 32-bit number argument, as a jump's target is written.
    std::string Int32(int value);
    // A global variable of the game being played, in ScriptSpace, by the byte offset main.scm numbers it with.
    int& Variable(unsigned int offset);
    // Writes these bytes at this distance from the start of each match of the pattern in the main part of the game's copy, where it still matches the file; returns how many it changed.
    int PatchMain(const std::string& pattern, std::size_t at, const std::string& bytes);
    // The whole file; empty if it could not be read.
    const std::string& Bytes();
    // The size of the main part: positions below it are the same in the file and in ScriptSpace.
    std::size_t MainSize();
    // Each mission's code by mission number, as LOAD_AND_LAUNCH_MISSION_INTERNAL numbers them; empty for one the header points outside the file.
    const std::vector<std::string>& Missions();
    // Reads the three coordinate arguments (x, y, z) at this position of main.scm into place; false when other arguments are there.
    bool ReadPlace(const std::string& code, std::size_t at, CVector& place);
    // True when a text key starts at this position: 1 to 7 of A-Z, 0-9 or _, then a zero byte.
    bool IsKeyAt(const std::string& code, std::size_t at);
    // Starts a script at this position of ScriptSpace, through plugin-sdk's START_NEW_SCRIPT command; it runs from the next frame on.
    void StartScript(unsigned int ip);
    // A mission's name from its code: its first SCRIPT_NAME (opcode 0x03A4 and the name), in lowercase as the game stores it ("luigi2"); empty if it has none.
    std::string ScriptName(const std::string& code);
}
