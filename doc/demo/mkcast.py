#!/usr/bin/env python3
# Copyright 2026 Thinkoid, LLC
"""Turn a declarative session into an animated SVG terminal recording.

The session (session.toml) names the steps: a file to scroll through a pager,
commands to type at a prompt.  The commands are *actually run* here, and their
real output is what lands in the SVG -- so the animation cannot quietly drift
away from what the code does.  A command that fails stops the build.

The SVG is a single CSS timeline of `total` seconds, looping forever.  Nothing
is a bitmap frame: text is text, motion is a transform, and the whole thing
stays a few tens of kilobytes.  See ANIMATION.md for how the pieces fit.

    ./mkcast.py session.toml -o demo.svg
"""

import argparse
import difflib
import html
import re
import subprocess
import sys
import tomllib
from pathlib import Path

# --------------------------------------------------------------------------
# palette

THEME = {
    "bg":       "#12141a",
    "chrome":   "#1b1e26",
    "border":   "#2a2f3a",
    "fg":       "#ccd1db",
    "dim":      "#6b7280",
    "comment":  "#5f6672",
    "keyword":  "#c792ea",
    "type":     "#82aaff",
    "string":   "#c3e88d",
    "number":   "#f78c6c",
    "preproc":  "#89ddff",
    "punct":    "#8b93a1",
    "path":     "#82aaff",
    "sigil":    "#c3e88d",
    "accent":   "#ffcb6b",
    "status":   "#0e1015",
}

# --------------------------------------------------------------------------
# a very small C++ tokenizer -- enough to make source readable on screen

KEYWORDS = {
    "alignas", "auto", "bool", "break", "case", "catch", "char", "class",
    "const", "constexpr", "continue", "default", "delete", "do", "double",
    "else", "enum", "explicit", "export", "extern", "false", "float", "for",
    "friend", "goto", "if", "inline", "int", "long", "mutable", "namespace",
    "new", "noexcept", "nullptr", "operator", "private", "protected",
    "public", "return", "short", "signed", "sizeof", "static", "struct",
    "switch", "template", "this", "throw", "true", "try", "typedef",
    "typename", "union", "unsigned", "using", "virtual", "void", "while",
}

TOKEN = re.compile(
    r"""(?P<comment>//[^\n]*)
      | (?P<preproc>\#[A-Za-z_]+)
      | (?P<string>"(?:[^"\\]|\\.)*"|'(?:[^'\\]|\\.)*')
      | (?P<number>\b\d+(?:\.\d+)?\b)
      | (?P<ident>[A-Za-z_]\w*)
      | (?P<space>\s+)
      | (?P<punct>.)""",
    re.X,
)


def highlight(line):
    """[(text, class)] for one line of C++; class '' means plain foreground."""
    spans, pos = [], 0

    # An #include's <...> is a path, not a pair of comparisons.
    if line.lstrip().startswith("#include"):
        cut = line.find("<")
        if cut < 0:
            cut = line.find('"')
        if cut >= 0:
            spans.append((line[:cut], "preproc"))
            spans.append((line[cut:], "string"))
            return spans

    for m in TOKEN.finditer(line):
        kind = m.lastgroup
        text = m.group()

        if kind == "ident":
            if text in KEYWORDS:
                kind = "keyword"
            elif text.endswith("_t") or text[:1].isupper():
                kind = "type"
            else:
                kind = ""
        elif kind == "space":
            kind = ""

        spans.append((text, kind))
        pos = m.end()

    return spans or [(line, "")]


# --------------------------------------------------------------------------
# svg assembly


class Cast:
    """Accumulates SVG fragments, <defs>, and CSS against one looping clock."""

    def __init__(self, cfg):
        self.cols = cfg.get("cols", 88)
        self.rows = cfg.get("rows", 26)
        self.fs = cfg.get("font_size", 15)

        self.cw = self.fs * 0.6                  # monospace advance
        self.lh = round(self.fs * 1.42, 2)

        self.pad = round(self.fs * 1.1, 2)
        self.bar = round(self.fs * 2.0, 2)       # title bar height

        self.screen_w = round(self.cols * self.cw + 2 * self.pad, 2)
        self.screen_h = round(self.rows * self.lh + 2 * self.pad, 2)

        self.width = self.screen_w
        self.height = round(self.screen_h + self.bar, 2)

        # Set from the session's step durations before anything is rendered.
        self.total = 1.0

        # --still bakes one instant instead of a timeline, so the result can be
        # checked with a plain SVG rasterizer -- no browser in the loop.
        self.still = None

        # Where the editor's viewport was left.  It carries across steps: a
        # file reopened at the top would read as a different file.
        self.scroll_row = 0

        self.css = []
        self.defs = []
        self.body = []
        self.seq = 0

    # -- ids and time ------------------------------------------------------

    def uid(self, prefix):
        self.seq += 1
        return f"{prefix}{self.seq}"

    @property
    def dur(self):
        # Spelled out at every use rather than held in a custom property: one
        # unresolved var() would silently leave every element at opacity 0,
        # which is the whole animation gone rather than one glitch.
        return f"{self.total:.3f}s"

    def pct(self, t):
        return max(0.0, min(100.0, 100.0 * t / self.total))

    def progress(self, t0, t1):
        """How far a [t0, t1) animation has run at --still time, else None."""
        if self.still is None:
            return None
        return max(0.0, min(1.0, (self.still - t0) / max(t1 - t0, 1e-9)))

    # -- geometry ----------------------------------------------------------

    def x_of(self, col):
        return round(self.pad + col * self.cw, 2)

    def y_of(self, row):
        """Baseline of a row, measured from the top of the screen area."""
        return round(self.bar + self.pad + (row + 0.78) * self.lh, 2)

    # -- primitives --------------------------------------------------------

    def text(self, col, row, s, cls=""):
        if not s:
            return ""
        w = round(len(s) * self.cw, 2)
        c = f' class="{cls}"' if cls else ""
        return (
            f'<text{c} x="{self.x_of(col)}" y="{self.y_of(row)}" '
            f'textLength="{w}" lengthAdjust="spacing" '
            f'xml:space="preserve">{html.escape(s)}</text>'
        )

    def spans(self, col, row, spans):
        out, c = [], col
        for s, cls in spans:
            out.append(self.text(c, row, s, cls))
            c += len(s)
        return "".join(out)

    # -- animation helpers -------------------------------------------------

    def visible_between(self, t0, t1):
        """Class that shows an element only during [t0, t1)."""
        cid = self.uid("v")

        if self.still is not None:
            self.css.append(f".{cid}{{opacity:{int(t0 <= self.still < t1)}}}")
            return cid

        # The un-animated opacity is the state this element ends the loop in,
        # so a renderer that ignores CSS animations still shows the finished
        # session rather than an empty window.
        rest = int(t1 >= self.total)

        a, b = self.pct(t0), self.pct(t1)
        self.css.append(
            f".{cid}{{opacity:{rest};animation:{cid} {self.dur} step-end infinite}}"
        )
        self.css.append(
            f"@keyframes {cid}{{0%{{opacity:0}}"
            f"{a:.3f}%{{opacity:1}}{b:.3f}%{{opacity:0}}}}"
        )
        return cid

    def timeline_y(self, breaks, smooth=False):
        """Animate translateY through [(time, y)]; returns (class, transform).

        The static transform is the value the loop *ends* on, so a renderer
        that ignores CSS animation shows the finished state rather than the
        starting one -- the same bargain visible_between() makes.
        """
        attr = f' transform="translate(0,{round(breaks[-1][1], 2)})"'

        if self.still is not None:
            y = breaks[0][1]
            for i, (t, v) in enumerate(breaks):
                if t <= self.still:
                    y = v
                    continue
                if smooth and i:
                    ta, ya = breaks[i - 1]
                    y = ya + (v - ya) * (self.still - ta) / max(t - ta, 1e-9)
                break
            return "", f' transform="translate(0,{round(y, 2)})"'

        aid = self.uid("k")

        # The first break holds from the start of the loop: the element is not
        # on screen before its step, and an undefined initial value would let
        # the renderer interpolate from nowhere.
        frames = "".join(
            f"{(0.0 if i == 0 else self.pct(t)):.3f}%"
            f"{{transform:translateY({round(y, 2)}px)}}"
            for i, (t, y) in enumerate(breaks)
        )

        self.css.append(
            f".{aid}{{animation:{aid} {self.dur} "
            f"{'ease-in-out' if smooth else 'step-end'} infinite}}"
        )
        self.css.append(f"@keyframes {aid}{{{frames}}}")

        return aid, attr

    def caret(self, row, nchars, t0, t1):
        """A block cursor stepping across nchars of a line between t0 and t1."""
        cid = self.uid("k")
        vis = self.visible_between(t0, t1)

        y = round(self.y_of(row) - self.lh * 0.78, 2)
        rect = (
            f'<rect class="cur" x="{self.x_of(0)}" y="{y}" '
            f'width="{round(self.cw, 2)}" height="{round(self.lh * 0.92, 2)}"/>'
        )

        p = self.progress(t0, t1)
        if p is not None:
            dx = round(int(nchars * p) * self.cw, 2)
            return f'<g class="{vis}" transform="translate({dx},0)">{rect}</g>'

        dx = round(nchars * self.cw, 2)
        a, b = self.pct(t0), self.pct(t1)

        self.css.append(
            f".{cid}{{animation:{cid} {self.dur} steps({max(nchars, 1)}) infinite}}"
        )
        self.css.append(
            f"@keyframes {cid}{{0%,{a:.3f}%{{transform:translateX(0)}}"
            f"{b:.3f}%,100%{{transform:translateX({dx}px)}}}}"
        )
        return f'<g class="{cid}"><g class="{vis}">{rect}</g></g>'

    def typing_clip(self, col, row, nchars, t0, t1):
        """clipPath id revealing nchars left-to-right between t0 and t1."""
        cid = self.uid("clip")
        aid = self.uid("k")

        w = round(nchars * self.cw, 2)
        x = self.x_of(col)
        y = round(self.y_of(row) - self.lh, 2)
        h = round(self.lh * 1.4, 2)

        p = self.progress(t0, t1)
        if p is not None:
            typed = round(int(nchars * p) * self.cw, 2)
            self.defs.append(
                f'<clipPath id="{cid}">'
                f'<rect x="{x}" y="{y}" width="{typed}" height="{h}"/></clipPath>'
            )
            return cid

        self.defs.append(
            f'<clipPath id="{cid}">'
            f'<rect class="{aid}" x="{x}" y="{y}" '
            f'width="{w}" height="{h}"/></clipPath>'
        )

        a, b = self.pct(t0), self.pct(t1)
        self.css.append(
            f".{aid}{{animation:{aid} {self.dur} steps({max(nchars, 1)}) infinite}}"
        )
        self.css.append(
            f"@keyframes {aid}{{0%,{a:.3f}%{{transform:translateX({-w}px)}}"
            f"{b:.3f}%,100%{{transform:translateX(0)}}}}"
        )
        return cid

# --------------------------------------------------------------------------
# steps


ANSI = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]|\r")


# Rows kept between the cursor and the bottom of the screen while typing, so
# the line being written is never the last one visible.
FOLLOW = 2

_PLANS = {}


def edit_plan(step, cfg, root):
    """Where the cursor goes, what it types and when -- derived from the diff.

    Hunks are typed top-down by default, which is both the reading order and
    the order the code needs: a declaration is typed before the line that uses
    it.  Position is no argument either way -- every row here is a row in the
    *finished* file, and what has not been typed yet is subtracted -- so the
    order is free to be the one that reads best.
    """
    cps = float(step.get("typing_cps", cfg.get("typing_cps", 24)))
    lead = float(step.get("lead", 0.8))
    gap = float(step.get("gap", 0.5))
    kill = float(step.get("kill", 0.25))
    hold = float(step.get("hold", 1.2))
    down = step.get("order", "top-down") != "bottom-up"

    key = (step.get("from", ""), step["to"], cps, lead, gap, kill, hold, down)
    if key in _PLANS:
        return _PLANS[key]

    def read(rel):
        return (root / rel).read_text().rstrip("\n").split("\n")

    lines = read(step["to"])
    was = read(step["from"]) if step.get("from") else []

    sm = difflib.SequenceMatcher(None, was, lines, autojunk=False)
    hunks = [
        {"pos": j1, "ins": lines[j1:j2], "dels": was[i1:i2]}
        for tag, i1, i2, j1, j2 in sm.get_opcodes()
        if tag != "equal"
    ]

    deltas = [len(h["ins"]) - len(h["dels"]) for h in hunks]

    order = sorted(range(len(hunks)), key=lambda k: hunks[k]["pos"], reverse=not down)
    rank = {k: nth for nth, k in enumerate(order)}

    t = 0.0
    for nth, k in enumerate(order):
        h = hunks[k]

        h["move"] = (t, t + (lead if nth == 0 else gap))
        t = h["move"][1]

        h["kill_at"] = t
        if h["dels"]:
            t += kill

        h["lines_at"] = []
        for line in h["ins"]:
            # A blank line is still a keystroke; charge it a few characters so
            # the newline is felt rather than skipped.
            dt = max(len(line), 6) / cps
            h["lines_at"].append((t, t + dt))
            t += dt

        # Whatever above this hunk is still untyped when the cursor arrives:
        # the file is shorter by that much, and the hunk sits that much higher
        # than its row in the finished file.
        h["above"] = sum(deltas[m] for m in range(k) if rank[m] > nth)

    plan = {"lines": lines, "hunks": hunks, "deltas": deltas,
            "order": order, "duration": t + hold}
    _PLANS[key] = plan
    return plan


def step_duration(step, cfg, root):
    """How long a step occupies the timeline.

    Every duration is arithmetic on the session file and the sources it names
    -- no step's length depends on what a command *printed* -- so the whole
    timeline is known before anything is rendered or run.  The render
    functions take their duration from here rather than recomputing it.
    """
    kind = step.get("kind", "command")

    if kind == "edit":
        return edit_plan(step, cfg, root)["duration"]

    if kind == "pager":
        return (float(step.get("lead", 0.6))
                + float(step.get("scroll_seconds", 7.0))
                + float(step.get("hold", 1.0)))

    if kind == "command":
        cps = float(step.get("typing_cps", cfg.get("typing_cps", 24)))
        return (len(step["cmd"]) / cps
                + float(step.get("settle", 0.35))
                + float(step.get("output_seconds", 0.0))
                + float(step.get("hold", 1.0)))

    if kind == "pause":
        return float(step.get("seconds", 1.0))

    sys.exit(f"mkcast: unknown step kind {kind!r}")


def run_command(run, cwd, expect):
    proc = subprocess.run(
        run, cwd=cwd, shell=True, text=True,
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
    )

    if expect is not None and proc.returncode != expect:
        sys.exit(
            f"mkcast: `{run}` exited {proc.returncode}, expected {expect}\n"
            f"--- output ---\n{proc.stdout}"
        )

    return [ANSI.sub("", l).rstrip() for l in proc.stdout.splitlines()]


def render_pager(cast, step, root, t0):
    """A file scrolling through a less-like viewport, then quitting."""
    path = root / step["file"]
    lines = path.read_text().rstrip("\n").split("\n")

    scroll = float(step.get("scroll_seconds", 7.0))
    lead = float(step.get("lead", 0.6))

    duration = step_duration(step, {}, root)
    view_rows = cast.rows - 1                    # last row is the status line
    over = max(0, len(lines) - view_rows)

    gid = cast.uid("pager")
    parts = []

    for i, line in enumerate(lines):
        parts.append(cast.spans(0, i, highlight(line.replace("\t", "    "))))

    inner = "".join(parts)

    # The scroll itself: the whole document slides up under a fixed viewport.
    if over:
        aid = cast.uid("k")
        dy = round(over * cast.lh, 2)

        p = cast.progress(t0 + lead, t0 + lead + scroll)
        if p is not None:
            inner = f'<g transform="translate(0,{round(-dy * p, 2)})">{inner}</g>'
        else:
            a = cast.pct(t0 + lead)
            b = cast.pct(t0 + lead + scroll)
            cast.css.append(
                f".{aid}{{animation:{aid} {cast.dur} ease-in-out infinite}}"
            )
            cast.css.append(
                f"@keyframes {aid}{{0%,{a:.3f}%{{transform:translateY(0)}}"
                f"{b:.3f}%,100%{{transform:translateY({-dy}px)}}}}"
            )
            inner = f'<g class="{aid}">{inner}</g>'

    cast.body.append(
        viewport(cast, inner, step.get("status", str(step["file"])), t0,
                 t0 + duration, gid)
    )

    return duration


def viewport(cast, inner, status, t0, t1, gid):
    """Text clipped to the screen area, with a status line under it.

    Shared by the pager and the editor: both are a document seen through a
    window, and the window has to be the same one or the two would disagree
    about where the last row is.
    """
    sy = round(cast.y_of(cast.rows - 1) - cast.lh * 0.78, 2)
    bar = (
        f'<rect x="0" y="{sy}" width="{cast.width}" '
        f'height="{cast.lh}" fill="{THEME["fg"]}"/>'
        + cast.text(0, cast.rows - 1, status, "st")
    )

    vis = cast.visible_between(t0, t1)
    clip = cast.uid("clip")
    cast.defs.append(
        f'<clipPath id="{clip}"><rect x="0" y="{cast.bar}" '
        f'width="{cast.width}" '
        f'height="{round((cast.rows - 1) * cast.lh + cast.pad, 2)}"/>'
        f"</clipPath>"
    )

    return (
        f'<g class="{vis}" id="{gid}">'
        f'<g clip-path="url(#{clip})">{inner}</g>{bar}</g>'
    )


def render_edit(cast, step, root, t0, cfg):
    """A sitting at the editor: the file as it was, typed into what it becomes.

    Three things move at once and each has its own transform: the viewport
    scrolls to the hunk being worked on, a typing clip uncovers the line under
    the cursor, and every line below an insertion slides down as each new one
    lands.
    """
    plan = edit_plan(step, cfg, root)

    lines, hunks, deltas = plan["lines"], plan["hunks"], plan["deltas"]
    duration = plan["duration"]

    view_rows = cast.rows - 1
    n = len(hunks)

    # -- the viewport, one stop per hunk, in the order they are typed
    order = plan["order"]

    tops = {}
    for k, h in enumerate(hunks):
        room = max(0, len(lines) - h["above"] - view_rows)
        tops[k] = max(0, min(room, h["pos"] - h["above"] - view_rows // 3))

    top = cast.scroll_row
    scroll = [(t0, -top * cast.lh)]

    for k in order:
        h = hunks[k]
        m0, m1 = h["move"]

        scroll.append((t0 + m0, -top * cast.lh))
        top = tops[k]
        scroll.append((t0 + m1, -top * cast.lh))

        # Then follow the cursor down.  A hunk taller than the window -- the
        # kind() visitor is eighteen lines into a twenty-one row screen --
        # otherwise types its tail under the status bar and off the screen.
        for q, (ta, tb) in enumerate(h["lines_at"]):
            want = max(top, h["pos"] + q - h["above"] - view_rows + 1 + FOLLOW)
            if want != top:
                scroll.append((t0 + ta, -top * cast.lh))
                top = want
                scroll.append((t0 + tb, -top * cast.lh))

    cast.scroll_row = top

    scls, sattr = cast.timeline_y(scroll, smooth=True)

    # -- the lines, grouped by which hunks lie above them
    #
    # Every line in a group shares the same set of insertions above it, so it
    # shares the same displacement over time -- one transform for the run
    # rather than one per line.
    groups = []
    for g in range(n + 1):
        lo = 0 if g == 0 else hunks[g - 1]["pos"] + len(hunks[g - 1]["ins"])
        hi = len(lines) if g == n else hunks[g]["pos"] + len(hunks[g]["ins"])

        parts = []
        for j in range(lo, hunks[g]["pos"] if g < n else hi):
            parts.append(cast.spans(0, j, highlight(lines[j].replace("\t", "    "))))

        if g < n:
            h = hunks[g]

            # What is being replaced sits where the new text will go, and
            # leaves at the moment the cursor reaches it.
            for q, line in enumerate(h["dels"]):
                gone = cast.visible_between(t0, t0 + h["kill_at"])
                parts.append(
                    f'<g class="{gone}">'
                    f'{cast.spans(0, h["pos"] + q, highlight(line))}</g>'
                )

            for q, (line, (ta, tb)) in enumerate(zip(h["ins"], h["lines_at"])):
                row = h["pos"] + q
                shown = cast.visible_between(t0 + ta, t0 + duration)
                clip = cast.typing_clip(0, row, len(line), t0 + ta, t0 + tb)
                parts.append(
                    f'<g class="{shown}">'
                    f'<g clip-path="url(#{clip})">'
                    f"{cast.spans(0, row, highlight(line))}</g>"
                    f'{cast.caret(row, len(line), t0 + ta, t0 + tb)}</g>'
                )

        # The displacement: everything above still to be typed, minus what has
        # been deleted and not yet replaced.
        y = sum(deltas[:g])
        breaks = [(t0, -y * cast.lh)]

        events = []
        for m in range(g):
            if hunks[m]["dels"]:
                events.append((hunks[m]["kill_at"], len(hunks[m]["dels"])))

            # The room opens when the line is *started*, not finished -- the
            # newline comes before the text.  Charging it at the end leaves
            # the line under the cursor sharing a row with the one below it.
            events += [(ta, -1) for ta, _ in hunks[m]["lines_at"]]

        for when, d in sorted(events):
            y += d
            breaks.append((t0 + when, -y * cast.lh))

        gcls, gattr = cast.timeline_y(breaks)
        groups.append(f'<g class="{gcls}"{gattr}>{"".join(parts)}</g>')

    inner = f'<g class="{scls}"{sattr}>{"".join(groups)}</g>'

    cast.body.append(
        viewport(cast, inner, step.get("status", str(step["to"])), t0,
                 t0 + duration, cast.uid("edit"))
    )

    return duration


def render_command(cast, step, root, t0, row, cfg, until):
    """Type a command at the prompt, then show what it really printed.

    Everything typed and printed stays on screen until `until` -- a terminal
    keeps its scrollback, and a line that vanished when its step ended would
    read as a cut rather than a session.
    """
    shown = step["cmd"]
    run = step.get("run", shown)

    cps = float(step.get("typing_cps", cfg.get("typing_cps", 24)))
    settle = float(step.get("settle", 0.35))
    out_secs = float(step.get("output_seconds", 0.0))

    out = run_command(run, root, step.get("expect_status", 0))
    if "max_output_lines" in step:
        keep = int(step["max_output_lines"])
        if len(out) > keep:
            dropped = len(out) - keep
            out = out[:keep] + [f"... {dropped} more line(s)"]

    type_secs = len(shown) / cps
    duration = step_duration(step, cfg, root)

    prompt = cfg.get("prompt", "$ ")
    cwd_label = cfg.get("cwd_label", "")

    pieces = []

    # The prompt appears whole; the command arrives a character at a time.
    col = 0
    if cwd_label:
        pieces.append(cast.text(col, row, cwd_label, "path"))
        col += len(cwd_label)

    pieces.append(cast.text(col, row, prompt, "sigil"))
    col += len(prompt)

    clip = cast.typing_clip(col, row, len(shown), t0, t0 + type_secs)
    pieces.append(
        f'<g clip-path="url(#{clip})">{cast.text(col, row, shown)}</g>'
    )

    # A block cursor riding the end of what has been typed so far.
    cur = cast.uid("k")
    cw, lh = cast.cw, cast.lh
    dx = round(len(shown) * cw, 2)
    cy = round(cast.y_of(row) - lh * 0.78, 2)

    rect = (
        f'<rect class="cur" x="{cast.x_of(col)}" y="{cy}" '
        f'width="{round(cw, 2)}" height="{round(lh * 0.92, 2)}"/>'
    )

    # The cursor belongs to the line being typed, so it retires with the step
    # even though the text it left behind stays.
    cursor_vis = cast.visible_between(t0, t0 + type_secs + settle)

    p = cast.progress(t0, t0 + type_secs)
    if p is not None:
        pieces.append(
            f'<g class="{cursor_vis}" '
            f'transform="translate({round(int(len(shown) * p) * cw, 2)},0)">'
            f"{rect}</g>"
        )
    else:
        a, b = cast.pct(t0), cast.pct(t0 + type_secs)
        cast.css.append(
            f".{cur}{{animation:{cur} {cast.dur} "
            f"steps({max(len(shown), 1)}) infinite}}"
        )
        cast.css.append(
            f"@keyframes {cur}{{0%,{a:.3f}%{{transform:translateX(0)}}"
            f"{b:.3f}%,100%{{transform:translateX({dx}px)}}}}"
        )
        pieces.append(f'<g class="{cur}"><g class="{cursor_vis}">{rect}</g></g>')

    cmd_vis = cast.visible_between(t0, until)
    cast.body.append(f'<g class="{cmd_vis}">{"".join(pieces)}</g>')

    # The output: revealed as a block, or wiped in line by line when the real
    # command takes long enough that instant output would read as a cheat.
    rows_used = 1
    if out:
        top = row + 1
        t_out = t0 + type_secs + settle
        step_secs = out_secs / len(out) if out_secs > 0 else 0.0

        # One visibility group per line rather than a clip wiping down the
        # block: a clip edge cuts descenders on whichever line it lands on.
        for i, line in enumerate(out):
            vis = cast.visible_between(t_out + i * step_secs, until)
            cast.body.append(
                f'<g class="{vis}">'
                f'{cast.text(0, top + i, line[: cast.cols], "out")}</g>'
            )

        rows_used += len(out)

    return duration, rows_used


# --------------------------------------------------------------------------


def build(session_path, out_path, still=None):
    session = tomllib.loads(Path(session_path).read_text())
    root = Path(session_path).parent

    cfg = session.get("terminal", {})
    root = (root / cfg.get("root", ".")).resolve()

    cast = Cast(cfg)
    cast.still = still

    steps = session.get("step", [])

    starts, t = [], 0.0
    for step in steps:
        starts.append(t)
        t += step_duration(step, cfg, root)

    # Every percentage in the CSS resolves against this, so it has to be known
    # before a single element is emitted -- which it is, since no duration
    # depends on what a command printed.
    cast.total = t + float(cfg.get("loop_pause", 2.0))

    # A pager or an editor repaints the whole screen.  What a command leaves
    # behind is scrollback and must survive its own step, but only until the
    # next one wipes it -- otherwise a five-stage session stacks every screen
    # it ever drew on top of the last.
    clears, nxt = [None] * len(steps), None
    for i in range(len(steps) - 1, -1, -1):
        clears[i] = nxt
        if steps[i].get("kind", "command") in ("pager", "edit"):
            nxt = starts[i]

    row = 0
    for i, step in enumerate(steps):
        kind = step.get("kind", "command")

        if kind == "pager":
            render_pager(cast, step, root, starts[i])
            row = 0
        elif kind == "edit":
            render_edit(cast, step, root, starts[i], cfg)
            row = 0
        elif kind == "command":
            _, used = render_command(
                cast, step, root, starts[i], row, cfg,
                cast.total if clears[i] is None else clears[i],
            )
            row += used
        elif kind != "pause":
            sys.exit(f"mkcast: unknown step kind {kind!r}")

    write_svg(cast, cfg, out_path)
    return cast


def write_svg(cast, cfg, out_path):
    t = cast.total
    fonts = ('ui-monospace,"DejaVu Sans Mono","Liberation Mono",'
             'Menlo,Consolas,monospace')

    css = [
        f"text{{font-family:{fonts};font-size:{cast.fs}px;"
        f"fill:{THEME['fg']};dominant-baseline:auto}}",
        f".comment{{fill:{THEME['comment']};font-style:italic}}",
        f".keyword{{fill:{THEME['keyword']}}}",
        f".type{{fill:{THEME['type']}}}",
        f".string{{fill:{THEME['string']}}}",
        f".number{{fill:{THEME['number']}}}",
        f".preproc{{fill:{THEME['preproc']}}}",
        f".punct{{fill:{THEME['punct']}}}",
        f".path{{fill:{THEME['path']}}}",
        f".sigil{{fill:{THEME['sigil']}}}",
        f".out{{fill:{THEME['fg']}}}",
        f".st{{fill:{THEME['status']}}}",
        f".title{{fill:{THEME['dim']};font-size:{round(cast.fs * 0.85, 1)}px}}",
        f".cur{{fill:{THEME['accent']}}}",
        *([] if cast.still is not None else [
            ".cur{animation:blink 1.05s step-end infinite}",
            "@keyframes blink{0%,55%{opacity:1}55.01%,100%{opacity:0}}",
        ]),
        *cast.css,
    ]

    title = cfg.get("title", "")
    r = round(cast.fs * 0.55, 2)
    dots = "".join(
        f'<circle cx="{round(cast.pad + i * r * 3.1, 2)}" '
        f'cy="{round(cast.bar / 2, 2)}" r="{r}" fill="{c}"/>'
        for i, c in enumerate(("#ff5f57", "#febc2e", "#28c840"))
    )

    svg = f"""<svg xmlns="http://www.w3.org/2000/svg" \
viewBox="0 0 {cast.width} {cast.height}" width="{cast.width}" \
height="{cast.height}" role="img" aria-label="{html.escape(title)}">
<title>{html.escape(title)}</title>
<style>{"".join(css)}</style>
<defs>{"".join(cast.defs)}</defs>
<rect x="0.5" y="0.5" width="{cast.width - 1}" height="{cast.height - 1}" \
rx="8" fill="{THEME['bg']}" stroke="{THEME['border']}"/>
<path d="M0.5 8.5a8 8 0 0 1 8-8h{cast.width - 17}a8 8 0 0 1 8 8v\
{round(cast.bar - 8.5, 2)}h{-(cast.width - 1)}z" fill="{THEME['chrome']}"/>
{dots}
<text class="title" x="{round(cast.width / 2, 2)}" \
y="{round(cast.bar / 2 + cast.fs * 0.32, 2)}" text-anchor="middle">\
{html.escape(title)}</text>
{"".join(cast.body)}
</svg>
"""

    Path(out_path).write_text(svg)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("session", help="session.toml")
    ap.add_argument("-o", "--output", default="demo.svg")
    ap.add_argument(
        "--still", type=float, metavar="SECONDS",
        help="bake the single frame at SECONDS instead of the animation, "
             "so a plain rasterizer can show what the timeline will look like",
    )
    args = ap.parse_args()

    cast = build(args.session, args.output, args.still)

    size = Path(args.output).stat().st_size
    when = f"still at {args.still:.2f}s of" if args.still is not None else ""
    print(
        f"{args.output}: {when} {cast.total:.1f}s loop, "
        f"{cast.cols}x{cast.rows}, {size / 1024:.1f} KiB"
    )


if __name__ == "__main__":
    main()
