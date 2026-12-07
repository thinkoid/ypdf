# yPDF

A small PDF library — recursive-descent parser, value-typed document model,
page-tree and content-stream traversal — with an optional Cairo/FreeType
renderer (`ypdf-render`) and bare-bones vim-style SDL2 viewer (`ypdf`) layered
strictly on top.

## Where it came from

ypdf began in 2020 as a minimal recursive-descent parser: small, composable
parsing functions all the way down, an AST of plain values, `boost::iostreams`
filter chains for stream decoding. Then it stalled, for the longest time, on a
missing piece — a CCITT fax codec for the stream filters — and relaunched once
[libccittfax](https://github.com/thinkoid/libccittfax) existed to fill the gap.

Since then development has gone back and forth between this project and
[xpdf](https://github.com/thinkoid/xpdf), continuously adjusted in whatever
direction appeared most natural at each step. ypdf has grown from a byte-level
parser into a document model with cross-reference tables and streams, object
streams, a linear-scan fallback for broken files, a central filter dispatcher,
page-tree and content-stream walkers, and an optional headless renderer and
interactive viewer.

## How it is built

Four layers, each usable without the one above it. `libypdf` and `ypdf.pc`
carry zero GUI or graphics dependencies; the renderer and viewer sit above the
library behind `-Dviewer=auto`.

**The parser** is recursive descent, and deliberately granular: `eol`, `skip`,
`comment`, `lit`, `name`, `numeric`, `string`, `array`, `dict`, `ref`, `obj`,
`iobj`, `stream`, `xref`, `xrefstm`, `xreftbl`, `trailer` — one header each,
one job each, composed upward. Every parser is a function template over an
iterator pair, so the same code reads a memory-mapped file or anything else
that produces characters. A failed match consumes nothing: the contract is
enforced by the API rather than by each caller remembering to guard.

**The AST** is plain values, not a class hierarchy. `obj_t` is a
`boost::variant` over null, bool, int, double, reference, string, name, array,
dictionary and stream; `dict_t` is a vector of pairs, `array_t` a vector of
objects. There is nothing to subclass and nothing to own — you inspect it with
`ast::lookup`, `ast::get_if<T>`, `ast::is<T>`, and `ast::as<T>`, or visit it.

**The model, traversal, and writing** ([`include/ypdf/model/doc.hh`](include/ypdf/model/doc.hh),
[`include/ypdf/model/crypt.hh`](include/ypdf/model/crypt.hh),
[`include/ypdf/model/pages.hh`](include/ypdf/model/pages.hh),
[`include/ypdf/model/acroform.hh`](include/ypdf/model/acroform.hh),
[`include/ypdf/content/parse.hh`](include/ypdf/content/parse.hh),
[`include/ypdf/write/writer.hh`](include/ypdf/write/writer.hh),
[`include/ypdf/write/form.hh`](include/ypdf/write/form.hh), umbrella
[`include/ypdf/ypdf.hh`](include/ypdf/ypdf.hh)) turn a pile of objects into a
document. `load()` walks the cross-reference chain — classic tables, xref
streams, hybrid files with `/XRefStm`, leading bytes before `%PDF-`, `/Prev`
traversal hardened against cycles and bad offsets — and when that chain is
unusable it falls back to sweeping the bytes for indirect objects and
synthesizing a table from what it finds. `fetch()` and `resolve()` dereference
on demand, memoized, including cached compressed object streams; `pages()`
walks the page tree propagating inheritable attributes and effective
`/CropBox`; `acroform()` inspects `/AcroForm /Fields` with attribute
inheritance and page matching; `content::parse()` tokenizes page content
streams and inline images; `write::writer_t` and `write::fill_form()` append
incremental updates (classic xref tables or PDF 1.5+ xref streams per
ISO 32000-1 §7.5.8.4) or clean decrypted rewrites, synthesize `/AP /N`
appearance streams, strip `/XFA`/`/Perms`, and stamp or flatten pages.

Stream decoding is a `boost::iostreams` filter chain, resolved up front from
`/Filter` and `/DecodeParms` rather than negotiated as the bytes flow.

**The renderer and viewer** ([`render/`](render/), [`viewer/`](viewer/)) layer
Cairo, FreeType, Fontconfig, and SDL2 strictly above `libypdf`. `ypdf-render`
rasterizes pages to PNG (vectors, clipping, blend modes, soft masks, axial and
radial shadings, tiling patterns, named color spaces including `/Separation`,
`/DeviceN`, and CIE `/Lab`, Type 1/TrueType/CFF/CID/Type 3 fonts, embedded and
Fontconfig fallback, images including 1–16 bpc, `/ImageMask`, `/SMask`, inline
images, Optional Content default-OFF filtering, and annotation appearances).
`ypdf` wraps the same renderer in a keyboard-driven reader with zero chrome,
headless text extraction, document outline/link navigation, and native Wayland
preference (`SDL_HINT_VIDEODRIVER=wayland,x11`).

**Standard security handler decryption** ([`include/ypdf/model/crypt.hh`](include/ypdf/model/crypt.hh))
implements `/Filter /Standard` for `V=1..5` and `R=2..6` — RC4-40/128,
AES-128-CBC (`R=4`), and AES-256-CBC (`R=5` and ISO 32000-2 `R=6` Algorithm
2.A / 2.B) — with self-contained crypto primitives and zero extra library
dependencies. `model::load()` defaults to the empty user password `""` (opening
permissions-locked PDFs automatically) and provides an optional password
overload; strings, streams, and compressed `ObjStm` containers decrypt
transparently on `fetch()`, honouring `/EncryptMetadata` and `/Filter /Crypt`.

## Using the viewer

```sh
ypdf [-v] [-V|--version] <file.pdf> [page]
```

| Keys | Action |
|---|---|
| `j` / `k` / `h` / `l`, `Up` / `Down`, wheel | Pan (`j`/`k`/`Up`/`Down`/wheel step spreads at page edges) |
| `Ctrl-D` / `Ctrl-U` | Half-page down / up |
| `Space`, `PgDn`, `Right`, `J` / `Backspace`, `PgUp`, `Left`, `K` | Next / previous page (or spread in 2-up) |
| `gg`, `Home` / `G`, `End` / `<N>G`, `:<N>` | First / last / jump to page `N` |
| `a` / `s` / `+` (`=`) / `-` / `0` / `Ctrl`+wheel | Fit page / fit width / zoom in / out / 100% |
| `d` | Toggle 1-up / 2-up side-by-side spread |
| `r` / `R` | Rotate +90° / -90° |
| `/` / `?` / `n` / `N` | Forward / backward search & next / prev match |
| `Tab` | Toggle document outline (TOC) overlay |
| Left-click link / `Ctrl-O` / `Ctrl-I` | Follow internal link / jump history back & forward |
| Left-drag / `y` / Middle- or Right-drag | Select & copy text / yank / drag-pan |
| `:q`, `q`, `Ctrl-C`, `Esc` | Quit (`Esc` cancels prompt/TOC or clears selection/search first) |

Headless PNG rendering:

```sh
ypdf-render [--page N] [--dpi D] [--rotate deg] [-v] [-V|--version] <file.pdf> <out.png>
```

## How it is tested

Five layers of check, because unit tests alone would not have found most of
what has been fixed here.

**Unit tests** — thirty Boost.Test suites (plus `libccittfax` when built as a
subproject), covering parsers, stream filters, Standard security handler
decryption (`R=2..6`), model/page/AcroForm/content walkers, COS serialization
and incremental/full PDF writing with `/AP /N` synthesis, and pixel-level
rendering/text/outline assertions. They pin the fiddly cases: token boundaries
after keywords, non-destructive literal matching, integer and floating-point
overflow rejected rather than clamped, escaped names, indirect `/Length`, LZW
early-change, corrupt DCT and `ObjStm` cleanup, 12-bpc packed samples, OCG
filtering, shadings, tiling patterns, Type 3 fonts, annotations, and encrypted
object streams.

**Cross-parser oracle** ([`tools/xparser-oracle.sh`](tools/xparser-oracle.sh))
— dump every object canonically and diff against xpdf's `pdfobjdump` over a
shared corpus, three-way when `pdfalo`, a Bison LALR parser for the same
grammar, is also built. xpdf is the reference; ypdf is scored by how often its
dump matches.

**Decode oracle** ([`tools/xstream-oracle.sh`](tools/xstream-oracle.sh)) — the
filter-level counterpart. For every in-use stream with a fully lossless filter
chain, both tools emit `<num> <gen> <len> fnv1a:<hash>`, and ypdf is scored on
byte-identical digests. Lossy image codecs are skipped by both sides; they are
not bit-identical across decoders and belong to a different kind of oracle.

**Page-tree & content-stream oracles** ([`tools/xpage-oracle.sh`](tools/xpage-oracle.sh),
[`tools/content-dump.cc`](tools/content-dump.cc)) — compare page count,
`/MediaBox`, effective `/CropBox`, and `/Rotate` against `pdfinfo -box`, and
sweep every page's decoded `/Contents` stream through `content::parse()`.

**Visual render oracle** ([`tools/xrender-oracle.sh`](tools/xrender-oracle.sh),
[`render/imgcmp.cc`](render/imgcmp.cc)) — render page 1 with both `pdftoppm
-cropbox` and `ypdf-render` and score 8×8-block luminance SSIM and RGB MAE.

The corpus is pinned in xpdf's checkout — the veraPDF PDF/A-1b pass set and the
PDF Association's PDF 2.0 examples for well-formed files, the Isartor suite and
JHOVE's Cabinet of Horrors for deliberately broken ones, plus mupdf's test
files. [`tools/sweep.cc`](tools/sweep.cc) is the triage companion: one file per
process, so a hang or a crash under `timeout` cannot take a whole run down.

### Where it stands

Oracles over the 485-file `xpdf-corpus` (`solid` + `malformed`) and 103-file
`mupdf-tests` set (588 PDFs total):

| oracle | corpus | result |
|---|---|---|
| parser (`xparser-oracle.sh`) | 588 PDFs | **561 identical** (96%), 20 expected diffs, 7 no-parse |
| decode (`xstream-oracle.sh`) | 485 `xpdf-corpus` | **2109 / 2118 identical (99%)**, **0 digest disagreements** |
| page-tree (`xpage-oracle.sh`) | 588 PDFs | **582 identical**, 2 rounding diffs (0.01 pt), 4 no-pages (3 encrypted) |
| content sweep (`ypdf-content-dump`) | 588 PDFs | **578 ok** (974,480 ops, 3,912 inline images) |
| visual (`xrender-oracle.sh`, 72 dpi) | 264 `solid` | **264 / 264 ok**, **mean SSIM 0.9984**, MAE 0.0005 (`254 >= 0.99`) |
| visual (`xrender-oracle.sh`, 72 dpi) | 103 `mupdf-tests` | **100 / 103 ok** (3 encrypted), **mean SSIM 0.8257**, MAE 0.0589 |

The decode oracle is the one to read closely: **not one stream ypdf decodes
disagrees with xpdf**. Read the encrypted counts knowing the boundary above:
the three `tiger-*-ad.pdf` failures in `mupdf-tests` are encrypted documents
declined by design.

Reproduce with any oracle script; each takes seconds:

```sh
tools/xstream-oracle.sh ~/build/xpdf-corpus/{solid,malformed}
tools/xrender-oracle.sh
```

The two projects keep each other honest — the old code checks the new design,
the new design questions the old code. Several fixes in the list above began as
an oracle disagreement rather than a failing test, and at least one ended with
ypdf being right: an Isartor case with a dictionary integer past 2³¹−1, which
ypdf rejects and xpdf clamps.

## Building

```sh
git submodule update --init
meson setup build && ninja -C build && meson test -C build
```

Core library (`libypdf`) requires a C++20 compiler, Boost, libjpeg/libturbojpeg,
jbig2dec, OpenJPEG, and `libccittfax` (detected via pkg-config if installed,
falling back to `subprojects/libccittfax`). Stream decoding covers ASCIIHex,
ASCII85, LZW, RunLength, Flate, CCITT fax, JBIG2, JPX and DCT, with the PNG and
TIFF predictors, and honours the abbreviated filter names as well as the long
ones.

The renderer (`ypdf-render`) and viewer (`ypdf`) build automatically when
Cairo, FreeType, Fontconfig, and SDL2 are present (control explicitly with
`-Dviewer=enabled` or `-Dviewer=disabled`). To install an optimized build into
`~/.local`:

```sh
meson setup build-release --buildtype=release --prefix="$HOME/.local"
ninja -C build-release && meson install -C build-release
```

## Writing something with it

Here is [`examples/objects.cc`](examples/objects.cc) — which lists every
indirect object in a document — being written. Five sittings, each one compiled
and run, starting from an empty `main` that only proves the library links:

![A terminal session typing a program in five stages, compiling and running it after each, as the listing it prints gains a column at a time](doc/demo/demo.svg)

Nothing there is filmed and nothing is faked. `doc/demo/demo.toml` scripts the
session and `doc/demo/mkcast.py` runs the commands for real, so what appears on
screen is what the code printed. The five stages are real files under
[`doc/demo/steps/`](doc/demo/steps); `doc/demo/steps/check.sh` compiles each of
them against an installed ypdf exactly as shown, and the last of them *is*
`examples/objects.cc` — checked with `cmp`, so the two cannot drift apart.

See [doc/demo/ANIMATION.md](doc/demo/ANIMATION.md) for how the animation is
made.
