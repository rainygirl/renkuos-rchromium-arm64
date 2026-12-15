# Driving the arm64 VM (2026-09-20)

Moved verbatim from AGENTS.md on 2026-12-14. The paths are as of 2026-09-20 and unverified since; `docs/X86_64.md` has the current M4 container setup and `serve/README.md` the test harness.

## Driving the VM, and the tools that are missing inside it

**Where any of this lives.** None of it is in this repository, and the
directory is misnamed, which costs a session its first twenty minutes every
time. On the Apple Silicon build Mac:

- `~/rtwitter-test/` -- despite the name, the arm64 Chromium VM workspace.
  `renku.image` (the Haiku arm64 guest), `xfer.img` (the FAT32 transfer disk
  the guest mounts from `/dev/disk/scsi/0/0/0/raw`), `cs/` (content_shell and
  its resources, staged for transfer), `buildall.sh`, `shot.py`, and the
  `diagNN.py` series -- each of which is one diagnostic edit to the Chromium
  tree, numbered in the order they were tried.
- `shot.py <sock> move|click|key|text|shot|drag` is the QMP driver. The
  running VM's socket is `/tmp/rtw.qmp`. Its shebang points at
  `~/Workspace/github/rreader/rreader-python/venv/bin/python3`, which is where
  PIL is; `SHOTDIR` chooses where screenshots land.
- The build is the `haiku-chromium` Docker container (`docker` is at
  `/usr/local/bin/docker` and is not on a non-interactive ssh `PATH`). The
  checkout is `/work/chromium/src`, the output `out/haiku-arm64`.
- The guest's `hostfwd` on 127.0.0.1:2231 goes to its port 22, but nothing
  listens there unless sshd has been started inside the guest, so the transfer
  disk is still the way in.
- Before trusting a build, check that the `diagNN.py` edits have been backed
  out: `grep -c Haiku v8/src/ast/ast-value-factory.{cc,h}
  v8/src/zone/accounting-allocator.cc` should print zeros.

Most of the time spent on the bugs below went into watching the guest, not
into the bugs. What works:

- The stock guest has **no `grep`, `sed` or `awk`**. Bash pattern matching is
  the substitute:
  `while read l; do case "$l" in *PATTERN*) echo "$l";; esac; done < file`
- Piping a long-running program through `tail` shows nothing until it exits.
  Use `head -N`, or redirect to a file and filter afterwards.
- The Terminal's scrollback cannot be reached with PgUp through QMP; the keys
  go to the shell as history.
- QMP typing drops characters when it outruns input_server. `shot.py` takes
  `KEYDELAY` (0.12 is reliable); long command lines still need checking
  against a screenshot before Enter.
- Copying the 323 MB content_shell inside the guest takes well over a minute.
  Scripted sequences that assume 40 s type their next command into the middle
  of the copy.
- `/dev/ports` is empty, so the serial port is not a way out; the FAT32
  transfer image is, but only after QEMU exits, and the guest's FAT writes do
  not always survive.
