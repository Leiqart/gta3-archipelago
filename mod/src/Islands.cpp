#include <algorithm>
#include <cstring>
#include <optional>
#include <string>
#include <vector>
#include "plugin.h"
#include "CStats.h"
#include "CTheScripts.h"
#include "CTimer.h"
#include "Checks.h"
#include "Islands.h"
#include "Log.h"
#include "MainScript.h"
#include "Missions.h"
#include "Options.h"
#include "Player.h"

namespace {
    using Islands::Island;
    using MainScript::Command;
    using MainScript::Global;
    using MainScript::Int8;
    constexpr std::size_t npos = std::string::npos;

    // The text key Give Me Liberty registers: the intro breaks the bridge that Staunton Island's opening mends, so no island opens before it is over.
    const std::string kIntroKey = "LM1";
    // The value the patched lock-out test compares Staunton Island's flag with instead: main.scm only gives it 0 and 1.
    constexpr char kNeverOpen = -1;
    // Game milliseconds an opening has to run in: it runs whole on the next frame, as it never waits.
    constexpr unsigned int kOpeningTime = 5000;

    // ----- Reading main.scm: each test says whether a command starts at this position of a mission's code.

    // SET_VAR_INT <flag> 1, a global set to 1, as main.scm writes it.
    std::string SetToOne(unsigned short flag) {
        return Command(COMMAND_SET_VAR_INT, Global(flag) + Int8(1));
    }

    // IF <flag> == value, as main.scm writes it up to its jump's target: ANDOR 0, IS_INT_VAR_EQUAL_TO_NUMBER, GOTO_IF_FALSE.
    std::string IfEqual(unsigned short flag, signed char value) {
        return Command(COMMAND_ANDOR, Int8(0)) + Command(COMMAND_IS_INT_VAR_EQUAL_TO_NUMBER, Global(flag) + Int8(value)) + Command(COMMAND_GOTO_IF_FALSE) + MainScript::kInt32;
    }

    // Sizes in main.scm: SET <flag> 1, a jump's target (a 32-bit number), three coordinates, and SWITCH_ROADS_ON with its two corners.
    const std::size_t kSetSize = SetToOne(0).size();
    constexpr std::size_t kTargetSize = 4;
    constexpr std::size_t kPlaceSize = 9;
    const std::size_t kRoadsSize = Command(COMMAND_SWITCH_ROADS_ON).size() + 2 * kPlaceSize;

    // True when these bytes start at this position of the code.
    bool StartsWith(const std::string& code, std::size_t at, const std::string& bytes) {
        return at <= code.size() && code.compare(at, bytes.size(), bytes) == 0;
    }

    // The global an argument names at this position (its type byte, then 2 bytes); 0 when no global is there.
    unsigned short GlobalAt(const std::string& code, std::size_t at) {
        unsigned short flag = 0;
        if (at < code.size() && at + 3 <= code.size() && code[at] == MainScript::kGlobal) std::memcpy(&flag, code.data() + at + 1, sizeof(flag));
        return flag;
    }

    // The flag a SET <flag> 1 starting here sets; 0 when none starts here.
    unsigned short SetToOneAt(const std::string& code, std::size_t at) {
        if (at == npos) return 0;
        const unsigned short flag = GlobalAt(code, at + Command(COMMAND_SET_VAR_INT).size());
        return flag && StartsWith(code, at, SetToOne(flag)) ? flag : 0;
    }

    // The flag an IF <flag> == value starting here tests; 0 when none starts here.
    unsigned short IfEqualAt(const std::string& code, std::size_t at, signed char value) {
        const unsigned short flag = GlobalAt(code, at + Command(COMMAND_ANDOR, Int8(0)).size() + Command(COMMAND_IS_INT_VAR_EQUAL_TO_NUMBER).size());
        return flag && StartsWith(code, at, IfEqual(flag, value)) ? flag : 0;
    }

    // True when SWITCH_ROADS_ON and its two corners (six coordinates) start here.
    bool RoadsOnAt(const std::string& code, std::size_t at) {
        const std::size_t corners = at + Command(COMMAND_SWITCH_ROADS_ON).size();
        CVector corner;
        return StartsWith(code, at, Command(COMMAND_SWITCH_ROADS_ON)) && MainScript::ReadPlace(code, corners, corner) && MainScript::ReadPlace(code, corners + kPlaceSize, corner);
    }

    // The first position from this one where the pattern starts and the test says yes; npos when there is none.
    template <typename Test>
    std::size_t FindWhere(const std::string& code, const std::string& pattern, std::size_t from, Test test) {
        for (std::size_t at = code.find(pattern, from); at != npos; at = code.find(pattern, at + 1)) {
            if (test(at)) return at;
        }
        return npos;
    }

    // ----- The openings: how the story opens each island, found in main.scm when the first game starts.

    // A stretch of a mission's code, from begin to end; npos when not found.
    struct Piece {
        std::size_t begin = npos, end = npos;
    };

    // How the story opens one island.
    struct Opening {
        // The mission whose passed routine opens it, by number, the global it sets to 1 there (g832, g836), and where it sets it.
        int mission = -1;
        unsigned short flag = 0;
        std::size_t flagAt = npos;
        // The commands that open it, from INDUSTRIAL_PASSED or COMMERCIAL_PASSED to the end of the SWITCH_ROADS_ON that close them (bridge, barriers, roads).
        Piece commands;
        // Staunton Island only: the barriers to Shoreside Vale that Last Requests makes in its body unless made already (IF g1712 == 0 up to SET g1712 1).
        Piece barriers;
    };
    Opening g_staunton, g_shoreside;
    // Whether both openings were found: without them, the items cannot open the islands.
    bool g_found = false;

    Opening& OpeningOf(Island island) {
        return island == Islands::kStaunton ? g_staunton : g_shoreside;
    }

    // The end of an opening that starts here: right after the run of SWITCH_ROADS_ON that closes it.
    std::size_t AfterRoads(const std::string& code, std::size_t from) {
        std::size_t at = FindWhere(code, Command(COMMAND_SWITCH_ROADS_ON), from, [&](std::size_t start) { return RoadsOnAt(code, start); });
        while (at != npos && RoadsOnAt(code, at)) at += kRoadsSize;
        return at;
    }

    // Finds an opening by the command that marks its island open in the game's stats (each run by one mission only), right after SET <flag> 1, or after it and the passed tune.
    Opening FindOpening(const std::string& passed) {
        const std::string tune = Command(COMMAND_PLAY_MISSION_PASSED_TUNE, Int8(1));
        const std::vector<std::string>& missions = MainScript::Missions();
        for (std::size_t number = 0; number < missions.size(); ++number) {
            const std::string& code = missions[number];
            const auto flagBefore = [&](std::size_t at) {
                if (at >= tune.size() && StartsWith(code, at - tune.size(), tune)) at -= tune.size();
                return at >= kSetSize ? at - kSetSize : npos;
            };
            const std::size_t at = FindWhere(code, passed, 0, [&](std::size_t start) { return SetToOneAt(code, flagBefore(start)) != 0; });
            if (at == npos) continue;
            Opening opening;
            opening.mission = static_cast<int>(number);
            opening.flagAt = flagBefore(at);
            opening.flag = SetToOneAt(code, opening.flagAt);
            opening.commands = {at, AfterRoads(code, at)};
            return opening;
        }
        return {};
    }

    // Finds the barriers' block in Last Requests' code: the IF <flag> == 0 whose block starts with CREATE_OBJECT_NO_OFFSET, up to the end of SET <flag> 1.
    Piece FindBarriers(const std::string& code) {
        const std::string create = Command(COMMAND_CREATE_OBJECT_NO_OFFSET);
        const auto guardsObjects = [&](std::size_t at) {
            const unsigned short flag = IfEqualAt(code, at, 0);
            return flag && StartsWith(code, at + IfEqual(flag, 0).size() + kTargetSize, create);
        };
        const std::size_t begin = FindWhere(code, Command(COMMAND_ANDOR, Int8(0)), 0, guardsObjects);
        if (begin == npos) return {};
        const std::string made = SetToOne(IfEqualAt(code, begin, 0));
        const std::size_t madeAt = code.find(made, begin);
        return madeAt == npos ? Piece{} : Piece{begin, madeAt + made.size()};
    }

    // Finds both openings, once, and writes what it found.
    void FindOpenings() {
        g_staunton = FindOpening(Command(COMMAND_INDUSTRIAL_PASSED));
        g_shoreside = FindOpening(Command(COMMAND_COMMERCIAL_PASSED));
        if (g_staunton.mission >= 0) g_staunton.barriers = FindBarriers(MainScript::Missions()[g_staunton.mission]);
        g_found = g_staunton.commands.end != npos && g_shoreside.commands.end != npos && g_staunton.barriers.end != npos;
        if (!g_found) {
            Log::Write("Islands: could not find the openings in main.scm: the Progressive Island items cannot open the islands");
            return;
        }
        for (const Island island : {Islands::kStaunton, Islands::kShoreside}) {
            const Opening& o = OpeningOf(island);
            Log::Write("Islands: " + Islands::Name(island) + " opens in mission " + std::to_string(o.mission) + ", which sets g" + std::to_string(o.flag) + " at " + std::to_string(o.flagAt) +
                       " and opens it from " + std::to_string(o.commands.begin) + " to " + std::to_string(o.commands.end) +
                       (o.barriers.begin != npos ? ", with the barriers from " + std::to_string(o.barriers.begin) + " to " + std::to_string(o.barriers.end) : ""));
        }
    }

    // ----- Changing the game's copy of main.scm.

    // Writes a command into the mission slot, at this position of the mission's code.
    void WriteInSlot(std::size_t at, const std::string& command) {
        std::memcpy(CTheScripts::ScriptSpace + MainScript::kMissionBase + at, command.data(), command.size());
    }

    // A GOTO to this position of a mission's code (a negative target counts from the mission's base); as long as SET <flag> 1, the shortest stretch it is written over.
    std::string JumpTo(std::size_t target) {
        return Command(COMMAND_GOTO, MainScript::Int32(-static_cast<int>(target)));
    }

    // Makes the mission in the slot jump over this stretch of its code.
    void Skip(const Piece& piece) {
        WriteInSlot(piece.begin, JumpTo(piece.end));
    }

    // Whether this game's copy of main.scm has its Portland triggers kept open.
    bool g_triggersKept = false;

    // With island_unlocks items, Staunton Island's opening ends no Portland trigger: their lock-out test compares its flag with a value it never takes, in this game's copy (a save keeps only variables).
    void KeepPortlandTriggers() {
        g_triggersKept = true;
        // The test 21 triggers of Portland and Salvatore end on once Staunton Island is open and their mission not passed: IF both of, g832 == 1, then their own flag == 0.
        const std::string test = Command(COMMAND_ANDOR, Int8(1)) + Command(COMMAND_IS_INT_VAR_EQUAL_TO_NUMBER, Global(g_staunton.flag) + Int8(1));
        const int kept = MainScript::PatchMain(test, test.size() - 1, std::string(1, kNeverOpen));
        Log::Write("Islands: Staunton Island's opening ends no trigger of Portland in this game: patched the lock-out test of " + std::to_string(kept) + " triggers");
    }

    // A mission starts, before its first command: with island_unlocks items, an opener jumps over SET <flag> 1 and its opening, and keeps the rest (passed flag, tune, reward, triggers started).
    void OnMissionStart(const std::string& name) {
        if (!Options::IslandItems() || !g_found) return;
        const int number = Missions::RunningNumber();
        for (const Island island : {Islands::kStaunton, Islands::kShoreside}) {
            const Opening& opening = OpeningOf(island);
            if (number != opening.mission) continue;
            Skip({opening.flagAt, opening.flagAt + kSetSize});
            Skip(opening.commands);
            Log::Write("Islands: " + name + " does not open " + Islands::Name(island) + " in this game, the Progressive Island items do");
        }
    }

    // ----- Opening the islands the items open.

    // How far the items received open the islands: 0 none, 1 Staunton Island, 2 Shoreside Vale too; for every game of the session, as the items are applied once.
    int g_wanted = 0;
    // The island whose opening runs, and since when; none between openings.
    std::optional<Island> g_running;
    unsigned int g_runningSince = 0;
    // Whether an opening ran without opening its island: the items open no more this session.
    bool g_failed = false;

    // The next island the items open that is still closed, Staunton Island first; none when all they open are open.
    std::optional<Island> NextToOpen() {
        for (const Island island : {Islands::kStaunton, Islands::kShoreside}) {
            if (g_wanted >= island && !Islands::IsOpen(island)) return island;
        }
        return std::nullopt;
    }

    // Runs an island's opening from the mission slot, free between missions: the opener's code is copied there so its jumps land as in the mission, and the opening ends on TERMINATE_THIS_SCRIPT.
    void Replay(Island island) {
        const Opening& opening = OpeningOf(island);
        const std::string& code = MainScript::Missions()[opening.mission];
        std::memcpy(CTheScripts::ScriptSpace + MainScript::kMissionBase, code.data(), code.size());
        std::size_t start = opening.commands.begin;
        if (opening.barriers.begin != npos) {
            // Staunton Island: the barriers' block first, then a GOTO to the commands.
            WriteInSlot(opening.barriers.end, JumpTo(opening.commands.begin));
            start = opening.barriers.begin;
        }
        WriteInSlot(opening.commands.end, Command(COMMAND_TERMINATE_THIS_SCRIPT));
        // The flag is set here rather than replayed: in Last Requests, the passed tune lies between it and the commands.
        MainScript::Variable(opening.flag) = 1;
        // The new script runs first on the next frame, as START_NEW_SCRIPT puts it at the head of the active scripts: it ends before a trigger can launch a mission into the slot.
        MainScript::StartScript(MainScript::kMissionBase + static_cast<unsigned int>(start));
        g_running = island;
        g_runningSince = CTimer::m_snTimeInMilliseconds;
        Log::Write("Islands: opening " + Islands::Name(island));
    }

    // Follows the opening that runs: done once its island is open; past kOpeningTime, the items open no more islands.
    void FollowOpening() {
        if (Islands::IsOpen(*g_running)) Log::Write("Islands: " + Islands::Name(*g_running) + " is open");
        else if (CTimer::m_snTimeInMilliseconds - g_runningSince < kOpeningTime) return;
        else {
            g_failed = true;
            Log::Write("Islands: the opening of " + Islands::Name(*g_running) + " ran, but it stayed closed: the items open no more islands this session");
        }
        g_running.reset();
    }

    // A game starts, new or loaded (CTheScripts::Init, once main.scm is loaded): the openings are found on the first one, and the triggers kept open.
    void OnGameStarts() {
        static bool searched = false;
        if (!searched) {
            searched = true;
            FindOpenings();
        }
        g_triggersKept = false;
        g_running.reset();
        if (Options::IslandItems()) KeepPortlandTriggers();
    }

    // Once per frame, with island_unlocks items: keeps a late option's triggers open, then follows the opening that runs, or starts the next one once the player is free between missions.
    void Process() {
        if (!Options::IslandItems()) return;
        if (!g_triggersKept) KeepPortlandTriggers();
        if (g_running) FollowOpening();
        else if (Islands::Pending() && Player::IsFree() && Missions::Between()) Replay(*NextToOpen());
    }
}

void Islands::Install() {
    // initScriptsEvent follows CTheScripts::Init, before the save's variables are loaded into the main part.
    plugin::Events::initScriptsEvent += OnGameStarts;
    Missions::OnMissionStart(OnMissionStart);
    plugin::Events::gameProcessEvent += Process;
}

void Islands::Unlock(int count) {
    const int wanted = std::clamp(count, 0, static_cast<int>(kShoreside));
    if (wanted <= g_wanted) return;
    g_wanted = wanted;
    Log::Write("Islands: the items open the islands up to " + Name(static_cast<Island>(wanted)) + (Options::IslandItems() ? "" : ", but island_unlocks is story: the story opens them"));
}

bool Islands::IsOpen(Island island) {
    if (island == kStaunton) return CStats::IndustrialPassed != 0;
    if (island == kShoreside) return CStats::CommercialPassed != 0;
    return true;
}

bool Islands::StaysClosed(Island island) {
    return !IsOpen(island) && !(Options::IslandItems() && g_wanted >= island);
}

std::string Islands::Name(Island island) {
    return island == kStaunton ? "Staunton Island" : island == kShoreside ? "Shoreside Vale" : "Portland";
}

bool Islands::Pending() {
    return Options::IslandItems() && g_found && !g_failed && (g_running || (Checks::IsPassed(kIntroKey) && NextToOpen()));
}
