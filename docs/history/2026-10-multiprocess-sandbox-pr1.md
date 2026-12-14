# Multi-process, renderers that drop root, and PR #1 (2026-10-25 to 2026-10-28)

Moved verbatim from AGENTS.md on 2026-12-14. docs/SANDBOX.md and docs/EXTENSIONS.md carry the later state.

## Multi-process again (2026-10-25)

The launchers passed `--single-process` because, on the 2026-09-13/14
builds, frames from out-of-process renderers never reached the window
("Launcher flags" above). That was never retested after the fd-0 fix
(09-15: `res_nclose()` closing whatever descriptor was 0) and the wake-up
socket fix (09-20), either of which can break a renderer's IPC.

Retested with the published x86_64 build (v154.0.8036.0-13, unchanged) on
Haiku R1/beta6 hrev59866+92 in VirtualBox, 4 GB, launched with the usual
flags minus `--single-process`, `ulimit -n 8192`:

- example.com, news.naver.com (live video included), x.com and Wikipedia
  render in the window. A browser, renderers and utility processes
  (network, storage) run as separate teams.
- x.com, three fresh runs each way, 90 s apiece: no crash multi-process or
  single-process.
- Two earlier multi-process runs lost an x.com renderer in
  `base::TerminateBecauseOutOfMemory` (the crash site, disassembled from
  the stripped binary, is `OnNoMemoryInternal`). The first had naver,
  YouTube and Wikipedia open in other windows of a 4 GB machine; neither
  reproduced afterwards. The page itself stayed up, but debug_server's
  alert held each crashed renderer suspended, and the relaunched one
  crashed into the next alert.

So the launchers drop `--single-process`, and:

- They set `ulimit -n 8192` (the web-app launcher and install.py did not):
  Haiku's default is 256 descriptors, and multi-process passes shared
  memory and IPC channels as descriptors.
- Child processes call `disable_debugger(1)` (port-content-shell-ui.py), so
  a crashed renderer dies and shows as crashed instead of waiting behind an
  alert. `RCH_CHILD_DEBUGGER=1` keeps the alert for debugging.

arm64 was not retested.

## Renderers drop root (2026-10-25)

Haiku has no seccomp-bpf, namespaces or broker, so the launchers passed
`--no-sandbox`, and `RendererMainPlatformDelegate::EnableSandbox()` returned
false (which stops the renderer's run loop, so the flag was mandatory). Every
Haiku application runs as uid 0, but the kernel does check POSIX
credentials. Measured with a probe on R1/beta6 hrev59866, a team that drops
from root to uid/gid 65534:

| | |
|---|---|
| get root back (`setuid(0)`) | denied |
| write or create files owned by the user (uid 0, 0644/0755) | denied |
| signal or kill a uid-0 team | denied |
| list or clone a uid-0 team's areas | denied |
| read world-readable files (most of the disk) | allowed |
| list a uid-0 team's ports and `write_port()` to them | allowed |
| open an internet socket, fork | allowed |
| create Chromium-style shared memory in `/tmp` (drwxrwxrwx) | works |

Credentials are per team: a thread created before the drop loses root too.

So `EnableSandbox()` now drops to uid/gid 65534 (setgroups, setgid, setuid,
then checks that root cannot be regained; any failure is fatal), and the
launchers no longer pass `--no-sandbox`. A renderer started by a non-root
user keeps that user's rights and says so in the log.

This is a mitigation, not a sandbox. Port writes are the hole that matters:
a compromised renderer can send BMessages to Tracker or the registrar and
have them launch or delete anything. Closing it needs a per-team
restriction in the kernel (no ports outside an allowlist, no new sockets,
limited file access), which neither Haiku nor Renku has; that is the next
step, for Renku.

## PR #1 on arm64 (2026-10-28)

Built in `out/haiku-arm64-nopa` on the M4 and run on the RENKU arm64 VM from a
BFS copy, with install.py's flags (no `--single-process`, no `--no-sandbox`):
news.naver.com renders multi-process; two renderers run as uid/gid 65534,
utility processes as root; a test MV3 extension shows its badge and popup in
the toolbar and its declarativeNetRequest rule blocks example.org
(`ERR_BLOCKED_BY_CLIENT`); Arabic, Persian, CJK and colour emoji (skin tones,
ZWJ, flags, keycaps) render from the bundled fonts.

Two things broke on a tree that was already ported, both fixed in the merge:

- `haiku-port.diff` applied with `--forward` added ui/gfx's full Haiku block
  next to the older one, and gn stopped on duplicate objects.
  `port/port-gfx-sources.py` keeps one.
- The reconstructed `port/files/build/` lost `-z max-page-size=4096`. lld then
  aligns arm64 segments to 64K and the runtime_loader refuses the binary with
  "Could not map image: Bad data". Check with `llvm-readelf -lW`: every LOAD
  but the text one should have Align 0x1000.
