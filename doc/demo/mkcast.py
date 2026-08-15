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


def step_duration(step, cfg):
    """How long a step occupies the timeline.

    Every duration is arithmetic on the session file -- no step's length
    depends on what a command printed -- so the whole timeline is known before
    anything is rendered or run.  The render functions take their duration
    from here rather than recomputing it.
    """
    kind = step.get("kind", "command")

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

    duration = step_duration(step, {})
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

    # A less status bar, reverse-video as the real thing draws it.
    status = step.get("status", str(step["file"]))
    sy = round(cast.y_of(cast.rows - 1) - cast.lh * 0.78, 2)
    bar = (
        f'<rect x="0" y="{sy}" width="{cast.width}" '
        f'height="{cast.lh}" fill="{THEME["fg"]}"/>'
        + cast.text(0, cast.rows - 1, status, "st")
    )

    vis = cast.visible_between(t0, t0 + duration)
    clip = cast.uid("clip")
    cast.defs.append(
        f'<clipPath id="{clip}"><rect x="0" y="{cast.bar}" '
        f'width="{cast.width}" height="{round(view_rows * cast.lh + cast.pad, 2)}"/>'
        f"</clipPath>"
    )

    cast.body.append(
        f'<g class="{vis}" id="{gid}">'
        f'<g clip-path="url(#{clip})">{inner}</g>{bar}</g>'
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
    duration = step_duration(step, cfg)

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
        t += step_duration(step, cfg)

    # Every percentage in the CSS resolves against this, so it has to be known
    # before a single element is emitted -- which it is, since no duration
    # depends on what a command printed.
    cast.total = t + float(cfg.get("loop_pause", 2.0))

    # A pager repaints the whole screen.  What a command leaves behind is
    # scrollback and must survive its own step, but only until the next pager
    # wipes it -- otherwise a five-stage session stacks every screen it ever
    # drew on top of the last.
    clears, nxt = [None] * len(steps), None
    for i in range(len(steps) - 1, -1, -1):
        clears[i] = nxt
        if steps[i].get("kind", "command") == "pager":
            nxt = starts[i]

    row = 0
    for i, step in enumerate(steps):
        kind = step.get("kind", "command")

        if kind == "pager":
            render_pager(cast, step, root, starts[i])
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
