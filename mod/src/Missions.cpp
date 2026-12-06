#include <windows.h>
#include <cctype>
#include <cstring>
#include <vector>
#include "plugin.h"
#include "CRunningScript.h"
#include "CStats.h"
#include "CTheScripts.h"
#include "Log.h"
#include "MainScript.h"
#include "Missions.h"

namespace {
    // The functions registered for each event, called in the order they were registered.
    std::vector<std::function<void(const std::string&)>> g_onStart;
    std::vector<std::function<void(const std::string&)>> g_onUpdate;
    std::vector<std::function<void(const std::string&, const std::string&)>> g_onPassed;
    std::vector<std::function<void(const std::string&)>> g_onFailed;

    // The mission running now, and what the game's pass counters said when it started.
    std::string g_running;
    int g_passedCountAtStart = 0;
    std::string g_passedNameAtStart;
    bool g_passed = false;

    // The script of the running mission: LOAD_AND_LAUNCH_MISSION marks it m_bIsMission; nullptr between missions.
    CRunningScript* MissionScript() {
        for (CRunningScript* script = CTheScripts::pActiveScripts; script; script = script->m_pNext) {
            if (script->m_bIsMission) return script;
        }
        return nullptr;
    }

    using MainScript::kMissionBase;

    // The running mission's code, found by matching the start of its slot in ScriptSpace; behind it in memory lie the next missions of the file.
    const std::string* RunningMissionCode() {
        const std::vector<std::string>& missions = MainScript::Missions();
        const char* slot = reinterpret_cast<const char*>(CTheScripts::ScriptSpace + kMissionBase);
        for (const std::string& code : missions) {
            if (code.size() >= 64 && std::memcmp(slot, code.data(), 64) == 0) return &code;
        }
        return nullptr;
    }

    // A just-launched mission is still called "noname": its name is read from its code's first SCRIPT_NAME (opcode 0x03A4 and the name), in lowercase as the game stores it.
    // Most missions start with it, but some name themselves later: JOEY1 starts with GOSUB and runs SCRIPT_NAME at byte 59, too late to be skipped at launch.
    std::string NameFromCode() {
        const unsigned char* slot = CTheScripts::ScriptSpace + kMissionBase;
        if (*reinterpret_cast<const unsigned short*>(slot) == 0x03A4) {
            std::string name;
            for (int i = 2; i < 10 && slot[i]; ++i) name += static_cast<char>(std::tolower(slot[i]));
            return name;
        }
        const std::string* code = RunningMissionCode();
        return code ? MainScript::ScriptName(*code) : "";
    }

    // The mission's name, from the moment LOAD_AND_LAUNCH_MISSION starts it; empty while there is none.
    std::string MissionName() {
        CRunningScript* script = MissionScript();
        if (!script) return "";
        if (std::strcmp(script->m_szName, "noname") != 0) return script->m_szName;
        return NameFromCode();
    }

    // REGISTER_MISSION_PASSED writes the key in LastMissionPassedName and counts the pass: either change means the mission was passed.
    bool PassRegisteredSinceStart() {
        return CStats::MissionsPassed != g_passedCountAtStart || g_passedNameAtStart != CStats::LastMissionPassedName;
    }

    void StartMission(const std::string& name) {
        g_running = name;
        g_passedCountAtStart = CStats::MissionsPassed;
        g_passedNameAtStart = CStats::LastMissionPassedName;
        g_passed = false;
        Log::Write("Mission started: " + name);
        for (auto& callback : g_onStart) callback(name);
    }

    void EndMission() {
        const std::string name = g_running;
        g_running.clear();
        if (g_passed || name == "intro") return;
        Log::Write("Mission failed: " + name);
        for (auto& callback : g_onFailed) callback(name);
    }

    // Fires the passed event once, as soon as the game has registered the pass.
    void CheckPassed() {
        if (g_running.empty() || g_passed || !PassRegisteredSinceStart()) return;
        g_passed = true;
        const std::string key = CStats::LastMissionPassedName;
        Log::Write("Mission passed: " + g_running + " (" + key + ")");
        for (auto& callback : g_onPassed) callback(g_running, key);
    }

    // Once per frame on the game thread, after the scripts have run: compares the running mission with the previous frame.
    void Process() {
        // A mission registers its pass and terminates in the same frame, so look for the pass before deciding that it ended without one.
        CheckPassed();
        const std::string name = MissionName();
        if (!g_running.empty() && name != g_running) EndMission();
        if (g_running.empty() && !name.empty()) StartMission(name);
        if (g_running.empty()) return;
        CheckPassed();
        for (auto& callback : g_onUpdate) callback(g_running);
    }
}

void Missions::Install() {
    plugin::Events::gameProcessEvent += Process;
}

void Missions::OnMissionStart(std::function<void(const std::string&)> callback) { g_onStart.push_back(std::move(callback)); }
void Missions::OnMissionUpdate(std::function<void(const std::string&)> callback) { g_onUpdate.push_back(std::move(callback)); }
void Missions::OnMissionPassed(std::function<void(const std::string&, const std::string&)> callback) { g_onPassed.push_back(std::move(callback)); }
void Missions::OnMissionFailed(std::function<void(const std::string&)> callback) { g_onFailed.push_back(std::move(callback)); }

const std::string& Missions::Running() {
    return g_running;
}

int Missions::RunningNumber() {
    const std::string* code = MissionScript() ? RunningMissionCode() : nullptr;
    return code ? static_cast<int>(code - MainScript::Missions().data()) : -1;
}

bool Missions::Between() {
    return g_running.empty() && MainScript::Variable(CTheScripts::OnAMissionFlag) == 0;
}
