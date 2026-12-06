#include <winsock2.h>
#include <ws2tcpip.h>
#include <atomic>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>
#include "plugin.h"
#include "CMenuManager.h"
#include "ClientLink.h"
#include "Log.h"

namespace {
    // The door the GTA3 Client opens on this PC.
    constexpr const char* kHost = "127.0.0.1";
    constexpr unsigned short kPort = 2727;

    // True while the client says it is connected to the room; written by the network thread, read by the game.
    std::atomic<bool> g_connected{false};
    // The open connection to the client, so the game thread can send on it; INVALID_SOCKET while there is none.
    std::atomic<SOCKET> g_socket{INVALID_SOCKET};
    // The lines the network thread received for the game thread, which takes them each frame.
    std::mutex g_linesMutex;
    std::vector<std::string> g_lines;
    // The modules' handlers of the client's commands, by command; registered from DllMain before the game runs, then only read on the game thread.
    std::map<std::string, std::function<void(const std::string&)>> g_handlers;
    // The commands whose lines also reach their handler at the main menu, before any game is loaded; the others wait for a game.
    std::set<std::string> g_beforeGame;
    // The modules' functions to call when the room connects, on the game thread, and whether it was connected on the last game frame.
    std::vector<std::function<void()>> g_onRoomConnected;
    bool g_roomWasConnected = false;

    // Records the room state, and logs it only when it changes.
    void SetConnected(bool connected) {
        if (g_connected == connected) return;
        g_connected = connected;
        Log::Write(connected ? "Room connected: the button shows Run Archipelago" : "Room disconnected: the button shows Not connected");
    }

    // Applies one line received from the client: the status here, any other line is left for the game thread.
    void HandleLine(const std::string& line) {
        if (line == "status connected") SetConnected(true);
        else if (line == "status disconnected") SetConnected(false);
        else {
            const std::lock_guard<std::mutex> lock(g_linesMutex);
            g_lines.push_back(line);
        }
    }

    // Opens a TCP connection to the GTA3 Client; returns INVALID_SOCKET when the client is not running.
    SOCKET ConnectToClient() {
        SOCKET sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (sock == INVALID_SOCKET) return INVALID_SOCKET;
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(kPort);
        inet_pton(AF_INET, kHost, &address.sin_addr);
        if (connect(sock, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR) {
            closesocket(sock);
            return INVALID_SOCKET;
        }
        return sock;
    }

    // Reads the client's lines until the connection ends; TCP is a stream, so we cut it at each '\n'.
    void ReadLines(SOCKET sock) {
        std::string buffer;
        char chunk[512];
        for (;;) {
            const int received = recv(sock, chunk, sizeof(chunk), 0);
            if (received <= 0) return;  // 0: the client closed the connection; below 0: the connection was lost.
            buffer.append(chunk, static_cast<std::size_t>(received));
            std::size_t end;
            while ((end = buffer.find('\n')) != std::string::npos) {
                HandleLine(buffer.substr(0, end));
                buffer.erase(0, end + 1);
            }
        }
    }

    // The network thread: connects to the client, reads its messages, and retries every 2 seconds while it is missing.
    DWORD WINAPI NetworkThread(void*) {
        WSADATA winsock;
        if (WSAStartup(MAKEWORD(2, 2), &winsock) != 0) {
            Log::Write("Winsock failed to start: no connection to the GTA3 Client");
            return 1;
        }
        bool waitingLogged = false;
        for (;;) {
            SOCKET sock = ConnectToClient();
            if (sock == INVALID_SOCKET) {
                if (!waitingLogged) Log::Write("GTA3 Client not running; retrying every 2 seconds");
                waitingLogged = true;
                Sleep(2000);
                continue;
            }
            Log::Write("Connected to the GTA3 Client");
            waitingLogged = false;
            g_socket = sock;
            ReadLines(sock);
            g_socket = INVALID_SOCKET;
            closesocket(sock);
            Log::Write("Lost the GTA3 Client");
            SetConnected(false);
        }
    }

    // Hands each line received since the last call to the handler of its first word, on the game thread; before any game is loaded, only the lines of the
    // beforeGame commands go, and the others wait in their order for the game's first frame.
    void Dispatch(bool gameLoaded) {
        std::vector<std::string> lines;
        {
            const std::lock_guard<std::mutex> lock(g_linesMutex);
            lines = std::exchange(g_lines, {});
        }
        std::vector<std::string> waiting;
        for (const std::string& line : lines) {
            const std::string command = line.substr(0, line.find(' '));
            if (!gameLoaded && !g_beforeGame.count(command)) {
                waiting.push_back(line);
                continue;
            }
            const auto handler = g_handlers.find(command);
            if (handler != g_handlers.end()) handler->second(line);
            else Log::Write("Unknown message from the client: " + line);
        }
        if (waiting.empty()) return;
        // Back in front of the lines received meanwhile, so the waiting ones keep their order.
        const std::lock_guard<std::mutex> lock(g_linesMutex);
        g_lines.insert(g_lines.begin(), waiting.begin(), waiting.end());
    }
}

namespace {
    // Each game frame, after the lines: calls the OnRoomConnected functions on the frame the room is found connected again.
    void FollowRoom() {
        const bool connected = g_connected;
        if (connected && !g_roomWasConnected) {
            for (auto& callback : g_onRoomConnected) callback();
        }
        g_roomWasConnected = connected;
    }
}

void ClientLink::Start() {
    CreateThread(nullptr, 0, NetworkThread, nullptr, 0, nullptr);
}

bool ClientLink::IsConnected() {
    return g_connected;
}

bool ClientLink::Send(const std::string& message) {
    const SOCKET sock = g_socket;
    if (sock == INVALID_SOCKET) return false;
    const std::string line = message + "\n";
    return send(sock, line.data(), static_cast<int>(line.size()), 0) == static_cast<int>(line.size());
}

void ClientLink::On(const std::string& command, std::function<void(const std::string& line)> handler, bool beforeGame) {
    g_handlers[command] = std::move(handler);
    if (beforeGame) g_beforeGame.insert(command);
}

void ClientLink::OnRoomConnected(std::function<void()> callback) {
    g_onRoomConnected.push_back(std::move(callback));
}

void ClientLink::Install() {
    // Once per frame of the game, on the game thread: every line received; the game's frame does not run at the main menu.
    plugin::Events::gameProcessEvent += [] {
        Dispatch(true);
        FollowRoom();
    };
    // Each frame of the main menu, before any game is loaded: the lines a module needs there, like the room's save folder.
    plugin::Events::menuDrawingEvent += [] {
        if (FrontEndMenuManager.m_bGameNotLoaded) Dispatch(false);
    };
}
