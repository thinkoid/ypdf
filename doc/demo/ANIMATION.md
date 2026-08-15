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

## The stages

`steps/` holds the example at five points in its construction — link, load,
enumerate, name the kinds, finish — each a whole file rather than a patch,
because the steps are not additive: adding the kind column *rewrites* a
`printf` instead of appending to it.

```
01-link.cc        include the header, empty main: does it link at all
02-load.cc        map the file, model::load, count what came back
03-enumerate.cc   walk the xrefs, print number, generation and /Type
04-kind.cc        a visitor over the variant, and a kind column
05-objects.cc     stream sizes, the tally -- and it is now the example
```

`check.sh` compiles each of them the way a stranger would, against an
installed ypdf through `pkg-config`, outside the build tree:

```sh
doc/demo/steps/check.sh
```

It stages the install in a temporary directory, so it needs no root. Its last
act is `cmp 05-objects.cc examples/objects.cc` — the stages cannot drift away
from the example without that failing.

Watch the counts while it runs: stage 2 reports **10 xrefs** and stage 3 lists
**9 objects**. Nothing is wrong. Object 0 is the free entry at the head of
every cross-reference table, and it is `if (iobj.body.empty()) continue;` that
drops it.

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

`workflow.toml` leans on the same split harder, and for a reason worth
stating: the command it *shows* is the one a stranger would type,

```toml
cmd = "c++ -std=c++20 objects.cc $(pkg-config --cflags --libs ypdf) -o objects"
run = "doc/demo/steps/stage-cc.sh 03-enumerate.cc"
```

and the wrapper it *runs* stages an install of ypdf and points `pkg-config`
at it, because ypdf is not installed on the machine generating this. The
compiler line inside the wrapper is the line on screen. `check.sh` is what
keeps that claim honest — it compiles the same sources the same way against a
pristine install and would fail if the shown command had gone stale.

## Two animations

```
workflow.svg   the README's: one scratch file grown in five sittings
demo.svg       the finished example, paged through, compiled, run
```

`workflow.svg` is what the README shows. It grows one scratch file through the
five `steps/` sources — typing each difference in place, compiling, running —
so the listing on screen gains a column at a time. It runs about a minute and
a half, which is long for a README image and worth it: it answers *how do I
write this*, where the shorter one only answered *what does it print*.

`demo.svg` is no longer on the page. It stays because it is the regression
test for this generator — `session.toml` is the only session using the pager,
and it has to regenerate byte for byte across any change here.

Regenerate it the same way:

```sh
cd doc/demo && ./mkcast.py workflow.toml -o workflow.svg
```

## How the motion works

Everything shares one clock: a loop of `total` seconds, where `total` is the
sum of every step. No step's length depends on what a command printed, so
`step_duration()` resolves the whole timeline arithmetically before anything
is rendered — and every keyframe percentage lands against the final duration
on the only pass there is.

Four mechanisms cover the whole session:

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

**Editing.** An `edit` step names two of the `steps/` sources and diffs them;
what the cursor types is the difference. See below — it is the one mechanism
with a real idea in it.

## How an edit knows where to put things

Every row an `edit` step draws is a row in the **finished** file, and what has
not been typed yet is *subtracted* from it. That one decision is what keeps
the rest simple.

Lines are grouped by how many hunks lie above them, because every line in such
a group is displaced by the same amount at every instant — so a run of forty
untouched lines is one `<g>` with one transform, not forty. The displacement
starts at the total the hunks above will insert and steps down to zero as they
are typed. Room opens when a line is *started*, not finished: the newline
comes before the text, and charging it at the end leaves the line under the
cursor sharing a row with the one below it.

Because positions are expressed in the finished file, the order hunks are
typed in is free. It defaults to top-down, which is both the reading order and
the order the code wants — a declaration typed before its use, a signature
before the body that needs its arguments. `order = "bottom-up"` is there and
gets it wrong on this material: it types a body that uses `argc` into a `main`
that does not have it yet.

A replaced line is drawn where its replacement will go and leaves when the
cursor reaches it, so the pause between the two reads as an editor's
kill-and-retype rather than a cut.

The viewport stops once per hunk and then **follows the cursor**, keeping two
rows between it and the status line. Without that, a hunk taller than the
window types its tail off the bottom of the screen — the `kind()` visitor is
eighteen lines into a twenty-one row terminal, and its last six alternatives
were being written where nobody could see them.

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
