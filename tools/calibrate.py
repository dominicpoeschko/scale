#!/usr/bin/env python3
"""Calibrate the scale through the debugger: tells which weight goes where, sees it arrive, waits until it stands
still, takes the reading and asks for the next one.

    calibrate.py cells        upside down: every foot (load cell) alone, 100 g to 1 g
    calibrate.py platform     upright: 200 g to 1 kg in the middle and over the corners
    calibrate.py runs         upright: five times off and on, 500 g on, off, on, off - does it repeat?
    calibrate.py check        upright: 500 g, 1 kg and both together - does it read right?
    calibrate.py feet         upright and empty: what each foot carries, to level the feet (after `cells`)
    calibrate.py watch        only show the scale
    calibrate.py report       the factors out of the session file, no scale needed
    calibrate.py try|save     give the scale the factors of `report` (or --factors a b c d)
    calibrate.py record FILE  the raw codes as CSV, for host/replay_csv
    calibrate.py tare|hold|release

The scale's side is src/Service.hpp. Everything measured is appended to calibration/session.jsonl; `cells` and
`platform` go on where the file ends, `runs` and `check` start over, `runs` keeps its raw codes in calibration/runs_<when>/.
Keys: r = take the last reading again, q = quit.
"""
import argparse
import curses
import json
import re
import statistics
import struct
import subprocess
import sys
import time
from dataclasses import dataclass, field
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SDK = ROOT.parent / "Kvasir_SDK"
CELLS = 4
RING = 16
WORDS = 20
BLOCK_BYTES = (WORDS + RING * (CELLS + 1)) * 4
MAGIC = 0x5CA1E001
MODES = ["taring", "weighing", "calibrating", "off", "error"]
HOLD, RELEASE, TARE, TRY, STORE = 1, 2, 3, 4, 5

STILL_ROUNDS = 8      # rounds that must agree before a reading starts
READ_ROUNDS = 12      # rounds a reading is the mean of
# peak to peak within STILL_ROUNDS (noise is 4-5 counts rms, 1 g about 23 counts)
STILL_COUNTS = 45
RUNS = 5
CREEP_COUNTS = 12     # and between the means of their two halves


# ---- the scale -------------------------------------------------------------------------------------------------------

@dataclass
class Round:
    n: int
    ms: int
    codes: tuple


@dataclass
class State:
    mode: str
    hold_left: float
    rounds: int
    grams: float
    offsets: tuple
    factors: tuple
    answer: int
    result: int


def decode(raw: bytes) -> tuple[State, list[Round]]:
    w = struct.unpack(f"<{BLOCK_BYTES // 4}I", raw)
    f = struct.unpack(f"<{BLOCK_BYTES // 4}f", raw)
    if w[0] != MAGIC:
        raise OSError(
            f"no calibration block in the scale (found {w[0]:#010x}): is the new firmware on it?")
    mode = MODES[w[9]] if w[9] < len(MODES) else "?"
    state = State(mode, w[8] / 1000, w[10], f[11],
                  f[12:16], f[16:20], w[6], w[7])
    rounds = []
    # the oldest entry may be being overwritten
    for n in range(max(0, w[10] - RING + 1), w[10]):
        at = WORDS + (n % RING) * (CELLS + 1)
        rounds.append(
            Round(n, w[at], struct.unpack_from("<4i", raw, (at + 1) * 4)))
    return state, rounds


class Scale:
    """The real one, through the running printer."""

    def __init__(self, build: Path, target: str):
        sys.path.insert(0, str(SDK / "uc_log" / "tools"))
        import uc_log_client
        self.uc = uc_log_client
        self.socket = uc_log_client.control_socket_path(
            build / "rtt_log" / target)
        self.bench = [sys.executable, "-B",
                      str(SDK / "tools" / "kvasir_bench.py")]
        if not uc_log_client.alive(self.socket):
            subprocess.run([*self.bench, "printer", "start", str(build),
                           target], check=True, stdout=subprocess.DEVNULL)
        names = subprocess.run(
            ["nm", "-C", str(build / f"{target}.elf")], capture_output=True, text=True, check=True)
        found = [line.split()[0] for line in names.stdout.splitlines()
                 if line.endswith("::serviceBlock")]
        if len(found) != 1:
            raise OSError(
                f"{target}.elf has {len(found)} serviceBlock symbols, expected one")
        self.address = int(found[0], 16)
        self.sequence = int(time.time()) & 0xFFFFFF

    def poll(self) -> tuple[State, list[Round]]:
        try:
            answer = self.uc.request(
                self.socket, self.uc.req_read([(self.address, BLOCK_BYTES)]))
        except self.uc.ControlError as e:
            raise OSError(str(e)) from e
        return decode(bytes.fromhex(answer["data"][0]))

    def ask(self, command: int, arguments=(0, 0, 0, 0)) -> bool:
        self.sequence = (self.sequence + 1) & 0xFFFFFF
        request = self.sequence << 8 | command
        words = [(self.address + 8 + 4 * i, a)
                 for i, a in enumerate(arguments)] + [(self.address + 4, request)]
        try:
            self.uc.request(self.socket, self.uc.req_write(words))
        except self.uc.ControlError as e:
            raise OSError(str(e)) from e
        end = time.monotonic() + 3
        while time.monotonic() < end:
            state, _ = self.poll()
            if state.answer == request:
                return state.result == 0
            time.sleep(0.05)
        raise OSError("the scale does not answer")

    def factors(self, values, store: bool) -> bool:
        return self.ask(STORE if store else TRY, struct.unpack("<4I", struct.pack("<4f", *values)))


# ---- the arithmetic --------------------------------------------------------------------------------------------------

@dataclass
class Reading:
    phase: str
    where: str          # "foot 2", "middle", "corner 3"; "" for an empty scale
    grams: float
    codes: list         # mean per cell
    noise: list         # standard deviation per cell
    time: float
    shown: float = 0.0  # what the scale itself read then, in grams


def loaded(readings: list[Reading]) -> list[tuple[Reading, list[float]]]:
    """Every reading with a load and what the load did to the cells: against the empty readings before and after it,
    the zero in between taken as moving evenly."""
    out = []
    empties = [r for r in readings if r.grams == 0]
    for r in readings:
        if not r.grams:
            continue
        before = max((e for e in empties if e.time <= r.time),
                     key=lambda e: e.time, default=None)
        after = min((e for e in empties if e.time > r.time),
                    key=lambda e: e.time, default=None)
        if before is None and after is None:
            continue
        before, after = before or after, after or before
        k = (r.time - before.time) / (after.time -
                                      before.time) if after.time > before.time else 0.0
        out.append((r, [c - (b + k * (a - b))
                   for c, b, a in zip(r.codes, before.codes, after.codes)]))
    return out


def constant(name: str) -> float:
    """A number the firmware weighs with, out of its source: the two must not differ."""
    text = (ROOT / "src" / "Scale.hpp").read_text()
    return float(re.search(rf"constexpr float {name}\s*=\s*([-+0-9.'e]+)f;", text)[1].replace("'", ""))


CURVE, CURVE_LIMIT = constant("cellCurve"), constant("curveLimit")


def straightened(grams: float) -> float:
    """What a cell carries, from what it reads with its factor alone (Scale.hpp)."""
    g = max(-CURVE_LIMIT, min(CURVE_LIMIT, grams))
    return grams + CURVE * g * abs(g)


def cell_of(delta) -> int:
    return max(range(CELLS), key=lambda i: abs(delta[i]))


def cell_factors(readings: list[Reading]) -> list[float | None]:
    """Grams per count of each cell from loads on that cell alone: the line through zero that misses the loads by the
    least grams, so the heavy ones decide."""
    top, bottom = [0.0] * CELLS, [0.0] * CELLS
    for r, delta in loaded(readings):
        i = cell_of(delta)
        top[i] += r.grams * delta[i]
        bottom[i] += delta[i] ** 2
    return [t / b if b else None for t, b in zip(top, bottom)]


def solve(a: list[list[float]], b: list[float]) -> list[float] | None:
    n = len(b)
    m = [row[:] + [v] for row, v in zip(a, b)]
    for c in range(n):
        p = max(range(c, n), key=lambda r: abs(m[r][c]))
        if abs(m[p][c]) < 1e-9 * max(abs(a[i][i]) for i in range(n)):
            return None
        m[c], m[p] = m[p], m[c]
        for r in range(n):
            if r != c:
                k = m[r][c] / m[c][c]
                m[r] = [x - k * y for x, y in zip(m[r], m[c])]
    return [m[i][n] / m[i][i] for i in range(n)]


def platform_factors(readings: list[Reading]) -> list[float] | None:
    """The four factors that make every load on the platform read its mass, wherever it stood: least squares."""
    rows = loaded(readings)
    if len(rows) < CELLS:
        return None
    a = [[sum(d[i] * d[j] for _, d in rows) for j in range(CELLS)]
         for i in range(CELLS)]
    bent, factors = [0.0] * len(rows), None
    for _ in range(4):      # what the curve takes from each load depends on the factors
        factors = solve(a, [sum(d[i] * (r.grams + b)
                        for (r, d), b in zip(rows, bent)) for i in range(CELLS)])
        if factors is None:
            return None
        bent = [sum(x * f - straightened(x * f)
                    for x, f in zip(d, factors)) for _, d in rows]
    return factors


def errors(readings: list[Reading], factors) -> list[tuple[Reading, float]]:
    """How far each load reads off. A load on one cell alone is read by that cell: the others add only noise."""
    out = []
    for r, delta in loaded(readings):
        grams = [straightened(d * f) for d, f in zip(delta, factors)]
        out.append(
            (r, (grams[cell_of(delta)] if r.phase == "cells" else sum(grams)) - r.grams))
    return out


def feet(codes, cells: list[Reading]) -> list[float] | None:
    """What each foot carries of the scale itself: against the upside down scale, whose feet carry nothing. A foot in
    the air reads about -33 g, twice what the foot itself weighs."""
    factors = cell_factors(cells)
    if None in factors:
        return None
    zero = [r for r in cells if r.grams == 0][-1].codes
    return [(c - z) * f for c, z, f in zip(codes, zero, factors)]


def feet_advice(carried: list[float]) -> str:
    """The feet of one diagonal rock when the other one carries the scale."""
    low = min(range(CELLS), key=lambda i: carried[i])
    if carried[low] >= 0.1 * sum(carried):
        return "good: every foot carries its part"
    return f"foot {low + 1} {'hangs in the air' if carried[low] < -15 else 'carries too little'}: make it longer"


# ---- the guide -------------------------------------------------------------------------------------------------------

@dataclass
class Step:
    where: str
    grams: float | None     # None: switch the scale off and on

    def text(self) -> str:
        if self.grams is None:
            return "Take everything off. Hold the button until OFF shows, let go, wait 5 s, press it to switch on"
        if self.grams == 0:
            return "Take everything off the scale"
        return f"Put {self.grams:g} g {self.where}"


def cells_steps() -> list[Step]:
    steps = [Step("", 0)]
    for n in range(1, CELLS + 1):
        where = "on the centre of a foot, any one" if n == 1 else "on a foot you have not done yet"
        steps += [Step(where, 100), Step("", 0)]
        same = "on the same foot"
        steps += [Step(same, 50), Step("", 0)] + [Step(same, g)
                                                  for g in (20, 10, 5, 2, 1)] + [Step("", 0)]
    return steps


def platform_steps() -> list[Step]:
    steps = [Step("", 0)] + [Step("in the middle", g)
                             for g in (200, 500, 1000)] + [Step("", 0)]
    for n in range(1, CELLS + 1):
        where = "over a corner, any one" if n == 1 else "over a corner you have not done yet"
        steps += [Step(where, 500),
                  Step("over the same corner", 1000), Step("", 0)]
    return steps


def runs_steps() -> list[Step]:
    middle = [Step("in the middle", 500), Step("", 0)]
    return [Step("", None), Step("", 0), *middle, *middle] * RUNS


def check_steps() -> list[Step]:
    """The loads one by one and together. Together they read the sum of the two whatever the weights really weigh, if
    the cells are straight."""
    steps = [Step("", 0)]
    for where in ("in the middle", "over a corner, any one"):
        same = where.replace("a corner, any one", "the same corner")
        steps += [Step(where, 500), Step(same, 1000),
                  Step(f"{same} (1 kg and 500 g together)", 1500), Step("", 0)]
    return steps


def check_report(readings: list[Reading]) -> list[str]:
    out = [f"  {r.grams:6g} g  showed {r.shown:8.2f}  off {r.shown - r.grams:+6.2f} g   {r.where}" for r in readings]
    for n in range(1, len(readings) - 2, 4):
        one, two, both = (r.shown for r in readings[n:n + 3])
        out.append(
            f"  together less one by one: {both - one - two:+.2f} g   {readings[n].where}")
    return out


def runs_report(readings: list[Reading]) -> list[str]:
    """What the scale showed, a line per run, and how far the runs are apart."""
    out, columns = ["run   empty   500 g   empty   500 g   empty"], [
        [] for _ in range(5)]
    for n in range(len(readings) // 6):
        shown = [r.shown for r in readings[6 * n + 1:6 * n + 6]]
        out.append(f"{n + 1:3}  " + " ".join(f"{g:7.2f}" for g in shown))
        for c, g in zip(columns, shown):
            c.append(g)
    if len(columns[0]) > 1:
        loads, zeros = columns[1] + \
            columns[3], columns[0] + columns[2] + columns[4]
        out.append(
            f"500 g: mean {statistics.fmean(loads):.2f}, from {min(loads):.2f} to {max(loads):.2f}")
        out.append(f"empty: from {min(zeros):+.2f} to {max(zeros):+.2f}")
    return out


@dataclass
class Guide:
    """Rounds in, instructions out. A reading counts once the load asked for is there and stands still."""
    phase: str
    steps: list[Step]
    # the scale's factors; may be far off, that is why we are here
    old: tuple
    readings: list[Reading] = field(default_factory=list)
    window: list[Round] = field(default_factory=list)
    note: str = ""
    seen: int = -1
    gone: bool = False

    @property
    def step(self) -> Step | None:
        return self.steps[len(self.readings)] if len(self.readings) < len(self.steps) else None

    @property
    def factors(self) -> list[float]:
        """The old factors, and the new one of every cell that has been measured."""
        new = cell_factors(self.readings) if self.phase == "cells" else [
            None] * CELLS
        return [n or o for n, o in zip(new, self.old)]

    def grams(self, codes) -> list[float]:
        empty = next((r.codes for r in reversed(
            self.readings) if r.grams == 0), None)
        return [(c - e) * f for c, e, f in zip(codes, empty, self.factors)] if empty else [0.0] * CELLS

    def back(self) -> None:
        if self.readings:
            self.readings.pop()
        self.window.clear()
        self.note = "last reading dropped"

    def wrong(self, codes) -> str | None:
        """Why this is not the load the step asks for, or None."""
        step = self.step
        if not self.readings:
            return None
        g = self.grams(codes)
        total, i = sum(g), max(range(CELLS), key=lambda n: g[n])
        counted = range(CELLS)
        if self.phase == "cells":
            done = [cell_of(d) for r, d in loaded(
                self.readings) if r.grams == 100]
            if step.grams and total > 15:
                if g[i] < 0.9 * total:
                    return "more than one foot carries it: put it on the centre of the foot"
                if step.grams == 100 and i in done:
                    return f"foot of cell {i + 1} is done already: take another one"
                if step.grams < 100 and i != done[-1]:
                    return f"that is cell {i + 1}, the last one was cell {done[-1] + 1}: use the same foot"
            if done and step.grams != 100:
                counted = [done[-1]]
        if self.phase == "platform" and "corner" in step.where and total > 0.8 * step.grams:
            done = [cell_of(d) for r, d in loaded(self.readings)
                    if r.grams == 500 and "corner" in r.where]
            if g[i] < 0.6 * total:
                return "not over a corner: put it right over a foot"
            if step.grams == 500 and i in done:
                return f"corner {i + 1} is done already: take another one"
            if step.grams == 1000 and i != done[-1]:
                return f"that is corner {i + 1}, the last one was {done[-1] + 1}: use the same corner"
        # against the reading before, not the empty scale: the zero creeps, and 1 g is little
        last = self.readings[-1]
        if last.grams is None:
            return None
        factors = self.factors
        now = last.grams + \
            sum((codes[n] - last.codes[n]) * factors[n] for n in counted)
        # how far off the factors may be: a new foot's 100 g is read with the old one
        share = 0.06 if self.phase != "cells" else 0.25 if step.grams == 100 else 0.03
        if abs(now - step.grams) > 0.45 + share * abs(step.grams - last.grams):
            return f"waiting: {now:.1f} g on it"
        return None

    def power(self, state: State | None) -> Reading | None:
        """The step that switches the scale off and on: seen by it being gone, then taring."""
        if state is None or state.mode == "off":
            self.gone, self.note = True, "off; now switch it on"
        elif not self.gone:
            self.note = "still on"
        elif state.mode != "weighing":
            self.note = "on again, taring: hands off"
        else:
            self.gone = False
            self.window.clear()
            self.readings.append(Reading(self.phase, "", None, [
                                 0.0] * CELLS, [0.0] * CELLS, time.time()))
            return self.readings[-1]
        return None

    def feed(self, rounds: list[Round]) -> Reading | None:
        # the scale was switched off and on
        if rounds and rounds[-1].n < self.seen:
            self.seen = -1
            self.window.clear()
        for r in rounds:
            if r.n <= self.seen or self.step is None or self.step.grams is None:
                continue
            if self.seen >= 0 and r.n != self.seen + 1:
                self.window.clear()
            self.seen = r.n
            self.window.append(r)
            reading = self.look()
            if reading:
                return reading
        return None

    def look(self) -> Reading | None:
        w = self.window
        still = [r.codes for r in w[:STILL_ROUNDS]]
        cells = list(zip(*[r.codes for r in w]))
        if len(w) >= 2 and any(max(c) - min(c) > STILL_COUNTS for c in cells):
            del w[:-1]
            self.note = "moving"
            return None
        if len(still) < STILL_ROUNDS:
            self.note = "waiting until it stands still"
            return None
        half = STILL_ROUNDS // 2
        first = [statistics.fmean(c[:half]) for c in zip(*still)]
        second = [statistics.fmean(c[half:]) for c in zip(*still)]
        if any(abs(a - b) > CREEP_COUNTS for a, b in zip(first, second)):
            del w[0]
            self.note = "settling"
            return None
        why = self.wrong([statistics.fmean(c) for c in cells])
        if why:
            del w[0]
            self.note = why
            return None
        if len(w) < STILL_ROUNDS + READ_ROUNDS:
            self.note = f"reading, hands off ({len(w) - STILL_ROUNDS}/{READ_ROUNDS})"
            return None
        taken = list(zip(*[r.codes for r in w[STILL_ROUNDS:]]))
        reading = Reading(self.phase, self.step.where if self.step.grams else "", self.step.grams,
                          [statistics.fmean(c) for c in taken], [statistics.pstdev(c) for c in taken], time.time())
        self.readings.append(reading)
        w.clear()
        self.note = "taken"
        return reading


# ---- the session file ------------------------------------------------------------------------------------------------

def load(path: Path, phase: str | None = None) -> list[Reading]:
    readings: list[Reading] = []
    if path.exists():
        for line in path.read_text().splitlines():
            entry = json.loads(line)
            if entry["kind"] == "reading":
                readings.append(Reading(**entry["reading"]))
            elif entry["kind"] == "back" and readings:
                readings.pop()
            elif entry["kind"] == "restart":
                readings = [r for r in readings if r.phase != entry["phase"]]
    return [r for r in readings if phase in (None, r.phase)]


def append(path: Path, kind: str, **entry) -> None:
    path.parent.mkdir(exist_ok=True)
    with path.open("a") as f:
        f.write(json.dumps(
            {"kind": kind, "at": time.strftime("%F %T"), **entry}) + "\n")


def report(path: Path) -> tuple[list[str], list[float] | None]:
    out, best = [], None
    for phase, fit in (("cells", cell_factors), ("platform", platform_factors)):
        readings = load(path, phase)
        factors = fit(readings)
        if not factors or None in factors:
            if readings:
                out.append(
                    f"{phase}: {len(readings)} readings, not enough for four factors yet")
            continue
        best = factors
        out.append(f"{phase}: factors " +
                   " ".join(f"{f:.7f}" for f in factors))
        for r, e in errors(readings, factors):
            delta = next(d for q, d in loaded(readings) if q is r)
            out.append(
                f"  cell {cell_of(delta) + 1}  {r.grams:6g} g  error {e:+6.2f} g   {r.where}")
    runs = load(path, "runs")
    if len(runs) >= 6:
        out += ["runs, what the scale showed:", *runs_report(runs)]
    check = load(path, "check")
    if check:
        out += ["check, what the scale showed:", *check_report(check)]
    return out, best


# ---- the screen ------------------------------------------------------------------------------------------------------

class Screen:
    def __init__(self, window):
        self.w = window
        curses.curs_set(0)
        curses.use_default_colors()
        for i, c in enumerate((curses.COLOR_GREEN, curses.COLOR_YELLOW, curses.COLOR_CYAN, curses.COLOR_RED), 1):
            curses.init_pair(i, c, -1)
        window.nodelay(True)

    def line(self, y, text, colour=0, bold=False):
        height, width = self.w.getmaxyx()
        if y < height:
            self.w.addnstr(y, 2, text, max(
                0, width - 3), curses.color_pair(colour) | (curses.A_BOLD if bold else 0))

    def draw(self, state, last, guide, problem, carried=None):
        self.w.erase()
        if guide:
            step = guide.step
            self.line(
                1, f"{guide.phase}: step {min(len(guide.readings) + 1, len(guide.steps))} of {len(guide.steps)}")
            self.line(
                3, f">>  {step.text()}" if step else ">>  Done. Press q; Claude takes it from here.", 3, True)
            self.line(4, f"    {guide.note}", 1 if guide.note.startswith(
                ("reading", "taken")) else 2)
        if carried:
            self.line(1, "What each foot carries of the empty scale")
            self.line(3, f">>  {feet_advice(carried)}", 3, True)
            for i, g in enumerate(carried):
                self.line(5 + i, f"  foot {i + 1}  {g:7.0f} g  " + "#" * min(50, max(0, int(g / 12))),
                          4 if g < 0.1 * sum(carried) else 1)
        elif problem:
            self.line(6, problem, 4, True)
        if state and last and not carried:
            self.line(8, "cell        code    grams")
            grams = guide.grams(last.codes) if guide else [
                (c - o) * f for c, o, f in zip(last.codes, state.offsets, state.factors)]
            for i in range(CELLS):
                bar = "#" * min(40, int(abs(grams[i]) / 5 + 0.5))
                self.line(
                    9 + i, f"  {i + 1}   {last.codes[i]:9d} {grams[i]:8.1f}  {bar}")
            self.line(13, f"  sum          {sum(grams):8.1f}      scale shows {state.grams:.1f} g, {state.mode}, "
                      f"stays on for {state.hold_left / 60:.0f} min")
        if guide:
            for i, r in enumerate(guide.readings[-6:]):
                taken = r.grams is not None
                what = f"taken: {r.grams:6g} g   noise {max(r.noise):.1f} counts" if taken else "off and on"
                self.line(15 + i, f"  {what}")
        self.line(22, "r = last reading again    q = quit")
        self.w.refresh()

    def key(self) -> str:
        c = self.w.getch()
        return chr(c) if 0 < c < 256 else ""


class Plain:
    """The same without a terminal: a line whenever something changed."""

    def __init__(self):
        self.last = None

    def draw(self, _state, last, guide, problem, carried=None):
        if carried:
            problem = f"{[round(g) for g in carried]} {feet_advice(carried)}"
        note = problem or (guide.note.split(" (")[0] if guide else "")
        now = (guide.step.text() if guide and guide.step else "", note)
        if now != self.last:
            self.last = now
            print(time.strftime("%T"), "|".join(now),
                  last.codes if last else "", flush=True)

    def key(self) -> str:
        return ""


class Recorder:
    """Every round of `runs` as the UART's CSV (Telemetry.hpp), a file per run, a directory per series."""

    def __init__(self, parent: Path):
        self.directory, self.seen = parent / time.strftime("runs_%F_%H%M"), -1

    def add(self, number: int, rounds: list[Round]) -> None:
        if rounds and rounds[-1].n < self.seen:
            self.seen = -1
        new = [r for r in rounds if r.n > self.seen]
        if new:
            self.directory.mkdir(parents=True, exist_ok=True)
            with (self.directory / f"run_{number}.csv").open("a") as f:
                f.writelines(
                    ",".join(map(str, (r.ms * 1_000_000, *r.codes, 0))) + "\n" for r in new)
            self.seen = new[-1].n


def run(scale, screen, guide: Guide | None, session: Path, until=None, cells=None) -> None:
    next_hold, state, last, problem, seen_at = 0.0, None, None, "", time.monotonic()
    # the scale as it is in the kitchen: nothing held or frozen
    runs = guide is not None and guide.phase == "runs"
    recorder = Recorder(session.parent) if runs else None
    while True:
        try:
            state, rounds = scale.poll()
            if rounds and (last is None or rounds[-1].n != last.n):
                last, seen_at = rounds[-1], time.monotonic()
            if not runs and time.monotonic() > next_hold and state.mode not in ("off",):
                scale.ask(HOLD, (1, 0, 0, 0))
                next_hold = time.monotonic() + 60
            quiet = time.monotonic() - seen_at > 4
            problem = "The scale does not measure: switch it on with its button" if quiet or state.mode == "off" else ""
            if guide:
                power = guide.step is not None and guide.step.grams is None
                if recorder and (guide.readings or guide.gone) and state.mode != "off":
                    # from switching on to the next switching off
                    recorder.add(
                        (len(guide.readings) - (not power)) // 6 + 1, rounds)
                reading = guide.power(state) if power else guide.feed(rounds)
                if reading:
                    reading.shown = state.grams
                    append(session, "reading", reading=reading.__dict__)
                    if isinstance(screen, Screen):
                        curses.beep()
        except OSError as e:
            problem, next_hold = f"No connection to the scale: {e}", 0.0
            if guide and guide.step and guide.step.grams is None:
                guide.power(None)
        mean = [statistics.fmean(c) for c in zip(
            *[r.codes for r in rounds[-4:]])] if cells and not problem else None
        screen.draw(state, last, guide, problem,
                    feet(mean, cells) if mean else None)
        key = screen.key()
        if key == "q" or (guide and guide.step is None and isinstance(screen, Plain)):
            return
        if key == "r" and guide and guide.readings:
            guide.back()
            append(session, "back")
        if until and time.monotonic() > until:
            return
        time.sleep(0.2)


def record(scale, path: Path, seconds: float) -> int:
    """Rounds as the UART's CSV (Telemetry.hpp): nanoseconds, four codes, the missed ones."""
    seen, count, end = -1, 0, time.monotonic() + seconds
    with path.open("w") as f:
        while time.monotonic() < end:
            _, rounds = scale.poll()
            for r in rounds:
                if r.n > seen:
                    missed = max(0, r.n - seen - 1) if seen >= 0 else 0
                    f.write(
                        ",".join(map(str, (r.ms * 1_000_000, *r.codes, missed))) + "\n")
                    seen, count = r.n, count + 1
            time.sleep(0.3)
    return count


def main() -> int:
    p = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument(
        "what", choices="cells platform runs check feet watch report try save record tare hold release".split())
    p.add_argument("file", nargs="?", type=Path, help="record: where to")
    p.add_argument("--build", type=Path, default=ROOT / "build")
    p.add_argument("--target", default="sanitize")
    p.add_argument("--session", type=Path, default=ROOT /
                   "calibration" / "session.jsonl")
    p.add_argument("--factors", type=float, nargs=CELLS)
    p.add_argument("--seconds", type=float,
                   default=60, help="record: how long")
    p.add_argument("--plain", action="store_true",
                   help="lines instead of the screen")
    p.add_argument("--restart", action="store_true",
                   help="cells, platform: from the first step again")
    a = p.parse_args()

    lines, best = report(a.session)
    if a.what == "report":
        print("\n".join(lines) or "nothing measured yet")
        return 0
    scale = Scale(a.build, a.target)
    if a.what in ("try", "save"):
        factors = a.factors or best
        if not factors:
            print("no factors measured yet", file=sys.stderr)
            return 1
        before = scale.poll()[0].factors
        append(a.session, a.what, before=before, factors=factors)
        ok = scale.factors(factors, a.what == "save")
        print("before", *before, "\nnow   ", *scale.poll()
              [0].factors, "" if ok else "REFUSED")
        return 0 if ok else 1
    if a.what in ("tare", "hold", "release"):
        ok = scale.ask({"tare": TARE, "hold": HOLD,
                       "release": RELEASE}[a.what])
        print("done" if ok else "refused")
        return 0 if ok else 1
    if a.what == "record":
        if not a.file:
            p.error("record needs a file")
        print(record(scale, a.file, a.seconds), "rounds")
        return 0
    guide = None
    cells = load(a.session, "cells") if a.what == "feet" else None
    if cells is not None and None in cell_factors(cells):
        print("measure the cells first: calibrate.py cells", file=sys.stderr)
        return 1
    if a.what in ("cells", "platform", "runs", "check"):
        if a.restart or a.what in ("runs", "check"):
            append(a.session, "restart", phase=a.what)
        steps = {"cells": cells_steps, "platform": platform_steps, "runs": runs_steps,
                 "check": check_steps}[a.what]()
        guide = Guide(a.what, steps, scale.poll()[
                      0].factors, load(a.session, a.what))
    if a.plain:
        run(scale, Plain(), guide, a.session, time.monotonic() + a.seconds if a.what in ("feet", "watch") else None,
            cells)
    else:
        curses.wrapper(lambda w: run(scale, Screen(w),
                       guide, a.session, cells=cells))
    if guide:
        print("\n".join(report(a.session)[0]))
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, subprocess.CalledProcessError) as error:
        sys.exit(f"calibrate: {error}")
    except KeyboardInterrupt:
        sys.exit(130)
