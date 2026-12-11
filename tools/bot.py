#!/usr/bin/env python3
"""Headless end-to-end test: a bot plays the dungeon over serial.

It boots the ISO in QEMU, picks the menu entry, explores each level, fights,
takes the stairs, and then checks that Linux really came up afterwards.

    tools/bot.py [--tries N] [--shots DIR] [--v86]
"""
import argparse, collections, os, re, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from vt import Machine

MOVES = {(-1, 0): "h", (1, 0): "l", (0, -1): "k", (0, 1): "j",
         (-1, -1): "y", (1, -1): "u", (-1, 1): "b", (1, 1): "n"}
W, H = 78, 20


class Bot:
    def __init__(self, m, shots=None, verbose=False):
        self.m, self.shots, self.verbose = m, shots, verbose
        self.depth_seen = 0

    def shot(self, name):
        if self.shots:
            self.m.screenshot(os.path.join(self.shots, name + ".png"))

    def key(self, k):
        self.m.send(k)
        self.m.pump(quiet=0.04, limit=1.0)

    def bfs(self, grid, start, goal):
        """First step of a shortest path from start to any cell satisfying goal."""
        prev = {start: None}
        q = collections.deque([start])
        while q:
            cur = q.popleft()
            if cur != start and goal(cur):
                while prev[cur] != start:
                    cur = prev[cur]
                return (cur[0] - start[0], cur[1] - start[1])
            for d in MOVES:
                n = (cur[0] + d[0], cur[1] + d[1])
                if n in prev or not (0 <= n[0] < W and 0 <= n[1] < H):
                    continue
                c = grid[n[1]][n[0]]
                if c in "# ":
                    continue
                # Walk around monsters unless one is the target.
                if c.isalpha() and not goal(n):
                    continue
                prev[n] = cur
                q.append(n)
        return None

    def step(self):
        lines = self.m.lines()
        st = re.search(r"HP (-?\d+)/(\d+).*!(\d+) \?(\d+)\s+Depth (\d+)/(\d+)", lines[21])
        if not st:
            self.key(" ")
            return
        hp, maxhp, potions, scrolls, depth, maxdepth = map(int, st.groups())
        if depth != self.depth_seen:
            self.depth_seen = depth
            print(f"  depth {depth}: {lines[21].strip()}", flush=True)
            self.shot(f"depth{depth}")
        grid = [l[:W] for l in lines[1:1 + H]]
        me = next(((l.index("@"), y) for y, l in enumerate(grid) if "@" in l), None)
        if not me:
            self.key(" ")
            return
        at = lambda p: grid[p[1]][p[0]]
        cells = [(x, y) for y in range(H) for x in range(W)]
        mons = [p for p in cells if at(p).isalpha()]
        adjacent = [p for p in mons if max(abs(p[0] - me[0]), abs(p[1] - me[1])) == 1]

        if hp * 100 < maxhp * 45 and potions and mons:
            return self.key("q")
        if adjacent:
            t = adjacent[0]
            return self.key(MOVES[(t[0] - me[0], t[1] - me[1])])
        if mons:
            # Let them come to us; we get the first swing.
            return self.key(".")
        if hp * 100 < maxhp * 75:
            return self.key("q" if hp * 100 < maxhp * 35 and potions > 2 else ".")

        def frontier(p):
            for dy in (-1, 0, 1):
                for dx in (-1, 0, 1):
                    x, y = p[0] + dx, p[1] + dy
                    if 0 <= x < W and 0 <= y < H and grid[y][x] == " ":
                        return True
            return False

        d = (self.bfs(grid, me, lambda p: at(p) in "!?)[")
             or self.bfs(grid, me, frontier))
        if d:
            return self.key(MOVES[d])
        if at(me) == "@" and "jump" in lines[0] or "descend" in lines[0]:
            if depth == maxdepth:
                self.shot("final")
            return self.key(">")
        d = self.bfs(grid, me, lambda p: at(p) == ">")
        if d:
            return self.key(MOVES[d])
        if scrolls:
            return self.key("r")
        # Standing on the stairs with a stale message line, most likely.
        self.key(">")

    def play(self, limit=6000):
        for _ in range(limit):
            text = self.m.text()
            if "YOU HAVE DIED" in text:
                print("  " + " / ".join(l.strip() for l in text.split("\n") if l.strip())[:230])
                return "died"
            if "YOU HAVE REACHED RING 0" in text:
                self.shot("won")
                return "won"
            self.step()
        return "timeout"


def run(shots=None, v86=False):
    mon = os.path.join(shots, "qemu-monitor.sock") if shots else None
    if v86:     # the browser build, under Node (no screenshots there)
        here = os.path.dirname(os.path.abspath(__file__))
        m = Machine(cmd=["node", os.path.join(here, "v86-serial.mjs")])
    else:
        m = Machine(monitor=mon)
    try:
        if not m.wait_for("bottom of a dungeon", 60):
            return "no-menu"
        m.pump()
        bot = Bot(m, shots)
        bot.shot("menu")
        m.send("\r")
        if not m.wait_for("Press any key to begin", 30):
            return "no-title"
        m.pump()
        bot.shot("title")
        time.sleep((os.getpid() + time.time_ns()) % 700 / 1000)
        m.send(" ")
        m.pump(quiet=0.3)
        result = bot.play()
        if result != "won":
            return result
        print("  took the stairs; waiting for Linux...", flush=True)
        if not m.wait_for("RING 0 REACHED", 180):
            print(m.raw[-1500:].decode(errors="replace"))
            return "won-but-no-kernel"
        m.pump(quiet=1.0)
        tail = m.raw[-900:].decode(errors="replace")
        print("\n".join("  | " + l for l in tail.splitlines() if l.strip())[-700:])
        bot.shot("linux")
        return "booted"
    finally:
        m.close()


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--tries", type=int, default=5)
    ap.add_argument("--shots")
    ap.add_argument("--v86", action="store_true",
                    help="test the browser build (web/ring0.iso in v86)")
    a = ap.parse_args()
    if a.shots:
        os.makedirs(a.shots, exist_ok=True)
    tally = collections.Counter()
    for i in range(a.tries):
        print(f"run {i + 1}:", flush=True)
        r = run(a.shots, a.v86)
        tally[r] += 1
        print(f"  -> {r}", flush=True)
        if r == "booted" and a.shots:
            break
    print(dict(tally))
    sys.exit(0 if tally["booted"] else 1)
