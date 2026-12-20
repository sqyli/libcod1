"""Drives a running game through Wayland input.
input.py <log file> [keys, default "wsad"]: holds each key (wtype) and checks the player moves;
  the game must be started with "+bind p viewpos". Prints one line per key; exit status =
  number of failures. Presses Escape first (MP team menu) unless INPUT_NO_ESCAPE is set.
input.py <log file> click:<x>,<y>[;<x>,<y>...]: clicks menu items at 640x480 UI coordinates
  through the suite's virtual pointer (tests/vpointer.py, its fifo in $PTR). The UI cursor
  moves 1:1 with relative motion and stops at the screen edges: push it to the corner first.
Needs WAYLAND_DISPLAY."""
import os
import re
import subprocess
import sys
import time

log = sys.argv[1]
POS = re.compile(r"^\((-?\d+) (-?\d+) (-?\d+)\) : (-?\d+)", re.M)


def key(name, hold=0.05):
    subprocess.run(["wtype", "-P", name, "-s", str(int(hold * 1000)), "-p", name], check=True)
    time.sleep(0.3)


def viewpos():
    n = len(POS.findall(open(log, errors="replace").read()))
    key("p")
    for _ in range(20):
        found = POS.findall(open(log, errors="replace").read())
        if len(found) > n:
            return tuple(map(int, found[-1][:3]))
        time.sleep(0.2)
    return None


def pointer(*lines):
    with open(os.environ["PTR"], "w") as f:
        f.write("".join(l + "\n" for l in lines))
    # vpointer plays the sleeps itself: wait until it's through them
    time.sleep(sum(float(l.split()[1]) for l in lines if l.startswith("sleep ")) + 0.2)


def click(x, y):
    # onto the window first (it's centered; the game locks the pointer only once it's inside),
    # then relative moves: push the UI cursor into the corner, out to x,y
    pointer("abs 1 1 2 2", "sleep 0.3", "move -4000 -4000", "sleep 0.3", f"move {x} {y}", "sleep 0.3", "click left",
            "sleep 1.5")


if len(sys.argv) > 2 and sys.argv[2].startswith("click:"):
    for xy in sys.argv[2][6:].split(";"):
        click(*xy.split(","))
    time.sleep(1)
    sys.exit(0)

if not os.environ.get("INPUT_NO_ESCAPE"):  # MP: close the team menu (SP would pause)
    key("Escape")
    time.sleep(1)
failed = 0
for name in sys.argv[2] if len(sys.argv) > 2 else "wsad":
    p0 = viewpos()
    key(name, hold=1.5)
    p1 = viewpos()
    moved = p0 and p1 and sum(abs(a - b) for a, b in zip(p0, p1)) > 20
    print(f"{'ok  ' if moved else 'FAIL'} key {name}: {p0} -> {p1}")
    failed += not moved
sys.exit(failed)
