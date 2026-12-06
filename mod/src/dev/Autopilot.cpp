#include <windows.h>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#include "plugin.h"
#include "CCamera.h"
#include "CCredits.h"
#include "CCutsceneMgr.h"
#include "CGame.h"
#include "CMenuManager.h"
#include "CPad.h"
#include "CPlayerInfo.h"
#include "CPlayerPed.h"
#include "CPools.h"
#include "CRunningScript.h"
#include "CTheScripts.h"
#include "CTheZones.h"
#include "CTimer.h"
#include "CVehicle.h"
#include "CWanted.h"
#include "CWorld.h"
#include "common.h"
#include "extensions/ScriptCommands.h"
#include "../ClientLink.h"
#include "../Islands.h"
#include "../Log.h"
#include "../MainScript.h"
#include "../Markers.h"
#include "../Missions.h"
#include "../Saves.h"
#include "Actions.h"
#include "Autopilot.h"
#include "Recorder.h"
#include "Settings.h"
#include "Sheets.h"

namespace {
    // F8 pauses the autopilot; it plays as soon as a dev build starts, and pauses itself when it is stuck.
    bool g_paused = false;

    // Crash reports written so far, a few at most in case one exception repeats.
    std::atomic<int> g_crashesLogged{0};

    // The module holding this address and the offset in it, like "gta3.exe+0x55CE"; empty when no module holds it.
    std::string Where(std::uintptr_t address) {
        HMODULE module = nullptr;
        if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<const char*>(address), &module)) return "";
        char path[MAX_PATH] = {};
        GetModuleFileNameA(module, path, MAX_PATH);
        const char* name = std::strrchr(path, '\\') ? std::strrchr(path, '\\') + 1 : path;
        char where[MAX_PATH + 16];
        std::snprintf(where, sizeof(where), "%s+0x%lX", name, static_cast<unsigned long>(address - reinterpret_cast<std::uintptr_t>(module)));
        return where;
    }

    // True when the bytes before this address in a module are a CALL (E8 and 4 bytes, or FF with a register, memory or displacement form): it is then a return address.
    bool FollowsACall(std::uintptr_t address) {
        const auto* code = reinterpret_cast<const unsigned char*>(address);
        if (code[-5] == 0xE8) return true;
        return (code[-2] == 0xFF && (code[-1] & 0x38) == 0x10) || (code[-3] == 0xFF && (code[-2] & 0x38) == 0x10) || (code[-6] == 0xFF && (code[-5] & 0x38) == 0x10);
    }

    // The return addresses found on the crashed thread's stack, newest first: a rough call stack, enough to tell which game function called the one that crashed.
    std::string CallStack(const CONTEXT& context) {
        const auto* top = reinterpret_cast<const std::uintptr_t*>(context.Esp);
        const auto* base = reinterpret_cast<const std::uintptr_t*>(reinterpret_cast<NT_TIB*>(NtCurrentTeb())->StackBase);
        std::string stack;
        int found = 0;
        for (const std::uintptr_t* slot = top; slot < base && slot < top + 1024 && found < 12; ++slot) {
            const std::string where = Where(*slot);
            if (where.empty() || !FollowsACall(*slot)) continue;
            stack += (found++ ? ", " : "") + where;
        }
        return stack.empty() ? "nothing found" : stack;
    }

    // Sees every exception first: writes a fatal one with the module and offset it happened at, so the test loop tells a crash from a game closed by hand.
    LONG CALLBACK LogCrash(EXCEPTION_POINTERS* info) {
        const DWORD code = info->ExceptionRecord->ExceptionCode;
        // Below 0xC0000000 are warnings and notices, and 0xE06D7363 is a C++ exception its code may catch.
        if (code < 0xC0000000 || code == 0xE06D7363 || g_crashesLogged++ >= 3) return EXCEPTION_CONTINUE_SEARCH;
        const auto address = reinterpret_cast<std::uintptr_t>(info->ExceptionRecord->ExceptionAddress);
        const CONTEXT& context = *info->ContextRecord;
        char line[MAX_PATH + 96];
        std::snprintf(line, sizeof(line), "Autopilot: the game crashed, exception 0x%08lX at 0x%08lX (%s)", code, static_cast<unsigned long>(address), Where(address).c_str());
        Log::Write(line);
        std::snprintf(line, sizeof(line), "  registers: eax %08lX, ebx %08lX, ecx %08lX, edx %08lX, esi %08lX, edi %08lX, ebp %08lX, esp %08lX", context.Eax, context.Ebx, context.Ecx, context.Edx, context.Esi, context.Edi, context.Ebp, context.Esp);
        Log::Write(line);
        Log::Write("  called from: " + CallStack(context));
        return EXCEPTION_CONTINUE_SEARCH;
    }

    // The autopilot cannot go on: with quit_on_stuck it writes why and quits for the automatic test loop, else it pauses and records the player's fix.
    void Stuck(const std::string& why) {
        Log::Write("Autopilot: stuck, " + why);
        if (Settings::QuitOnStuck()) {
            Log::Write("Autopilot: quitting the game (quit_on_stuck)");
            ExitProcess(3);
        }
        g_paused = true;
        Actions::Say(L"Autopilot: stuck, paused (F8 to resume)");
        Recorder::Start("the autopilot is stuck, the player takes over");
    }

    // Game time of the next allowed action: after acting, the autopilot gives the game time to react.
    int g_nextStepTime = 0;
    // The end of the run is announced once.
    bool g_runEndSaid = false;
    // What the autopilot saw last; logged each time it changes, so a stuck run shows where it stops.
    std::string g_lastSeen;
    // The player's car on the previous frame, as a pool handle: unlike a pointer, it is safe to look up once the car is gone.
    int g_lastCarHandle = -1;

    // Each time the player gets out of a car, by hand or not, logs where the car stays: the spot a mission accepted, for its scenario.
    void LogCarOnExit() {
        if (CVehicle* car = FindPlayerVehicle()) {
            g_lastCarHandle = CPools::GetVehicleRef(car);
            return;
        }
        if (g_lastCarHandle < 0) return;
        if (CVehicle* left = CPools::GetVehicle(g_lastCarHandle)) Actions::LogPlaceAndHeading("The player got out of a car, which stays at", *left);
        g_lastCarHandle = -1;
    }

    // The new game is started from the main menu only once.
    bool g_gameStarted = false;
    // Each cutscene is skipped only once.
    bool g_cutsceneSkipped = false;
    // Game time of the last change in what the autopilot sees: outside the sheets, 30 s without one means the run is stuck.
    int g_lastChangeTime = 0;
    // Game time of the last sign of progress anywhere (what the autopilot sees, a new step, the player 5 m further), and the player's place then: 2 minutes without one means the run is stuck.
    int g_lastProgressTime = 0;
    CVector g_lastProgressPlace;
    // The sheet of the mission skipped last, until it has ended and its lasting changes are replayed; nullptr when none waits.
    const Sheets::Sheet* g_skipped = nullptr;

    // The sheet with this name if the run skips it, as the pass= setting lists it or it comes before start_at in the run; nullptr otherwise.
    const Sheets::Sheet* SkippedSheet(const std::string& script) {
        if (Settings::Passes(script)) return Sheets::Find(script);
        if (Settings::StartAt().empty()) return nullptr;
        for (const Sheets::Sheet& sheet : Sheets::Run()) {
            if (Settings::StartAt() == sheet.script) return nullptr;
            if (script == sheet.script) return &sheet;
        }
        return nullptr;
    }

    // At the launch of a mission before start_at, before it runs anything: forces it to pass, so it leaves nothing behind for the next one.
    void SkipIfBeforeStart(const std::string& name) {
        const Sheets::Sheet* sheet = SkippedSheet(name);
        if (!sheet) return;
        const std::string why = Settings::Passes(name) ? " as pass= lists it" : " to start at " + Settings::StartAt();
        if (!Actions::ForceMissionPass()) {
            Stuck("could not skip " + name + why);
            return;
        }
        Log::Write("Autopilot: skipped " + name + why);
        g_skipped = sheet;
    }

    bool StartNextMission();

    // Once a skipped mission has ended: replays what it changes for good, then gives back the control and camera its trigger may have taken.
    void FinishSkip() {
        // While a skipped mission still runs, where its script is, every half second: a forced pass should end within a frame or two.
        static int lastTrace = 0;
        if (g_skipped && !Missions::Running().empty() && CTimer::m_snTimeInMilliseconds - lastTrace > 500) {
            lastTrace = CTimer::m_snTimeInMilliseconds;
            for (CRunningScript* script = CTheScripts::pActiveScripts; script; script = script->m_pNext) {
                if (script->m_bIsMission) Log::Write("Autopilot: skipped " + std::string(script->m_szName) + " still runs at byte " + std::to_string(static_cast<int>(script->m_nIp) - 131072) + ", " + std::to_string(script->m_nSP) + " GOSUB(s) open");
            }
        }
        if (!g_skipped || !Missions::Running().empty()) return;
        if (g_skipped->afterSkip) g_skipped->afterSkip();
        Actions::GiveControlBack();
        if (!Settings::Play()) {
            g_skipped = nullptr;
            // On the marker of the mission the run starts at, a spot the autopilot has landed on safely (6 m off it, Luigi's is a roof).
            for (const Sheets::Sheet& sheet : Sheets::Run()) {
                if (Settings::StartAt() == sheet.script && sheet.start) Actions::TeleportTo(*sheet.start);
            }
            Log::Write("Autopilot: the skipped missions are passed, the player plays from here (play=0)");
            return;
        }
        // Its passed routine opened the contact's next missions on this marker, and their triggers wait 250 ms (g20) before looking: going on to the run's next marker at once keeps Luigi 4 from starting after a skipped Drive Misty For Me.
        StartNextMission();
        g_skipped = nullptr;
    }

    // gGameState values of gta3.exe's start-up, as in re3 (plugin-sdk only gives the variable): the logo video, the titles video, the one-time loading.
    constexpr int kLogoVideo = 2, kTitlesVideo = 4, kInitOnce = 5;

    // Wall-clock time of the last game frame the autopilot saw, written by the game thread and read by the watch thread; 0 before the first one.
    std::atomic<unsigned long long> g_lastFrameTick{0};

    // The game's main window: the visible top-level window of this process.
    HWND GameWindow() {
        HWND found = nullptr;
        EnumWindows([](HWND window, LPARAM result) -> BOOL {
            DWORD process = 0;
            GetWindowThreadProcessId(window, &process);
            if (process != GetCurrentProcessId() || !IsWindowVisible(window) || GetWindow(window, GW_OWNER)) return TRUE;
            *reinterpret_cast<HWND*>(result) = window;
            return FALSE;
        }, reinterpret_cast<LPARAM>(&found));
        return found;
    }

    // The game window's own message handler, still called for every message the autopilot lets through.
    WNDPROC g_originalWindowProc = nullptr;

    // Runs before the game's handler: GTA III stops its loop once Windows tells it that it lost the focus, so in unattended runs it is never told.
    LRESULT CALLBACK BackgroundWindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
        if ((message == WM_ACTIVATEAPP && !wParam) || (message == WM_ACTIVATE && LOWORD(wParam) == WA_INACTIVE)) return 0;
        // What asks the game to close, so the test loop tells a window closed by hand from an exit of the game's own.
        if (message == WM_CLOSE) Log::Write("Autopilot: the window was asked to close (closed by hand, Alt+F4, or the taskbar)");
        if (message == WM_SYSCOMMAND && (wParam & 0xFFF0) == SC_CLOSE) Log::Write("Autopilot: the window's close command was used");
        if (message == WM_QUERYENDSESSION || message == WM_ENDSESSION) Log::Write("Autopilot: Windows is ending the session");
        if (message == WM_DESTROY) Log::Write("Autopilot: the window is being destroyed");
        return CallWindowProcA(g_originalWindowProc, window, message, wParam, lParam);
    }

    // Puts BackgroundWindowProc in front of the game's handler, once the game has created its window; true once done.
    bool RunInBackground() {
        HWND window = GameWindow();
        if (!window) return false;
        g_originalWindowProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrA(window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&BackgroundWindowProc)));
        Log::Write(g_originalWindowProc ? "Autopilot: the game keeps running without the focus" : "Autopilot: could not keep the game running without the focus");
        return true;
    }

    // Our own thread, as the start-up runs before any game event: skips the videos like a key press, then watches the session once a second.
    DWORD WINAPI WatchThread(void*) {
        bool background = !Settings::RunInBackground();
        while (gGameState < kInitOnce) {
            if (!background) background = RunInBackground();
            const int state = gGameState;
            if (state == kLogoVideo || state == kTitlesVideo) {
                gGameState = state + 1;
                Log::Write("Autopilot: skipped a start-up video");
            }
            Sleep(50);
        }
        for (;;) {
            Sleep(1000);
            if (!background) background = RunInBackground();
            // No game frame for a minute once the game has started: it froze, or a menu holds it.
            const unsigned long long lastFrame = g_lastFrameTick;
            if (Settings::QuitOnStuck() && lastFrame != 0 && GetTickCount64() - lastFrame > 60000) {
                Log::Write("Autopilot: stuck, no game frame for 60 s (frozen, or held by a menu)");
                Log::Write("Autopilot: quitting the game (quit_on_stuck)");
                ExitProcess(4);
            }
        }
    }

    // Ends the end credits as a player's button does (the last mission only passes once they are over), one second in.
    void SkipCredits() {
        if (!CCredits::bCreditsGoing || CTimer::m_snTimeInMilliseconds - CCredits::CreditsStartTime < 1000) return;
        CCredits::Stop();
        Log::Write("Autopilot: skipped the end credits");
    }

    // Skips a playing cutscene once, only when the game itself lets a player do it: loaded, its flyby camera running, never the ending; one second in.
    void SkipCutscene() {
        if (!CCutsceneMgr::ms_running) {
            g_cutsceneSkipped = false;
            return;
        }
        const CCam& camera = TheCamera.m_asCams[TheCamera.m_nActiveCam];
        if (g_cutsceneSkipped || CCutsceneMgr::ms_cutsceneLoadStatus != 0 || camera.m_nCamMode != MODE_FLYBY) return;
        if (_stricmp(CCutsceneMgr::ms_cutsceneName, "end") == 0 || CCutsceneMgr::GetCutsceneTimeInMilleseconds() < 1000) return;
        CCutsceneMgr::FinishCutscene();
        g_cutsceneSkipped = true;
        Log::Write("Autopilot: skipped a cutscene");
    }

    // One line with everything the autopilot decides on: the running mission, a cutscene, the control flags, the blip, the car.
    std::string WhatISee() {
        const char* running = Actions::RunningMission();
        std::string seen = std::string("mission ") + (running ? running : "none");
        seen += CCutsceneMgr::ms_running ? ", cutscene" : "";
        seen += ", controls disabled flags " + std::to_string(CPad::GetPad(0)->DisablePlayerControls);
        const tRadarTrace* blip = Actions::MissionBlip(false);
        static const char* const kBlipNames[] = {"none", "car", "char", "object", "coord"};
        seen += std::string(", blip ") + (blip && blip->m_nBlipType <= BLIP_COORD ? kBlipNames[blip->m_nBlipType] : "none");
        seen += FindPlayerVehicle() ? ", in a car" : ", on foot";
        return seen;
    }

    // Game time the player was first seen on the marker of the next sheet, its mission not started yet; 0 when off it.
    int g_onMarkerSince = 0;

    // Between missions: walks into the marker of the next sheet not passed yet; returns true when it acted.
    // The island a sheet is played on, 0 Portland, 1 Staunton Island, 2 Shoreside Vale: a side mission's sheet says it, else the game's level of its start marker tells it (a bridge counts as Portland).
    int Island(const Sheets::Sheet& sheet) {
        if (sheet.island || !sheet.start) return sheet.island;
        const int level = CTheZones::GetLevelFromPosition(*sheet.start);
        return level == STAUNTON_ISLAND ? 1 : level == SHORESIDE_VALE ? 2 : 0;
    }

    // True when the sheet's island is open, as a player could not reach it before: by Last Requests and A Drop in the Ocean in the story, by the Progressive Island items with island_unlocks items.
    bool IslandOpen(const Sheets::Sheet& sheet) {
        return Islands::IsOpen(static_cast<Islands::Island>(Island(sheet)));
    }

    // A sheet's mission number in main.scm, found by its script name ("luigi2" is 20), as the markers know missions by number; -1 for none.
    int MissionNumber(const Sheets::Sheet& sheet) {
        static std::map<std::string, int> numbers;
        if (numbers.empty()) {
            const std::vector<std::string>& missions = MainScript::Missions();
            for (std::size_t number = 0; number < missions.size(); ++number) numbers[MainScript::ScriptName(missions[number])] = static_cast<int>(number);
        }
        const auto found = numbers.find(sheet.script);
        return found == numbers.end() ? -1 : found->second;
    }

    // Logged once each time the autopilot finds nothing it can play yet, so a run waiting for an Archipelago unlock shows why.
    bool g_waitingSaid = false;
    // Why the unlocked missions the autopilot waits for cannot be played, as last logged: logged again each time it changes.
    std::string g_waitingWhy;

    // The sheets in the order the autopilot tries them: those of the first= setting, then the others, each group in the run's order.
    std::vector<const Sheets::Sheet*> SheetsInOrder() {
        std::vector<const Sheets::Sheet*> order;
        for (const bool first : {true, false}) {
            for (const Sheets::Sheet& sheet : Sheets::Run()) {
                if (Settings::First(sheet.script) == first) order.push_back(&sheet);
            }
        }
        return order;
    }

    bool StartNextMission() {
        // A mission just passed waits for its save, which needs the player on foot between missions: out of the car, and the next mission after the save.
        if (Saves::Pending()) {
            g_lastChangeTime = g_lastProgressTime = CTimer::m_snTimeInMilliseconds;
            if (!FindPlayerVehicle()) return false;
            Actions::LeaveCarTo(Actions::PlayerPosition() + CVector(4.0f, 0.0f, 0.0f));
            return true;
        }
        bool waiting = false;
        std::string why;
        for (const Sheets::Sheet* next : SheetsInOrder()) {
            const Sheets::Sheet& sheet = *next;
            if (Sheets::Done(sheet) || (Settings::SkipJobs() && sheet.startWithButton) || Settings::Skips(sheet.script)) continue;
            // In an Archipelago run, a mission is played once it is unlocked and its trigger waits on its marker, a side mission once its island is open.
            const int number = MissionNumber(sheet);
            if ((number >= 0 && !Markers::IsPlayable(static_cast<unsigned char>(number))) || !IslandOpen(sheet)) {
                waiting = true;
                const char* state = number >= 0 ? Markers::StateOf(static_cast<unsigned char>(number)) : "island closed";
                if (std::string(state) != "locked") why += std::string(why.empty() ? "" : ", ") + sheet.script + " (" + state + ")";
                continue;
            }
            g_waitingSaid = false;
            if (!sheet.start) {
                const std::string blocked = std::string(sheet.script) + " is playable, but its sheet has no start place";
                if (blocked != g_waitingWhy) Log::Write("Autopilot: " + blocked);
                g_waitingWhy = blocked;
                return false;
            }
            if (sheet.beforeStart) sheet.beforeStart();
            const int now = CTimer::m_snTimeInMilliseconds;
            // Most missions start on foot; a side mission like RC Toyz starts with the player in a vehicle of its model.
            const bool inStartModel = sheet.startModel && FindPlayerVehicle() && plugin::Command<plugin::Commands::IS_PLAYER_IN_MODEL>(CWorld::PlayerInFocus, sheet.startModel);
            // Those triggers want the vehicle got into on the spot (the Patriot challenges flag one driven in): on foot to the start first, then into a new one there.
            if (sheet.startModel && !inStartModel) {
                if (FindPlayerVehicle()) Actions::LeaveCarTo(*sheet.start);
                else if (Actions::Distance2D(Actions::PlayerPosition(), *sheet.start) > 3.0f) Actions::TeleportTo(*sheet.start);
                else Actions::GiveCar(sheet.startModel);
            }
            else if (!sheet.startModel && FindPlayerVehicle()) Actions::LeaveCarTo(*sheet.start);
            else if (Actions::Distance2D(Actions::PlayerPosition(), *sheet.start) > 1.0f) Actions::TeleportTo(*sheet.start);
            else if (sheet.startWithButton && (!g_onMarkerSince || now - g_onMarkerSince < 5000)) {
                // A job starts when its button is pressed in its vehicle, wherever that is.
                if (!g_onMarkerSince) g_onMarkerSince = now;
                Actions::PressSubMissionButton();
            }
            else if (!g_onMarkerSince || now - g_onMarkerSince < 5000) {
                if (!g_onMarkerSince) g_onMarkerSince = now;
                return false;
            } else {
                // A trigger that saw the player on its marker unable to start (CAN_PLAYER_START_MISSION, false while landing from the teleport) waits for them to leave it.
                Log::Write("Autopilot: " + std::string(sheet.script) + " did not start on its marker, stepping off it and back");
                // The RC Toyz triggers also wait for the player to have left the van since the last one (g1632): out of it, and into a new one next.
                if (sheet.startModel) Actions::LeaveCarTo(Actions::PlayerPosition() + CVector(0.0f, 6.0f, 0.0f));
                else Actions::TeleportTo(*sheet.start + CVector(6.0f, 6.0f, 0.0f));
            }
            g_onMarkerSince = 0;
            return true;
        }
        if (waiting) {
            if (!g_waitingSaid) Log::Write("Autopilot: nothing can be played yet, waiting for an unlock");
            g_waitingSaid = true;
            if (why != g_waitingWhy) Log::Write("Autopilot: unlocked but not playable yet: " + (why.empty() ? std::string("none") : why));
            g_waitingWhy = why;
            // Waiting for another player of the room to send an unlock is no sign of being stuck, however long it takes: the stuck clocks wait too.
            g_lastChangeTime = g_lastProgressTime = CTimer::m_snTimeInMilliseconds;
            return false;
        }
        if (!g_runEndSaid) {
            Actions::Say(L"Autopilot: all test missions are passed");
            Log::Write("Autopilot: all test missions are passed");
            g_runEndSaid = true;
            if (Settings::QuitWhenDone()) {
                Log::Write("Autopilot: quitting the game (quit_when_done)");
                ExitProcess(0);
            }
        }
        return false;
    }

    // The sheet the autopilot plays now, the index of its current step, and the game times the sheet and the step began.
    const Sheets::Sheet* g_sheet = nullptr;
    size_t g_step = 0;
    int g_sheetStartTime = 0;
    int g_stepStartTime = 0;

    // A duration in game milliseconds as seconds with one decimal, like "4.2 s".
    std::string Seconds(int milliseconds) {
        return std::to_string(milliseconds / 1000) + "." + std::to_string(milliseconds % 1000 / 100) + " s";
    }

    // The current step for the log, like "luigi2 step 3/6 (respray the car at the Pay 'n' Spray)".
    std::string StepLabel() {
        return std::string(g_sheet->script) + " step " + std::to_string(g_step + 1) + "/" + std::to_string(g_sheet->steps.size()) + " (" + g_sheet->steps[g_step].name + ")";
    }

    // Starts the clock of the current step and writes it to the log.
    void BeginStep() {
        g_stepStartTime = CTimer::m_snTimeInMilliseconds;
        g_lastProgressTime = g_stepStartTime;
        Log::Write("Autopilot: " + StepLabel());
    }

    // Follows the running mission: its sheet starts at the first step, so a failed mission replays from the start; none between missions.
    void FollowSheet(const Sheets::Sheet* sheet) {
        if (sheet == g_sheet) return;
        const int now = CTimer::m_snTimeInMilliseconds;
        if (g_sheet) Log::Write("Autopilot: the " + std::string(g_sheet->script) + " sheet ended after " + Seconds(now - g_sheetStartTime));
        // A step may have made the player invulnerable (Steps::Invulnerable): he is mortal again between sheets.
        if (g_sheet && FindPlayerPed()) plugin::Command<plugin::Commands::SET_CHAR_PROOFS>(CPools::GetPedRef(FindPlayerPed()), 0, 0, 0, 0, 0);
        g_sheet = sheet;
        g_step = 0;
        g_sheetStartTime = now;
        g_lastChangeTime = now;
        if (!sheet) return;
        Log::Write("Autopilot: playing the " + std::string(sheet->script) + " sheet, " + std::to_string(sheet->steps.size()) + " steps");
        BeginStep();
    }

    // The test loop's rules: nothing at all may stay unchanged for 2 minutes; inside a sheet, each step must be done in its time; outside, what the autopilot sees must change within 30 s.
    bool CheckStuck(const std::string& seen, int now) {
        if (now - g_lastProgressTime > 120000) {
            g_lastProgressTime = now;
            Actions::LogWhereIAm();
            const std::string at = g_sheet && g_step < g_sheet->steps.size() ? ", at " + StepLabel() : "";
            Stuck("nothing changed for 120 s (what the autopilot sees, its step, the player's place)" + at + ", the autopilot sees: " + seen);
            return true;
        }
        if (g_sheet && g_step < g_sheet->steps.size()) {
            const int timeout = g_sheet->steps[g_step].timeoutSeconds;
            if (now - g_stepStartTime <= timeout * 1000) return false;
            g_stepStartTime = now;
            Actions::LogWhereIAm();
            Stuck(StepLabel() + " not done after " + std::to_string(timeout) + " s, the autopilot sees: " + seen);
            return true;
        }
        if (now - g_lastChangeTime <= 30000) return false;
        g_lastChangeTime = now;
        Actions::LogWhereIAm();
        // What every contact's trigger checks before it launches a mission: the on-a-mission flag (g828) and CAN_PLAYER_START_MISSION.
        Log::Write("  on a mission flag g828 = " + std::to_string(Actions::ScriptGlobal(828)) + ", can start a mission: " + (plugin::Command<plugin::Commands::CAN_PLAYER_START_MISSION>(CWorld::PlayerInFocus) ? "yes" : "no"));
        Stuck("nothing changed for 30 s, still: " + seen);
        return true;
    }

    // Plays the current sheet: passes every step whose goal is reached, then does the current step's action, at most once every 2 s.
    void PlaySheet(int now) {
        const std::vector<Steps::Step>& steps = g_sheet->steps;
        // Several steps at once when the mission moved faster than the autopilot.
        while (g_step < steps.size() && steps[g_step].goal && steps[g_step].goal()) {
            Log::Write("Autopilot: " + StepLabel() + " done in " + Seconds(now - g_stepStartTime));
            if (++g_step < steps.size()) BeginStep();
        }
        if (g_step >= steps.size() || now < g_nextStepTime || !steps[g_step].action) return;
        steps[g_step].action();
        // Two seconds after each action, so the mission script sees the change before the next one.
        g_nextStepTime = now + 2000;
    }
}

void Autopilot::Update() {
    g_lastFrameTick = GetTickCount64();
    // quit_after_saves: the save checks end each session once the room's save holds enough missions.
    if (Settings::QuitAfterSaves() && Saves::SavedThisSession() >= Settings::QuitAfterSaves()) {
        Log::Write("Autopilot: quitting the game after " + std::to_string(Saves::SavedThisSession()) + " saves (quit_after_saves)");
        ExitProcess(0);
    }
    Recorder::Update();
    const int now = CTimer::m_snTimeInMilliseconds;
    const std::string seen = WhatISee();
    if (seen != g_lastSeen) {
        Log::Write("Autopilot sees: " + seen);
        g_lastSeen = seen;
        g_lastChangeTime = now;
        g_lastProgressTime = now;
    }
    if (Actions::Distance2D(Actions::PlayerPosition(), g_lastProgressPlace) > 5.0f) {
        g_lastProgressPlace = Actions::PlayerPosition();
        g_lastProgressTime = now;
    }
    LogCarOnExit();
    Actions::UpdatePush();
    // A mission the run skips is not played, even for the frames it takes to run its passed routine.
    const char* running = Actions::RunningMission();
    if (running) g_onMarkerSince = 0;
    // The sheet being played is kept while its mission runs, even once done, so a job played on each island finishes its own sheet first.
    const bool keepSheet = running && g_sheet && std::string(running) == g_sheet->script;
    FollowSheet(running && !g_skipped ? (keepSheet ? g_sheet : Sheets::Find(running)) : nullptr);
    // With play=0 the autopilot only finishes the skips at the start of the run.
    if (!Settings::Play()) {
        FinishSkip();
        return;
    }
    if (g_paused) {
        // The clocks stop while the player plays by hand.
        g_lastChangeTime = now;
        g_lastProgressTime = now;
        g_stepStartTime = now;
        return;
    }
    if (CheckStuck(seen, now)) return;
    FinishSkip();
    SkipCutscene();
    SkipCredits();
    // No action during a cutscene, or while a mission script has taken control of the player, and 1.5 s more once it gives it back.
    if (CCutsceneMgr::ms_running || CPad::GetPad(0)->DisablePlayerControls) {
        g_nextStepTime = now + 1500;
        return;
    }
    if (g_sheet) PlaySheet(now);
    else if (!running && now >= g_nextStepTime && StartNextMission()) g_nextStepTime = now + 2000;
}

namespace {
    // How many times in a row each mission of the run has failed: a mission that keeps failing replays forever without ever being stuck.
    std::map<std::string, int> g_failuresInARow;

    // A failed mission replays from its first step; the second failure in a row stops the run, with the step it failed at.
    void OnRunMissionFailed(const std::string& name) {
        if (!Sheets::Find(name)) return;
        const std::string at = g_sheet && name == g_sheet->script && g_step < g_sheet->steps.size() ? " at " + StepLabel() : "";
        Log::Write("Autopilot: " + name + " failed" + at);
        // Whether the game ended it by the player's death or arrest, the only ways most missions fail, with what led there.
        const CPlayerInfo& info = CWorld::Players[CWorld::PlayerInFocus];
        const char* state = info.m_nPlayerState == PLAYERSTATE_HASDIED ? "dead" : info.m_nPlayerState == PLAYERSTATE_HASBEENARRESTED ? "arrested" : "playing";
        if (CPlayerPed* player = FindPlayerPed()) Log::Write(std::string("  the player is ") + state + ", health " + std::to_string(static_cast<int>(player->m_fHealth)) + ", wanted level " + std::to_string(player->m_pWanted ? player->m_pWanted->m_nWantedLevel : 0));
        // A job keeps what it counted (fares, fires, criminals) when it ends, so one played for a minute before failing made progress and counts afresh.
        if (g_sheet && name == g_sheet->script && g_sheet->startWithButton && CTimer::m_snTimeInMilliseconds - g_sheetStartTime >= 60000) g_failuresInARow[name] = 0;
        if (++g_failuresInARow[name] >= 2) {
            g_failuresInARow[name] = 0;
            Actions::LogWhereIAm();
            Stuck(name + " failed twice in a row" + at);
        }
    }
}

void Autopilot::Install() {
    // A test mission before start_at is forced to pass at its launch, the only moment it holds nothing yet.
    Missions::OnMissionStart(SkipIfBeforeStart);
    Missions::OnMissionFailed(OnRunMissionFailed);
    Missions::OnMissionPassed([](const std::string& name, const std::string&) { g_failuresInARow[name] = 0; });
    AddVectoredExceptionHandler(1, LogCrash);
    // A game that exits normally (closed by hand, or by our own quit) says so last.
    std::atexit([] { Log::Write("Autopilot: the game is exiting"); });
    CreateThread(nullptr, 0, WatchThread, nullptr, 0, nullptr);
}

void Autopilot::UpdateMenu() {
    // Unattended runs (run_in_background): a pause menu opened anyway would hold the run, so resume like the Resume button does.
    if (Settings::RunInBackground() && !g_paused && !FrontEndMenuManager.m_bGameNotLoaded && FrontEndMenuManager.m_bMenuActive) {
        CMenuManager::RequestFrontEndShutDown();
        Log::Write("Autopilot: closed the pause menu to resume the run");
        return;
    }
    // Once, on the main menu of a fresh start, with the room connected and its save looked for: what a click on the first button does, as Menu::Update set it.
    if (g_paused || g_gameStarted || !ClientLink::IsConnected() || !Saves::Ready()) return;
    if (!FrontEndMenuManager.m_bGameNotLoaded || FrontEndMenuManager.m_nCurrentMenuPage != MENUPAGE_START_MENU) return;
    const CMenuScreen::CMenuEntry& button = aScreens[MENUPAGE_START_MENU].m_aEntries[0];
    if (button.m_nAction == MENUACTION_CHECKSAVE) {
        // Continue Archipelago: the Load Game page's action, its slot counted from 2, then the loading page, which loads it.
        g_gameStarted = true;
        FrontEndMenuManager.m_nCurrentSaveSlot = button.m_nSaveSlot - 2;
        FrontEndMenuManager.m_nCurrentMenuPage = button.m_nTargetMenu;
        Log::Write("Autopilot: clicked Continue Archipelago on the main menu");
    } else if (button.m_nAction == MENUACTION_NEWGAME) {
        g_gameStarted = true;
        FrontEndMenuManager.DoSettingsBeforeStartingAGame();
        Log::Write("Autopilot: clicked Run Archipelago on the main menu, a new game starts");
    }
}

void Autopilot::TogglePause() {
    g_paused = !g_paused;
    Actions::Say(g_paused ? L"Autopilot: paused (F8 to resume)" : L"Autopilot: playing");
    Log::Write(g_paused ? "Autopilot paused" : "Autopilot playing");
    // While paused the player plays by hand: record it, to turn the correction into scenario steps.
    if (g_paused) Recorder::Start("paused with F8, the player takes over");
    else Recorder::Stop();
}
