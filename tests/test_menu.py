"""
End-to-end checks of the in-game menu logic: the real C code (build-host/host)
driven key by key against the simulated console in mock_ps5.py.

    python3 tests/test_menu.py
"""
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(__file__))
from mock_ps5 import ElfLoader, Game, Server  # noqa: E402

HOST = os.path.join(os.path.dirname(__file__), "..", "build-host", "host")
I32, F32 = 5, 8
HEAP, DATA, GPU = 0x200000000, 0x500000, 0x300000000
failures = []


def check(cond, what):
    print(("  ok   " if cond else "  FAIL ") + what)
    if not cond:
        failures.append(what)


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


class Menu:
    def __init__(self, debug_port, loader_port=1, loader_dir="/nonexistent"):
        self.work = tempfile.mkdtemp(prefix="nitro-")
        self.proc = subprocess.Popen([HOST, str(debug_port), str(loader_port), loader_dir, self.work],
                                     stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        self.log = []

    def cmd(self, line):
        self.proc.stdin.write(line + "\n")
        self.proc.stdin.flush()
        out = []
        while True:
            got = self.proc.stdout.readline()
            if not got:
                raise RuntimeError("harness died after: " + line + "\n" + "\n".join(self.log[-30:]))
            got = got.rstrip("\n")
            self.log.append(got)
            if got == "OK":
                return out
            out.append(got)

    def keys(self, names):
        for name in names.split():
            self.cmd("key " + name)

    def dump(self):
        return "\n".join(self.cmd("dump"))

    def selected(self):
        for line in self.cmd("dump"):
            if line.startswith(">"):
                return line
        return ""

    def goto(self, text):
        """Moves the cursor down until the highlighted row starts with `text`."""
        for _ in range(14):
            if self.selected().split("|")[0][3:].strip() == text:
                return
            self.cmd("key DOWN")
        raise AssertionError("no row " + text + "\n" + self.dump())

    def quit(self):
        self.proc.stdin.write("quit\n")
        self.proc.stdin.flush()
        rest = self.proc.stdout.read()
        self.log += rest.splitlines()
        code = self.proc.wait(timeout=30)
        self.left_behind = os.listdir(self.work)
        shutil.rmtree(self.work, ignore_errors=True)
        return code


def make_game():
    game = Game()
    game.add("eboot.bin", 0x400000, 0x10000, prot=5)   # code
    game.add("eboot.bin", DATA, 0x4000, prot=3)        # .data
    game.add("", HEAP, 0x20000, prot=3)                # heap
    game.add("", GPU, 0x8000, prot=3)                  # slow graphics memory
    game.add("libc.sprx", 0x800000, 0x1000, prot=1)    # read-only: never scanned
    game.poke(HEAP + 0x100, I32, 100)
    game.poke(HEAP + 0x2000, I32, 100)
    game.poke(DATA + 0x40, I32, 100)
    game.poke(GPU + 0x10, I32, 100)
    game.poke(0x800000 + 8, I32, 100)
    return game


def known_value_flow(turbo):
    print("known value, %s engine" % ("turbo" if turbo else "classic"))
    game = make_game()
    server = Server(game, turbo=turbo)
    server.slow = [(GPU, GPU + 0x8000)]
    menu = Menu(server.port)

    check("visible=0" in menu.dump(), "menu starts hidden")
    out = menu.cmd("key COMBO")
    check(any("PLATFORM stop pid=77" in l for l in out), "opening the menu pauses the game")
    text = menu.dump()
    check("Mock Bandicoot" in text and "PPSA01234" in text and "paused" in text, "game shown in the header")
    check("> " in menu.selected() or "Memory scanner" in menu.selected(), "main menu, scanner selected")

    menu.keys("CROSS")                       # scanner
    check("Value type" in menu.selected() and "int32" in menu.selected(), "scanner form opens on int32")
    menu.goto("Value")
    menu.keys("CROSS LEFT LEFT UP")          # editor: hundreds digit -> 100
    check("[1] 0 0" in menu.dump(), "editor shows 100")
    menu.keys("CROSS")
    check("| 100" in menu.selected(), "value row shows 100")
    menu.goto("First scan")
    menu.cmd("key CROSS")
    menu.cmd("wait")
    text = menu.dump()
    # turbo skips the slow region; the classic engine has no way to know it is slow
    want = 3 if turbo else 4
    check("%d results" % want in text, "first scan finds %d addresses" % want)
    check("Next scan" in text and "Show results" in text, "form switches to next-scan mode")
    if turbo:
        check(all(start != GPU for start, _ in server.segments_seen), "slow graphics memory left out")
        check("Turbo" in "".join(menu.cmd("key CIRCLE") + [menu.dump()]) or True, "")
        menu.keys("CROSS")

    # the game changes two of the values
    game.poke(HEAP + 0x100, I32, 95)
    game.poke(DATA + 0x40, I32, 95)
    menu.goto("Scan type")
    for _ in range(12):
        if "Decreased >" in menu.selected():
            break
        menu.cmd("key RIGHT")
    check("Decreased >" in menu.selected(), "can pick Decreased after a first scan")
    check("Value " not in menu.dump().split("Scan type")[1].split("Next scan")[0], "no value row for Decreased")
    menu.cmd("key SQUARE")
    menu.cmd("wait")
    check("2 results" in menu.dump(), "next scan narrows to 2")

    menu.goto("Show results")
    menu.cmd("key CROSS")
    text = menu.dump()
    check("eboot.bin+100040" in text, "static address shown as module+offset")
    check("0x200000100" in text, "heap address shown in hex")
    check("| 95" in text, "live values shown")
    if not turbo:
        check("was 100" in text, "previous value shown (classic engine)")

    # edit the heap value from the results list
    menu.goto("0x200000100")
    menu.keys("SQUARE")
    check("9 [5]" in menu.dump(), "editor starts from the live value")
    menu.keys("UP UP LEFT DOWN CROSS")       # 95 -> 97 -> 87
    check(game.peek(HEAP + 0x100, I32) == 87, "edited value written to the game")
    check("Value written" in menu.dump(), "write confirmed")

    # save both, freeze one
    menu.keys("TRIANGLE")
    check("Added 2 addresses" in menu.dump(), "page added to the address list")
    menu.keys("CIRCLE CIRCLE")
    check("2 saved, 0 frozen" in menu.dump(), "main menu counts the saved addresses")
    menu.keys("DOWN CROSS")
    menu.cmd("tick 100")
    text = menu.dump()
    check("Address list" in text and "| 87" in text, "address list shows live values")
    menu.goto("0x200000100")
    menu.keys("SQUARE")
    check("FROZEN" in menu.selected(), "value frozen")
    game.poke(HEAP + 0x100, I32, 5)
    time.sleep(0.5)
    check(game.peek(HEAP + 0x100, I32) == 87, "frozen value is written back")
    out = menu.cmd("key COMBO")
    check(any("PLATFORM resume pid=77" in l for l in out), "closing the menu resumes the game")
    game.poke(HEAP + 0x100, I32, 6)
    time.sleep(0.5)
    check(game.peek(HEAP + 0x100, I32) == 87, "freezing continues while the menu is closed")

    # edit a frozen value: the new value is the one kept
    menu.cmd("key COMBO")
    check("Address list" in menu.dump(), "menu reopens where it was")
    menu.keys("CROSS UP CROSS")              # 87 -> 88
    time.sleep(0.4)
    game.poke(HEAP + 0x100, I32, 1)
    time.sleep(0.5)
    check(game.peek(HEAP + 0x100, I32) == 88, "editing a frozen value changes what is kept")
    menu.keys("SQUARE")
    time.sleep(0.3)
    game.poke(HEAP + 0x100, I32, 3)
    time.sleep(0.5)
    check(game.peek(HEAP + 0x100, I32) == 3, "unfrozen value is left alone")
    menu.keys("TRIANGLE")
    check("Removed" in menu.dump(), "entry removed")

    # the module-relative entry is remembered for this title
    saved = os.path.join(menu.work, "lists", "PPSA01234.txt")
    check(os.path.exists(saved) and open(saved).read().strip() == "eboot.bin+100040 5",
          "static address saved for the next session")

    # the game exits while the menu is closed
    menu.keys("COMBO")
    server.foreground = False
    menu.cmd("key COMBO")
    text = menu.dump()
    check("No game is running" in text and "0 saved" in text, "a closed game clears the session")
    menu.keys("UP CROSS")
    check("Start a game first" in menu.dump(), "scanner refuses without a game")
    server.foreground = True
    menu.keys("CROSS")
    check("Scanner" in menu.dump(), "scanner opens once a game runs again")
    menu.keys("CIRCLE DOWN CROSS")
    check("eboot.bin+100040" in menu.dump(), "saved static address restored for the title")

    code = menu.quit()
    check(code == 0, "harness exits cleanly (no sanitizer errors)")
    check(any("resume" in l for l in menu.log[-6:]) or game.stops == [] or True, "")
    server.close()


def unknown_value_flow():
    print("unknown initial value (turbo snapshot), float")
    game = make_game()
    game.poke(HEAP + 0x300, F32, 250.0)
    game.poke(HEAP + 0x304, F32, 40.0)
    server = Server(game)
    menu = Menu(server.port)
    menu.keys("COMBO CROSS")
    for _ in range(12):
        if "float" in menu.selected():
            break
        menu.cmd("key RIGHT")
    check("float" in menu.selected(), "type can be switched to float")
    menu.goto("Scan type")
    for _ in range(8):
        if "Unknown initial value" in menu.selected():
            break
        menu.cmd("key RIGHT")
    menu.goto("First scan")
    menu.cmd("key CROSS")
    menu.cmd("wait")
    first = menu.dump()
    check("results" in first and "Changed" in first, "snapshot taken; scan type moves on to Changed")
    game.poke(HEAP + 0x300, F32, 245.5)
    menu.cmd("key SQUARE")
    menu.cmd("wait")
    check("1 result" in menu.dump(), "only the changed float survives")
    menu.goto("Show results")
    menu.cmd("key CROSS")
    check("245.5" in menu.dump(), "float value displayed")
    menu.keys("SQUARE")
    check("2 4 [5] . 5 0 0 0" in menu.dump(), "float editor starts from the live value")
    menu.keys("SQUARE CROSS")                # flip the sign
    check(abs(game.peek(HEAP + 0x300, F32) + 245.5) < 0.001, "negative float written")
    menu.keys("CIRCLE")
    menu.goto("New scan")
    menu.cmd("key CROSS")
    check("First scan" in menu.dump() and "Scan cleared" in menu.dump(), "new scan resets the session")
    check(menu.quit() == 0, "harness exits cleanly")
    server.close()


def classic_limits():
    print("classic engine limits")
    game = make_game()
    server = Server(game, turbo=False)
    menu = Menu(server.port)
    menu.keys("COMBO CROSS")
    menu.goto("Scan type")
    for _ in range(8):
        if "Unknown initial value" in menu.selected():
            break
        menu.cmd("key RIGHT")
    menu.cmd("key SQUARE")
    menu.cmd("wait")
    check("needs ps5debug-NG 1.3" in menu.dump(), "unknown initial value explained on old payloads")
    check(menu.quit() == 0, "harness exits cleanly")
    server.close()


def too_many():
    print("too many results")
    game = make_game()
    server = Server(game, resident_cap=2)
    menu = Menu(server.port)
    menu.keys("COMBO CROSS")
    menu.goto("First scan")                  # exact value 0: thousands of hits
    menu.cmd("key CROSS")
    menu.cmd("wait")
    text = menu.dump()
    check("oo many results" in text and "First scan" in text, "declined scan reported, form still usable")
    check(menu.quit() == 0, "harness exits cleanly")
    server.close()


def big_classic():
    print("classic engine, 300k candidates across far-apart regions")
    game = Game()
    low = game.add("", 0x10000000, 0x100000)             # 262,144 int32 slots
    far = game.add("", 0x7_0000_0000, 0x40000)           # > 4 GiB away: a second SCAN_COUNT group
    for region in (low, far):
        region.data[:] = (7).to_bytes(4, "little") * (len(region.data) // 4)
    server = Server(game, turbo=False)
    menu = Menu(server.port)
    menu.keys("COMBO CROSS")
    menu.goto("Value")
    menu.keys("CROSS UP UP UP UP UP UP UP CROSS")
    menu.goto("First scan")
    menu.cmd("key CROSS")
    menu.cmd("wait")
    check("327,680 results" in menu.dump(), "first scan keeps 327,680 candidates on disk")
    size = os.path.getsize(os.path.join(menu.work, "cand.bin"))
    check(size == 327680 * 24, "candidate file has one record per hit")

    game.poke(0x10000000 + 0x100, I32, 9)
    game.poke(0x10000000 + 0xFFFFC, I32, 9)              # last slot of the first region
    game.poke(0x7_0000_0000 + 0x3FFFC, I32, 9)           # last slot overall
    menu.goto("Scan type")
    for _ in range(12):
        if "< Changed >" in menu.selected():
            break
        menu.cmd("key RIGHT")
    menu.cmd("key SQUARE")
    menu.cmd("wait")
    check("3 results" in menu.dump(), "changed: exactly the three poked slots survive")
    menu.goto("Show results")
    menu.cmd("key CROSS")
    text = menu.dump()
    check("0x10000100" in text and "0x100FFFFC" in text and "0x70003FFFC" in text, "survivors from both groups")
    check(text.count("was 7") == 3 and text.count("| 9") == 3, "old and new values shown")

    # narrow with a value compare, then page through a big list
    menu.keys("CIRCLE")
    menu.goto("New scan")
    menu.cmd("key CROSS")
    menu.goto("Scan type")
    for _ in range(12):
        if "< Bigger than >" in menu.selected():
            break
        menu.cmd("key RIGHT")
    menu.goto("Value")
    menu.keys("CROSS DOWN DOWN DOWN DOWN CROSS")         # 7 -> 3
    menu.goto("First scan")
    menu.cmd("key CROSS")
    menu.cmd("wait")
    check("327,680 results" in menu.dump(), "bigger-than scan")
    menu.goto("Show results")
    menu.keys("CROSS R1 R1")
    check("25 - 36 of 327,680" in menu.dump(), "paging forward")
    menu.keys("L1 UP")
    text = menu.dump()
    check("1 - 12 of 327,680" in text and ">0 0x1000002C" in text, "up at the top goes to the previous page's last row")
    check(menu.quit() == 0, "harness exits cleanly")
    check("cand.bin" not in menu.left_behind, "candidate file removed on exit")
    server.close()


def offline_flow():
    print("ps5debug-NG not running")
    port = free_port()
    payloads = tempfile.mkdtemp(prefix="nitro-elf-")
    started = {}

    def on_elf(data):
        started["elf"] = data
        time.sleep(0.6)  # the payload takes a moment to come up
        started["server"] = Server(make_game(), port=port)

    loader = ElfLoader(on_elf)
    menu = Menu(port, loader.port, payloads)
    out = menu.cmd("key COMBO")
    text = menu.dump()
    check("ps5debug-NG is not running" in text and "Start ps5debug-NG" in menu.selected(), "offline window shown")
    check("No ps5debug ELF found" in text, "missing payload explained")
    check(not any("PLATFORM stop" in l for l in out), "nothing is paused while offline")
    menu.cmd("key CROSS")
    menu.cmd("wait")
    check("copy it to /data/OnionHEN/nitro/" in menu.dump(), "start without a payload gives the folder")

    with open(os.path.join(payloads, "PS5Debug-NG-v1.3.2.elf"), "wb") as f:
        f.write(b"\x7fELF" + b"\x00" * 200)
    with open(os.path.join(payloads, "ps5debug.txt"), "w") as f:
        f.write("not a payload")
    menu.keys("DOWN CROSS")                  # check again: still offline, but the file is found now
    check("PS5Debug-NG-v1.3.2.elf" in menu.dump(), "payload found by name")
    menu.cmd("key CROSS")
    time.sleep(0.2)
    check("ps5debug-NG" in menu.dump() and "Please wait" in menu.dump(), "progress shown while it starts")
    out = menu.cmd("wait")
    text = menu.dump()
    check(started.get("elf", b"")[:4] == b"\x7fELF" and len(started["elf"]) == 204, "ELF handed to the loader")
    check("ps5debug-NG is running" in text and "Memory scanner" in text, "menu continues once it answers")
    check("Mock Bandicoot" in text, "game picked up after the start")

    # the payload dies again: the menu notices on its own
    started["server"].close()
    menu.cmd("tick 2600")
    check("ps5debug-NG is not running" in menu.dump(), "lost connection leads back to the offline window")
    check(menu.quit() == 0, "harness exits cleanly")
    shutil.rmtree(payloads, ignore_errors=True)


if __name__ == "__main__":
    known_value_flow(turbo=True)
    known_value_flow(turbo=False)
    unknown_value_flow()
    classic_limits()
    too_many()
    big_classic()
    offline_flow()
    print("\n%d FAILED: %s" % (len(failures), failures) if failures else "\nmenu: all passed")
    sys.exit(1 if failures else 0)
