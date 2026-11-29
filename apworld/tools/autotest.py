"""Plays a test run in the real game with nothing to start by hand: generates a room from apworld/players, hosts it on port 38300, opens GTA3 Client and a dev build of GTA III,
waits for the run to end, then stops everything and sums up the game's log.

Usage: python apworld/tools/autotest.py [--shop | --player | --save | --markers]
  (default)  the dev build's autopilot plays the test missions with the settings of GTA3Archipelago-dev.ini, until it has passed all it can or is stuck.
  --shop     the shop check (shop_test=1, nobody plays): the player walks onto the Uzi of Portland's Ammu-Nation without its license, the room sends it, then again with it.
  --player   two sessions, nobody plays: the room sends $10000 and a Shotgun in the first, then the client's save file gets a health, an armour and an Uzi, and the room two $10000 while
             no client is connected; the second, with a new client and a new game, must start with all of it, skip the first $10000 and Shotgun, apply the two sent while away
             in one message, and add the next ones.
  --save     three sessions of the autopilot, each with a new client and a new game that quits after 2 missions saved: the first starts the room's game (Run Archipelago),
             the next ones load the room's save (Continue Archipelago) and must go on from it, without passing a mission again nor applying a consumable item twice.
  --markers  a free mode room whose console sends Last Requests' and Espresso-2-Go!'s unlocks; the autopilot plays Give Me Liberty and forces Last Requests to pass, whose passed
             routine puts Asuka's blip on her condo: it must stay hidden until one of her missions there is unlocked (the 19 Portland missions Last Requests closes may bring one),
             then show, while Espresso-2-Go!'s blip, at her other place, shows all along.
The game is the one mod/build.cmd installs into (GTA3_GAME, else dist/live-game-test/game), with a dev build (mod/build.cmd dev); Archipelago is ARCHIPELAGO_DIR, else C:/ProgramData/Archipelago.
GTA3 Client must be closed first: the mod reaches the client on port 2727. The run takes the screen; do not touch the game until it ends.
The dev settings file is changed for the run (run_in_background=1, or the check's settings) and put back afterwards. A copy of it waits next to it meanwhile:
a run stopped before putting it back (the system out of memory, a window closed) leaves the copy, and the next run puts it back first."""
import argparse
import json
import os
import shutil
import socket
import subprocess
import sys
import time
from pathlib import Path

from tooling import ARCHIPELAGO, REPO, Checks, generate, read_lines

GAME = Path(os.environ.get("GTA3_GAME") or REPO / "dist" / "live-game-test" / "game")
OUT = REPO / "apworld" / "output" / "autotest"
INI = GAME / "scripts" / "GTA3Archipelago-dev.ini"
INI_COPY = INI.with_name(INI.name + ".yours")
LOG = GAME / "scripts" / "GTA3Archipelago.log"
# Not host.cmd's 38281, so a room it hosts can stay open.
PORT = "38300"
# The longest a run may take: a whole run of the autopilot, and each check, which ends once its rounds are done.
LONGEST = {"run": 3 * 3600, "shop": 10 * 60, "player": 15 * 60, "save": 45 * 60, "markers": 20 * 60}
# The checks' settings: nobody plays, and the game goes on without the focus.
CHECK_SETTINGS = "play=0\nrun_in_background=1\nmute=1\nquit_on_stuck=0\nquit_when_done=0\n"
# The save check's settings: the autopilot plays from the first mission and quits after 2 saves, or when it is stuck (exit code 3).
SAVE_SETTINGS = "play=1\nrun_in_background=1\nmute=1\nquit_on_stuck=1\nquit_when_done=0\nskip_jobs=1\nquit_after_saves=2\n"
SAVE_SESSIONS = 3
# The markers check's settings: the autopilot plays Give Me Liberty, then forces Last Requests to pass at its launch, and quits when it is stuck (exit code 3).
MARKERS_SETTINGS = "play=1\nrun_in_background=1\nmute=1\nquit_on_stuck=1\nquit_when_done=0\nskip_jobs=1\npass=frank4\n"
# The markers check's slot, in its own players folder: free mode, and the two missions it passes hold filler only (the 19 Portland ones Last Requests closes may hold unlocks).
MARKERS_PLAYERS = REPO / "apworld" / "output" / "autotest-markers-players"
MARKERS_YAML = """name: {slot}
game: Grand Theft Auto III
Grand Theft Auto III:
  mission_order: free
  need_money: false
  death_link: false
  exclude_locations:
    - Give Me Liberty
    - Last Requests
"""
# The unlocks the markers check's console sends: Last Requests, whose pass opens Staunton Island and puts Asuka's blip on her condo, and Espresso-2-Go!, which waits at her other place.
MARKERS_SENT = ("Last Requests Unlock", "Espresso-2-Go! Unlock")
# Asuka's blip on her condo, as the mod logs it when it shows or hides it (sprite 1 is Asuka's).
CONDO_BLIP = "the contact blip of sprite 1 at 523, -643"
# The unlocks of her missions on her condo: Last Requests closes 19 Portland missions, whose checks the client sends, and the items there may hold one of these.
CONDO_UNLOCKS = ("Sayonara Salvatore Unlock", "Under Surveillance Unlock", "Paparazzi Purge Unlock", "Payday for Ray Unlock", "Two-Faced Tanner Unlock")
SHOP_RESULTS = ("the Uzi was bought", "no Uzi bought")


# The slot name of the GTA III player in apworld/players, which the room is generated from.
def slot_name() -> str:
    for yaml in sorted((REPO / "apworld" / "players").glob("*.yaml")):
        fields = dict(line.split(":", 1) for line in yaml.read_text(encoding="utf-8").splitlines() if ":" in line and not line.startswith((" ", "#")))
        if fields.get("game", "").strip() == "Grand Theft Auto III":
            return fields["name"].strip()
    raise SystemExit("No GTA III player in apworld/players")


# True while another program holds this port of this PC; found by trying to take it, so that a GTA3 Client listening there sees no connection.
def port_in_use(port: int) -> bool:
    with socket.socket() as sock:
        try:
            sock.bind(("127.0.0.1", port))
        except OSError:
            return True
    return False


# Waits until a line of the game's log from this index on contains one of the texts; returns its index, or -1 once the deadline has passed or the game has closed.
def wait_for(texts: tuple[str, ...], after: int, deadline: float, gta: subprocess.Popen) -> int:
    while True:
        lines = read_lines(LOG)
        for index in range(after, len(lines)):
            if any(text in lines[index] for text in texts):
                return index
        if time.time() >= deadline or gta.poll() is not None:
            return -1
        time.sleep(1)


# Generates a room from a players folder, apworld/players unless told, into a fresh folder; returns its .zip.
def generate_room(players: Path = REPO / "apworld" / "players") -> Path:
    code, room, output = generate(OUT, players)
    if code != 0 or room is None:
        raise SystemExit("Generation failed:\n" + output[-4000:])
    return room


class Run:
    """The programs of a run: the room's server, then a GTA3 Client and the game for each session; stop() ends them all."""

    def __init__(self, slot: str) -> None:
        self.slot = slot
        self.processes: list[subprocess.Popen] = []
        self.server: subprocess.Popen | None = None

    def host(self, room: Path) -> None:
        self.server = subprocess.Popen([str(ARCHIPELAGO / "ArchipelagoServer.exe"), "--host", "127.0.0.1", "--port", PORT, str(room)],
                                       stdin=subprocess.PIPE, stdout=open(OUT / "server.log", "w"), stderr=subprocess.STDOUT, cwd=OUT)
        self.processes.append(self.server)
        time.sleep(5)

    # Opens a GTA3 Client on the room, then the game, which the dev build starts a new game in once the client is connected; returns both, the client first.
    def open_session(self) -> tuple[subprocess.Popen, subprocess.Popen]:
        client = subprocess.Popen([str(ARCHIPELAGO / "ArchipelagoLauncher.exe"), "GTA3 Client", "--", "--connect", f"localhost:{PORT}", "--name", self.slot])
        self.processes.append(client)
        time.sleep(8)
        gta = subprocess.Popen([str(GAME / "gta3.exe")], cwd=GAME)
        self.processes.append(gta)
        return client, gta

    # Types a command in the room's console, like "/send <slot> $10000".
    def console(self, command: str) -> None:
        self.server.stdin.write((command + "\n").encode("utf-8"))
        self.server.stdin.flush()

    @staticmethod
    def end(*processes: subprocess.Popen) -> None:
        for process in processes:
            subprocess.run(["taskkill", "/PID", str(process.pid), "/T", "/F"], capture_output=True)

    def stop(self) -> None:
        self.end(*reversed(self.processes))


# The shop check's two rounds: once the first is done, the room's console sends the Uzi License, and the second shows what the license changed.
def shop_check(run: Run, deadline: float) -> int | None:
    _, gta = run.open_session()
    first = wait_for(tuple("Shop test 1: " + result for result in SHOP_RESULTS), 0, deadline, gta)
    if first < 0:
        print("The first round never ended")
        return gta.poll()
    run.console(f"/send {run.slot} Uzi License")
    if wait_for(tuple("Shop test 2: " + result for result in SHOP_RESULTS), first + 1, deadline, gta) < 0:
        print("The second round never ended")
    return gta.poll()


# What the player check adds to the save file between its two sessions, as the second must restore it: a health, an armour, and an Uzi (3) with its ammo, in hand.
PLAYER_STATE = {"health": 57, "armour": 33, "in_hand": 3}
ADDED_WEAPON = [3, 77]
# The items the room's console sends in each session: $10000, and a Shotgun given in hand (4), which comes with the 25 shells the game's shops give.
SENT_ITEMS = ("$10000", "Shotgun")
SHOTGUN_AMMO = 25
# The items the room's console sends between the sessions, while no client is connected: the second session must apply them at its start, shown in one message.
SENT_WHILE_AWAY = ("$10000", "$10000")


# The client's save file of this room: its name starts with the room's seed, the number in the room's file name.
def save_file(room: Path) -> Path | None:
    saves = sorted((ARCHIPELAGO / "gta3_saves").glob(room.stem.removeprefix("AP_") + "_*.json"))
    return saves[0] if saves else None


# The player check: a first session gets SENT_ITEMS from the room's console and saves them; the save file then gets PLAYER_STATE and ADDED_WEAPON, and the room SENT_WHILE_AWAY;
# a second session, with a new client and a new game, must start with all of it, skip the first SENT_ITEMS (consumables), apply SENT_WHILE_AWAY, then get SENT_ITEMS again.
# A game reports once the player is free, and gives a weapon received then too: after the intro, which nobody skips here.
def player_check(run: Run, room: Path, deadline: float) -> int | None:
    applied = 0
    for session in (1, 2):
        client, gta = run.open_session()
        started = wait_for(("Player: the game starts with", "Player: nothing saved yet"), 0, deadline, gta)
        if started < 0:
            print(f"Session {session}: the game never took the saved state")
            return gta.poll()
        # The items the client sends after the state come within a few frames.
        time.sleep(5)
        for item in SENT_ITEMS:
            run.console(f"/send {run.slot} {item}")
            time.sleep(1)
        applied += len(SENT_ITEMS)
        if wait_for((f"Player: progress sent, given_index={applied} ",), started + 1, deadline, gta) < 0:
            print(f"Session {session}: the game never reported the items sent")
        # Time for the client to write the save file before both close.
        time.sleep(3)
        run.end(gta, client)
        shutil.copy2(LOG, OUT / f"GTA3Archipelago-session{session}.log")
        if session == 1:
            save = save_file(room)
            if save:
                kept = json.loads(save.read_text(encoding="utf-8"))
                kept["player"].update(PLAYER_STATE)
                kept["player"]["weapons"] = kept["player"].get("weapons", []) + [ADDED_WEAPON]
                save.write_text(json.dumps(kept), encoding="utf-8")
                print("Between the sessions, the save file holds:", json.dumps(kept))
            for item in SENT_WHILE_AWAY:
                run.console(f"/send {run.slot} {item}")
            applied += len(SENT_WHILE_AWAY)
            # Time for the room to take them before the next client connects.
            time.sleep(3)
    return 0


# The game's log of one session of the player check, as it copies them.
def session_log(session: int) -> list[str]:
    return read_lines(OUT / f"GTA3Archipelago-session{session}.log")


# The player check's verdict: what each session's log and the save file must say.
def player_verdict(room: Path) -> None:
    first, second = session_log(1), session_log(2)
    has = lambda lines, *parts: any(all(part in line for part in parts) for line in lines)
    save = save_file(room)
    kept = json.loads(save.read_text(encoding="utf-8")) if save else {}
    shotgun, twice = f"weapon=4:{SHOTGUN_AMMO}", f"weapon=4:{2 * SHOTGUN_AMMO}"
    weapons = kept.get("player", {}).get("weapons", [])
    verdicts = [
        ("session 1 starts from nothing saved", has(first, "Player: nothing saved yet")),
        ("session 1 puts the Shotgun received in hand once the player is free", has(first, "Player: weapons received put in hand", f"4:{SHOTGUN_AMMO}")),
        ("session 1 reports the $10000 and the Shotgun", has(first, "Player: progress sent, given_index=2 ", "money=10000", shotgun)),
        ("session 2 starts with the saved money, health, armour, Shotgun and Uzi in hand",
         has(second, "Player: the game starts with what the save file kept", "money=10000", "health=57", "armour=33", "in_hand=3", "weapon=3:77", shotgun)),
        ("session 2 skips the first $10000", has(second, "Items: item 0", "the save file kept its money")),
        ("session 2 skips the first Shotgun, already in the save file", has(second, "Items: item 1 (Shotgun)", "the save file kept its give_weapon")),
        ("session 2 applies the two $10000 sent while away, shown in one message", has(second, "Items: message shown: Received: $10000, $10000")
         and has(second, "Received item 2: $10000") and has(second, "Received item 3: $10000")),
        ("session 2 reports, after the intro, $40000, health 57, armour 33, the Uzi and the Shotgun with the second's shells",
         has(second, "Player: progress sent, given_index=6 ", "money=40000", "health=57", "armour=33", "weapon=3:77", twice)),
        ("the save file ends with $40000, 6 items, the Uzi and the Shotgun", kept.get("given_index") == 6 and kept.get("player", {}).get("money") == 40000
         and [3, 77] in weapons and [4, 2 * SHOTGUN_AMMO] in weapons),
    ]
    checks = Checks()
    for what, ok in verdicts:
        checks.check(what, ok)
    print("The save file:", json.dumps(kept))


# The save check: SAVE_SESSIONS sessions in a row, each with a new client and a new game, which quits by itself after 2 missions saved; returns the last game's exit code.
def save_check(run: Run, deadline: float) -> int | None:
    for session in range(1, SAVE_SESSIONS + 1):
        client, gta = run.open_session()
        try:
            code = gta.wait(timeout=max(1.0, deadline - time.time()))
        except subprocess.TimeoutExpired:
            code = None
        run.end(gta, client)
        shutil.copy2(LOG, OUT / f"GTA3Archipelago-session{session}.log")
        if code != 0:
            print(f"Session {session} ended with the exit code {code}")
            return code
    return 0


# The room's game save, in the client's folder of the room: GTA3sf1.b and GTA3sf1.ap; None when the folder is missing.
def game_save_folder(room: Path) -> Path | None:
    folders = sorted(path for path in (ARCHIPELAGO / "gta3_saves").glob(room.stem.removeprefix("AP_") + "_*") if path.is_dir())
    return folders[0] if folders else None


# The save check's verdict: each session's log, read for what it started from, what it passed and saved, and the items it applied; returns the exit code for the script.
def save_verdict(room: Path) -> int:
    checks = Checks()
    has = lambda lines, *parts: any(all(part in line for part in parts) for line in lines)
    passed_before: set[str] = set()
    for session in range(1, SAVE_SESSIONS + 1):
        lines = session_log(session)
        first = session == 1
        passed = [line.split("(")[-1].rstrip(")") for line in lines if line.startswith("Mission passed:")]
        started = [line.split(": ", 1)[1] for line in lines if line.startswith("Mission started:") and not line.endswith(": intro")]
        loaded = next((line for line in lines if line.startswith("Saves: the game is the room's save, loaded")), "")
        saved_index = int(loaded.split("given_index ")[1].split(",")[0]) if loaded else 0
        received = [int(line.split("Received item ")[1].split(":")[0]) for line in lines if line.startswith("Received item ")]
        print(f"--- session {session}: passed {', '.join(passed) or 'none'}; started {', '.join(started[:4]) or 'none'}")
        if first:
            checks.check("session 1: the room has no save yet, the button reads Run Archipelago and starts a new game",
                         has(lines, "Saves: the room's folder is", "it has no save yet") and has(lines, "clicked Run Archipelago") and has(lines, "Saves: a new game starts"))
        else:
            checks.check(f"session {session}: the room has its save, the button reads Continue Archipelago and loads it",
                         has(lines, "Saves: the room's folder is", "it has its save") and has(lines, "clicked Continue Archipelago") and bool(loaded))
            checks.check(f"session {session}: the loaded game keeps its own money, health and weapons", has(lines, "Player: the game is the room's save"))
            checks.check(f"session {session}: no mission passed before is passed again", not set(passed) & passed_before, sorted(set(passed) & passed_before))
            checks.check(f"session {session}: no consumable item the save holds is applied again (all received from index {saved_index} on)",
                         all(index >= saved_index for index in received), received)
            sent = [line.split()[1] for line in lines if line.startswith("Check ") and line.endswith("sent to the client")]
            checks.check(f"session {session}: the missions passed in the save are sent again, once each", set(sent) >= passed_before and len(sent) == len(set(sent)), sent)
        checks.check(f"session {session}: 2 saves, then the game quits", sum(line.startswith("Saves: saved after the mission") for line in lines) == 2
                     and has(lines, "quitting the game after 2 saves"))
        passed_before |= set(passed)
    folder = game_save_folder(room)
    checks.check("the room's folder holds GTA3sf1.b and GTA3sf1.ap", bool(folder) and (folder / "GTA3sf1.b").exists() and (folder / "GTA3sf1.ap").exists(), folder)
    if folder and (folder / "GTA3sf1.ap").exists():
        print("GTA3sf1.ap:", (folder / "GTA3sf1.ap").read_text(encoding="utf-8").replace("\n", " | "))
    return checks.sum_up()


# The markers check: the console sends MARKERS_SENT before the game starts, the autopilot plays up to Last Requests' forced pass, then the blips have 10 s to follow it.
def markers_check(run: Run, deadline: float) -> int | None:
    for item in MARKERS_SENT:
        run.console(f"/send {run.slot} {item}")
    # The game writes its log anew once started: the last run's is removed first, or its lines would be read as this one's.
    LOG.unlink(missing_ok=True)
    _, gta = run.open_session()
    if wait_for(("Mission passed: frank4",), 0, deadline, gta) < 0:
        print("Last Requests never passed")
        return gta.poll()
    time.sleep(10)
    return gta.poll()


# The markers check's verdict, read in the game's log: Asuka's condo blip hidden from Last Requests' pass until one of her missions there is unlocked, then shown, and Espresso-2-Go!'s kept; returns the exit code.
def markers_verdict() -> int:
    lines = read_lines(OUT / "GTA3Archipelago.log")
    has = lambda lines, *parts: any(all(part in line for part in parts) for line in lines)
    skipped = next((index for index, line in enumerate(lines) if line.startswith("Autopilot: skipped frank4")), len(lines))
    unlocked = next((index for index, line in enumerate(lines) if line.startswith("Received item") and any(item in line for item in CONDO_UNLOCKS)), len(lines))
    checks = Checks()
    for item in MARKERS_SENT:
        checks.check(f"the game receives {item}", has(lines, "Received item", item))
    checks.check("Last Requests is forced to pass at its launch", has(lines[skipped:], "Mission passed: frank4"))
    checks.check("Espresso-2-Go! gets a blip on its marker, at Asuka's other place, and keeps it",
                 has(lines, "Markers: added a blip for mission 72") and not has(lines, "Markers: removed the blip of mission 72"))
    checks.check("Asuka's blip on her condo, put by Last Requests' pass, is hidden while none of her missions there is unlocked", has(lines[skipped:unlocked], "Markers: hides " + CONDO_BLIP))
    checks.check("it does not show before one of them is unlocked", not has(lines[skipped:unlocked], "Markers: shows " + CONDO_BLIP))
    if unlocked < len(lines):
        print("   One of her missions on her condo is unlocked by:", lines[unlocked])
        checks.check("it shows once one of them is unlocked", has(lines[unlocked:], "Markers: shows " + CONDO_BLIP))
    for line in lines:
        if line.startswith(("Markers:", "Mission passed:", "Received item")) or "stuck" in line:
            print("  ", line)
    return checks.sum_up()


# What the game's log says of the run: why it ended, the missions passed, the items received, and the checks' lines.
def sum_up(lines: list[str], exit_code: int | None, mode: str) -> None:
    if mode == "run":
        if exit_code == 0:
            # A window closed by hand also exits with 0: the log tells it from quit_when_done.
            why = "the window was closed by hand" if any("the window was asked to close" in line for line in lines) else "every test mission it could play is passed"
        else:
            why = {None: "stopped by this script", 3: "the autopilot was stuck", 4: "no game frame for 60 s"}.get(exit_code, "the game crashed or was stopped")
        print(f"The game's exit code: {exit_code} ({why})")
    passed = [line.split("(")[-1].rstrip(")") for line in lines if line.startswith("Mission passed:")]
    print(f"{len(passed)} missions passed:", ", ".join(passed) or "none")
    for line in lines:
        if line.startswith(("Shop test", "Shops:", "Player:", "Items:", "Received item")) or any(word in line for word in ("stuck", "crashed", "all test missions")):
            print("  ", line)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    choice = parser.add_mutually_exclusive_group()
    choice.add_argument("--shop", action="store_true", help="check that a shop sells a weapon only with its license")
    choice.add_argument("--player", action="store_true", help="check that the client's save file keeps the player's state from one session to the next")
    choice.add_argument("--save", action="store_true", help="check that Continue Archipelago loads the room's save and goes on from it")
    choice.add_argument("--markers", action="store_true", help="check that a contact's blip shows only where one of the unlocked missions waits")
    arguments = parser.parse_args()
    mode = "shop" if arguments.shop else "player" if arguments.player else "save" if arguments.save else "markers" if arguments.markers else "run"
    if port_in_use(2727):
        raise SystemExit("Port 2727 is in use: close GTA3 Client first")
    if not (GAME / "gta3.exe").exists() or not INI.exists():
        raise SystemExit(f"No game with a dev build's settings in {GAME}: run mod/build.cmd dev")
    if INI_COPY.exists():
        shutil.copy2(INI_COPY, INI)
        print("A run stopped before putting the dev settings back: they are put back now, from", INI_COPY)
    run = Run(slot_name())
    if mode == "markers":
        MARKERS_PLAYERS.mkdir(parents=True, exist_ok=True)
        (MARKERS_PLAYERS / "GTA3.yaml").write_text(MARKERS_YAML.format(slot=run.slot), encoding="utf-8")
        room = generate_room(MARKERS_PLAYERS)
    else:
        room = generate_room()
    print("Room:", room)
    shutil.copy2(INI, INI_COPY)
    started = time.time()
    exit_code = None
    try:
        if mode == "run":
            settings = [line for line in INI.read_text(encoding="ascii").splitlines() if line and not line.startswith("run_in_background=")]
            INI.write_text("\n".join(settings + ["run_in_background=1"]) + "\n", encoding="ascii")
        elif mode == "save":
            INI.write_text(SAVE_SETTINGS, encoding="ascii")
        elif mode == "markers":
            INI.write_text(MARKERS_SETTINGS, encoding="ascii")
        else:
            INI.write_text(CHECK_SETTINGS + ("shop_test=1\n" if mode == "shop" else ""), encoding="ascii")
        run.host(room)
        deadline = time.time() + LONGEST[mode]
        if mode == "shop":
            exit_code = shop_check(run, deadline)
        elif mode == "player":
            exit_code = player_check(run, room, deadline)
        elif mode == "save":
            exit_code = save_check(run, deadline)
        elif mode == "markers":
            exit_code = markers_check(run, deadline)
        else:
            _, gta = run.open_session()
            try:
                exit_code = gta.wait(timeout=LONGEST[mode])
            except subprocess.TimeoutExpired:
                print(f"The game still ran after {LONGEST[mode] // 3600} hours")
    finally:
        run.stop()
        shutil.copy2(INI_COPY, INI)
        INI_COPY.unlink()
        if LOG.exists():
            shutil.copy2(LOG, OUT / "GTA3Archipelago.log")
    print(f"Ran {int(time.time() - started)} s")
    if mode == "save":
        print(f"The last game's exit code: {exit_code}")
        verdict = save_verdict(room)
        print("Dev settings put back; the run's files are in", OUT)
        return verdict if exit_code == 0 else 1
    if mode == "markers":
        print(f"The game's exit code: {exit_code} (None: still running when the check ended)")
        verdict = markers_verdict()
        print("Dev settings put back; the run's files are in", OUT)
        return verdict
    if mode == "player":
        for session in (1, 2):
            print(f"--- session {session}")
            sum_up(session_log(session), exit_code, mode)
        print("--- verdict")
        player_verdict(room)
    else:
        sum_up(read_lines(LOG), exit_code, mode)
    print("Dev settings put back; the run's files are in", OUT)


if __name__ == "__main__":
    sys.exit(main())
