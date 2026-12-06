#include <algorithm>
#include <string>
#include <vector>
#include "Checks.h"
#include "ClientLink.h"
#include "Log.h"
#include "Missions.h"

namespace {
    // The text keys of the missions passed since the game started.
    std::vector<std::string> g_passed;

    // Sends one check to the client, which looks up its location and forwards it to the room.
    void Send(const std::string& key) {
        const bool sent = ClientLink::Send("check " + key);
        Log::Write("Check " + key + (sent ? " sent to the client" : " not sent: the client is not running"));
    }

    // A mission passed: its key is sent, whether or not it is a location; the client knows which ones are.
    void OnMissionPassed(const std::string&, const std::string& key) {
        if (!Checks::IsPassed(key)) g_passed.push_back(key);
        Send(key);
    }
}

void Checks::Install() {
    Missions::OnMissionPassed(OnMissionPassed);
    // The client drops the checks it gets without a room, so all of them are sent again when the room connects (it ignores those it has).
    ClientLink::OnRoomConnected([] {
        for (const std::string& key : g_passed) Send(key);
    });
}

const std::vector<std::string>& Checks::Passed() {
    return g_passed;
}

bool Checks::IsPassed(const std::string& key) {
    return std::find(g_passed.begin(), g_passed.end(), key) != g_passed.end();
}

void Checks::Restore(const std::vector<std::string>& keys) {
    for (const std::string& key : keys) {
        if (!IsPassed(key)) g_passed.push_back(key);
    }
}
