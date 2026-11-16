#include <windows.h>
#include <atomic>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include "MinHook.h"
#include "plugin.h"
#include "C_PcSave.h"
#include "CCutsceneMgr.h"
#include "CFileMgr.h"
#include "CMenuManager.h"
#include "CPad.h"
#include "CPlayerInfo.h"
#include "CPlayerPed.h"
#include "CTheScripts.h"
#include "CTimer.h"
#include "CWorld.h"
#include "GenericGameStorage.h"
#include "common.h"
#include "Checks.h"
#include "ClientLink.h"
#include "Items.h"
#include "Log.h"
#include "Message.h"
#include "Missions.h"
#include "Player.h"
#include "Saves.h"

namespace {
    // The room's one save is the game's first slot, GTA3sf1.b, which the game numbers 0.
    constexpr int kSlot = 0;
    // Game milliseconds between a mission's pass and its save, so that its passed routine and the triggers it starts have run.
    constexpr unsigned int kAfterPass = 2000;

    // Read by the menu's thread, written on the game thread.
    std::atomic<bool> g_ready{false};
    std::atomic<bool> g_hasSave{false};
    // The room's folder, as the client gave it; empty when it gave none (the room did not say its seed), and nothing is saved then.
    std::string g_dir;
    // The folder of the game being played, fixed when it starts: a game only ever saves into its own room's folder.
    std::string g_gameDir;
    // Whether the client named another room's folder while a game of this one runs: this game saves no more.
    bool g_otherRoom = false;
    // What GTA3sf1.ap said when the client gave the folder: the count of items applied and the missions passed when the save was made.
    int g_savedGivenIndex = 0;
    std::vector<std::string> g_savedPassed;
    // Whether the loading page was shown since the last game started: the next game to start is the room's save.
    bool g_loadRequested = false;
    // Whether a game has started (initScriptsEvent) and its first frame has not looked at it yet.
    bool g_starting = false;
    bool g_gameLoaded = false;
    // A mission passed and its save waits for the player to be free, since this game time.
    bool g_pending = false;
    unsigned int g_passedAt = 0;
    int g_savedThisSession = 0;

    // The original C_PcSave::SaveSlot, which the hook calls first.
    using SaveSlotFunction = bool(__thiscall*)(C_PcSave* self, int slot);
    SaveSlotFunction g_originalSaveSlot = nullptr;

    std::string SavePath(const std::string& dir) { return dir + "\\GTA3sf1.b"; }
    std::string SidecarPath(const std::string& dir) { return dir + "\\GTA3sf1.ap"; }

    bool FileExists(const std::string& path) {
        return GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES;
    }

    // Reads GTA3sf1.ap ("given_index=12" and "passed=LM1 RC1" lines) into g_savedGivenIndex and g_savedPassed; false when it is missing or has no count.
    bool ReadSidecar(const std::string& dir) {
        std::ifstream file(SidecarPath(dir));
        int givenIndex = -1;
        std::vector<std::string> passed;
        for (std::string line; std::getline(file, line);) {
            const std::size_t equals = line.find('=');
            if (equals == std::string::npos) continue;
            const std::string key = line.substr(0, equals);
            std::istringstream value(line.substr(equals + 1));
            if (key == "given_index") value >> givenIndex;
            else if (key == "passed") for (std::string word; value >> word;) passed.push_back(word);
        }
        if (givenIndex < 0) return false;
        g_savedGivenIndex = givenIndex;
        g_savedPassed = passed;
        return true;
    }

    // Writes GTA3sf1.ap for the save just made, through a new file put in place of the old one: the count of items applied and the missions passed now.
    bool WriteSidecar(const std::string& dir) {
        const std::string path = SidecarPath(dir);
        {
            std::ofstream file(path + ".tmp", std::ios::trunc);
            file << "given_index=" << Items::Applied() << "\npassed=";
            for (const std::string& key : Checks::Passed()) file << key << ' ';
            file << "\n";
            if (!file) return false;
        }
        return MoveFileExA((path + ".tmp").c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
    }

    // The game's own save of the slot, as C_PcSave::SaveSlot does it but for DoGameSpecificStuffBeforeSave, whose CGameLogic::PassTime(360) passes 6 hours like a safehouse's sleep.
    bool SaveSlotNow() {
        MakeValidSaveName(kSlot);
        const int file = CFileMgr::OpenFile(ValidSaveName, "wb");
        if (!file) return false;
        const bool saved = GenericSave(file);
        CFileMgr::CloseFile(file);
        return saved;
    }

    // Runs instead of C_PcSave::SaveSlot, which the safehouse's save menu calls: a save into the room's slot gets its GTA3sf1.ap too.
    bool __fastcall OurSaveSlot(C_PcSave* self, void*, int slot) {
        const bool saved = g_originalSaveSlot(self, slot);
        if (saved && slot == kSlot && !g_gameDir.empty() && !g_otherRoom) {
            const bool written = WriteSidecar(g_gameDir);
            g_hasSave = true;
            Log::Write(std::string("Saves: the player saved into the room's save from a safehouse") + (written ? "" : ", but GTA3sf1.ap could not be written"));
        }
        return saved;
    }

    // Hooks C_PcSave::SaveSlot once; MinHook was started by the mod's thread before the menu's first frame.
    void HookSaveSlot() {
        static bool hooked = false;
        if (hooked) return;
        hooked = true;
        void* const target = reinterpret_cast<void*>(gaddrof(C_PcSave::SaveSlot));
        if (MH_CreateHook(target, reinterpret_cast<void*>(&OurSaveSlot), reinterpret_cast<void**>(&g_originalSaveSlot)) != MH_OK || MH_EnableHook(target) != MH_OK)
            Log::Write("Saves: the safehouse save hook failed: a save made there keeps the last GTA3sf1.ap");
    }

    std::string Describe(int givenIndex, std::size_t passed) {
        return "given_index " + std::to_string(givenIndex) + ", " + std::to_string(passed) + " missions passed";
    }

    // One "save_dir <folder>" line: where the room's save lives. The game saves there from now on, and the menu learns whether the room has its save.
    void HandleSaveDir(const std::string& line) {
        const std::string dir = line.size() > 9 ? line.substr(9) : "";
        const bool gameRuns = !FrontEndMenuManager.m_bGameNotLoaded;
        if (gameRuns && !g_gameDir.empty() && dir != g_gameDir) {
            if (!g_otherRoom) Log::Write("Saves: the client now names another room's folder; this game saves no more until the game is restarted");
            g_otherRoom = true;
            return;
        }
        if (g_ready && dir == g_dir) return;
        g_dir = dir;
        if (dir.empty()) {
            g_hasSave = false;
            g_ready = true;
            Log::Write("Saves: the client gave no folder, as the room did not say its seed: nothing is saved");
            return;
        }
        CreateDirectoryA(dir.c_str(), nullptr);
        C_PcSave::SetSaveDirectory(dir.c_str());
        PcSaveHelper.PopulateSlotInfo();
        HookSaveSlot();
        const bool sidecar = ReadSidecar(dir);
        g_hasSave = sidecar && FileExists(SavePath(dir));
        g_ready = true;
        Log::Write("Saves: the room's folder is " + dir + (g_hasSave ? "; it has its save, " + Describe(g_savedGivenIndex, g_savedPassed.size()) : "; it has no save yet"));
    }

    // Each frame of the menu: notes the loading page, which the next game to start comes from.
    void WatchMenu() {
        if (FrontEndMenuManager.m_nCurrentMenuPage == MENUPAGE_LOADING_IN_PROGRESS) g_loadRequested = true;
    }

    // A game starts, new or loaded (CTheScripts::Init, which a load runs too); its first frame looks at which one it is.
    void OnGameStarts() {
        if (FrontEndMenuManager.m_bWantToLoad || b_FoundRecentSavedGameWantToLoad) g_loadRequested = true;
        g_starting = true;
    }

    // True when the player is free, on foot and between missions, as a safehouse save needs: the game saves no player sitting in a car, nor a mission's script.
    bool CanSave() {
        const CPlayerPed* ped = FindPlayerPed();
        return ped && !ped->m_bInVehicle && CWorld::Players[CWorld::PlayerInFocus].m_nPlayerState == PLAYERSTATE_PLAYING && !CCutsceneMgr::ms_running &&
               !CPad::GetPad(0)->DisablePlayerControls && !FrontEndMenuManager.m_bMenuActive && Missions::Running().empty() &&
               *reinterpret_cast<int*>(CTheScripts::ScriptSpace + CTheScripts::OnAMissionFlag) == 0 && !Player::HasPendingGifts();
    }

    // Saves the game a mission was passed in, once the player can be saved.
    void SaveWhenFree() {
        if (!g_pending || g_otherRoom || CTimer::m_snTimeInMilliseconds - g_passedAt < kAfterPass || !CanSave()) return;
        g_pending = false;
        if (!SaveSlotNow()) {
            Log::Write("Saves: could not save into " + SavePath(g_gameDir) + " (error " + std::to_string(static_cast<int>(PcSaveHelper.nErrorCode)) + ")");
            return;
        }
        const bool written = WriteSidecar(g_gameDir);
        g_hasSave = true;
        ++g_savedThisSession;
        Message::Show("Progress saved");
        Log::Write("Saves: saved after the mission, " + Describe(Items::Applied(), Checks::Passed().size()) + (written ? "" : ", but GTA3sf1.ap could not be written"));
    }

    // Once per frame, before the client's lines (Install order): the first frame of a game says whether it is the room's save, then the saves follow the missions.
    void Process() {
        if (g_starting) {
            g_starting = false;
            g_gameLoaded = g_loadRequested;
            g_loadRequested = false;
            g_gameDir = g_dir;
            g_pending = false;
            if (g_gameLoaded) {
                Log::Write("Saves: the game is the room's save, loaded: " + Describe(g_savedGivenIndex, g_savedPassed.size()));
                // The missions passed in it may never have reached the room (a session cut off before the room came back): Checks sends them again.
                Checks::Restore(g_savedPassed);
            } else {
                Log::Write(g_gameDir.empty() ? "Saves: a new game starts, with no room folder to save into" : "Saves: a new game starts; it saves into the room's folder after each mission");
            }
        }
        SaveWhenFree();
    }
}

void Saves::Install() {
    ClientLink::On("save_dir", HandleSaveDir, true);
    Missions::OnMissionPassed([](const std::string&, const std::string&) {
        g_pending = !g_gameDir.empty();
        g_passedAt = CTimer::m_snTimeInMilliseconds;
    });
    plugin::Events::initScriptsEvent += OnGameStarts;
    plugin::Events::menuDrawingEvent += WatchMenu;
    plugin::Events::gameProcessEvent += Process;
}

bool Saves::Ready() { return g_ready; }
bool Saves::HasSave() { return g_hasSave; }
bool Saves::GameLoaded() { return g_gameLoaded; }
int Saves::SavedGivenIndex() { return g_savedGivenIndex; }
bool Saves::Pending() { return g_pending; }
int Saves::SavedThisSession() { return g_savedThisSession; }
