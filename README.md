# yPDF

## What is it?

A toy PDF document parser to exercise document traversal and modification.

Here is one being written — [`examples/objects.cc`](examples/objects.cc), which
lists every indirect object in a document. Five sittings, each one compiled and
run, starting from an empty `main` that only proves the library links:

![A terminal session typing a program in five stages, compiling and running it after each, as the listing it prints gains a column at a time](doc/demo/workflow.svg)

Nothing here is filmed and nothing is faked. `doc/demo/workflow.toml` scripts
the session and `doc/demo/mkcast.py` runs the commands for real, so what
appears on screen is what the code printed. The five stages are real files
under [`doc/demo/steps/`](doc/demo/steps); `doc/demo/steps/check.sh` compiles
each of them against an installed ypdf exactly as shown, and the last of them
*is* `examples/objects.cc` — checked with `cmp`, so the two cannot drift apart.

See [doc/demo/ANIMATION.md](doc/demo/ANIMATION.md) for how it is made.
