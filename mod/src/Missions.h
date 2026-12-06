#pragma once
#include <functional>
#include <string>

// The game's missions seen from outside: events when one starts, runs, passes or fails; everything runs on the game thread.
namespace Missions {
    // Hooks the game loop so that the events fire; call it once, from DllMain, before the game starts.
    void Install();

    // Called when a mission starts, with its SCRIPT_NAME in lowercase as the game stores it ("eight").
    void OnMissionStart(std::function<void(const std::string& name)> callback);
    // Called every frame while a mission runs.
    void OnMissionUpdate(std::function<void(const std::string& name)> callback);
    // Called when the game registers a mission as passed, with the GXT key it registers ("LM1" for Give Me Liberty and Luigi's Girls).
    void OnMissionPassed(std::function<void(const std::string& name, const std::string& key)> callback);
    // Called when a mission ends without being passed: failed, wasted or busted; the intro, which has nothing to pass, is left out.
    void OnMissionFailed(std::function<void(const std::string& name)> callback);

    // The SCRIPT_NAME of the mission running now, empty between missions.
    const std::string& Running();
    // The running mission's number in main.scm, as LOAD_AND_LAUNCH_MISSION_INTERNAL numbers it; -1 between missions.
    int RunningNumber();
    // True between missions: no mission runs, and main.scm's OnAMissionFlag is clear (no side job either).
    bool Between();
}
