# The README animation

`demo.svg` is a terminal session that plays in the README. It is not a video
and not a recording: it is one SVG file containing text, a stylesheet, and a
single looping CSS timeline. No JavaScript — GitHub serves the file through an
`<img>`, where scripts never run and only CSS animation does.

```
session.toml   what happens, in order
mkcast.py      runs the commands, lays out the screen, emits the timeline
demo.svg       generated, committed
sample.pdf     the document the demo parses
```

`sample.pdf` is `pdf20_Simple_PDF_2.0_file.pdf` from the PDF Association's
[pdf20examples](https://github.com/pdf-association/pdf20examples), CC-BY-4.0.

Regenerate after changing the example or the script:

```sh
cd doc/demo && ./mkcast.py session.toml -o demo.svg
```

## Why SVG and not a GIF

Text stays text. It is crisp at any zoom, it costs ~70 KiB instead of a couple
of megabytes for a scroll-heavy session, and a diff of the generated file is
readable. The cost is that nothing is a photograph of a real terminal — the
screen is composed, not captured. What is *not* composed is the output: see
below.

## The output is real

`mkcast.py` executes each command and embeds what it actually printed. A
command that exits non-zero stops generation. So the animation cannot quietly
drift away from the code: if `objects.cc` stops listing nine objects, the
next regeneration says so instead of replaying a stale success.

A step may separate what is *shown* from what is *run*:

```toml
cmd = "ninja -C build examples/ypdf-objects"
run = "touch examples/objects.cc && ninja -C build examples/ypdf-objects"
```

The `touch` forces the compile the viewer came to see; without it ninja says
"no work to do". This is the one place the file permits a difference between
the two, and it is deliberately visible in the session rather than hidden in
the generator.

## How the motion works

Everything shares one clock: a loop of `total` seconds, where `total` is the
sum of every step. A first pass measures the steps; a second emits the CSS,
so every keyframe percentage is resolved against the final duration.

Three mechanisms cover the whole session:

**Appearing and disappearing.** A line that should be on screen during
`[t0, t1)` gets a two-stop `@keyframes` at those percentages, run with
`step-end` so the switch is instant rather than a fade. Terminal lines do not
fade in.

**Typing.** The command is drawn in full and then clipped. The clip rectangle
starts one line-width to the left and translates back to zero in `steps(n)`,
n being the character count — so characters arrive one cell at a time. The
block cursor rides the same step count on its own transform, and retires when
the step ends so two cursors never share a screen.

**Scrolling.** The pager draws the whole file as one group under a clipped
viewport and slides it up by `lines × line-height`, eased. This is why the
scroll is cheap: one transform, not a frame per line.

## Columns that cannot drift

Every span is placed at `column × cell-width` and carries `textLength` with
`lengthAdjust="spacing"`. The renderer is therefore *told* how wide each run
must be instead of being trusted to have the font we assumed. A viewer whose
monospace advance is not 0.6em (Consolas is 0.55) gets slightly different
letter spacing, but the columns still land exactly where the layout put them —
which is what keeps indented C++ and the `less` status bar aligned.

## When animation is unavailable

Each element's un-animated opacity is the state it holds at the *end* of the
loop, not the beginning. A renderer that ignores CSS animation — librsvg, a
PDF export, a thumbnailer — shows the finished session with its results on
screen, rather than the blank window an `opacity: 0` default would give.

## Checking a change without a browser

`--still` bakes a single instant as a plain, animation-free SVG, which any
rasterizer can draw:

```sh
./mkcast.py session.toml --still 6.0 -o /tmp/f.svg && rsvg-convert -o /tmp/f.png /tmp/f.svg
```

The timeline math is shared with the animated path, so a still is a faithful
preview of that moment.

## Upkeep

This is a bespoke generator: about 570 lines, no dependencies beyond Python's
standard library, and nobody else's to fix. It covers exactly what this demo
needs — a pager, a prompt, captured output — and will need extending for
anything it has not seen. The syntax highlighter in particular is a rough
tokenizer, not a parser; it colors this file correctly and makes no broader
promise.
