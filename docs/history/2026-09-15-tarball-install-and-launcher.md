# The tarball install, install.py and the launcher (as of 2026-09)

Moved verbatim from AGENTS.md on 2026-12-14. Superseded for end users by the pkgman packages and install.sh (README.md); the launchers no longer pass --single-process or --no-sandbox since 2026-10-25 (see 2026-10-multiprocess-sandbox-pr1.md). install.py still exists as `install.sh --tarball`.

## End-user install: install.py, the release tarball, and the launcher

### Requirements on the device

- **Haiku on AArch64** -- the real renku-arm64 desktop (booted on Apple Silicon
  under QEMU/HVF, or arm64 hardware).
- **`A0001` runtime_loader TLSDESC patch in the image.** clang emits
  `R_AARCH64_TLSDESC` relocations that a stock Haiku loader cannot resolve, so
  the binary will not load without it. The patch is
  `haiku_kernel_patches/A0001-arm64-runtime-loader-tlsdesc.patch`; grafting it
  into an existing image's `haiku.hpkg` is described under "TLSDESC" below.
- **The standard Haiku fonts.** Text is shaped and rasterised against the system
  fonts; the stock RENKU/Haiku font set is enough (Korean on news.naver.com
  renders with it).
- **python3** (in the base image). The minimal RENKU image has no `curl`,
  `wget`, `tar`, `grep` or `sed`, which is why the one-liner and the installer
  are Python (`urllib` + `tarfile` + `hashlib`), not a `curl | sh`.
- About 400 MB free on the target volume (the unpacked tree is ~375 MB with fonts; the
  installer downloads next to the install dir and deletes the old copy before
  unpacking so it never needs two copies at once).

### What install.py does

`install.py` (thin wrapper: `install.sh`) downloads
`rchromium-arm64.tar.gz` from the latest GitHub release of
`rainygirl/renkuos-rchromium-arm64`, verifies it against the `.sha256` published
next to it, unpacks it into `~/config/non-packaged/apps/RChromium/`, and then:

1. writes a launcher script `RChromium/R Chromium` (see "Launcher flags"),
2. stamps `rchromium.hvif` on it as `BEOS:ICON` (`addattr -t icon`) -- stock
   `content_shell` has no signature or icon resources, and Tracker/Deskbar show
   the attribute through the symlinks,
3. symlinks the launcher to `~/config/non-packaged/data/deskbar/menu/Applications/R Chromium`,
   `~/Desktop/R Chromium`, and `~/config/non-packaged/bin/rchromium`.

Tracker runs an executable script on double-click (verified on the VM: the
Desktop link launches, and the team shows up in Deskbar as "R Chromium").
`--uninstall` removes the three links and the app dir; `--prefix DIR`,
`--file TARBALL` and `--url URL` exist for testing (`--prefix /chromium/RChromium`
on the test VM, whose `/boot` is a 450 MB volume). Arguments after the
`python3 -c "..."` one-liner reach the script through `sys.argv` as usual.

### Release tarball

`packaging/make-release-tarball.sh <dir> [out]` packs a deployable directory
into `rchromium-arm64.tar.gz` + `.sha256` (top-level dir `RChromium/`):

```
RChromium/content_shell
RChromium/content_shell.pak
RChromium/icudtl.dat
RChromium/snapshot_blob.bin            # must match the content_shell build
RChromium/v8_context_snapshot.bin      # ditto
RChromium/locales/en-US.pak
RChromium/lib/libchromium_haiku.so     # the BeAPI shim, 4 KB-page relinked
RChromium/lib/libtest_trace_processor.so   # DT_NEEDED by content_shell
RChromium/rchromium.hvif               # from assets/, added by the script
```

Publish it as the two assets of a GitHub release; `install.py` fetches
`releases/latest/download/rchromium-arm64.tar.gz`, so the asset name is fixed
and the release must not be a draft/pre-release.

Which binary is in the release (2026-09-15, third cut): `content_shell`
linked in the M4 `haiku-builder` container from the current tree (2026-09-14
tree with the baked kInProcessGPU/kDisableGpu switches) plus the title-bar and
resize fixes, the HaikuFontMgr CJK fallback, and the resolver fd-0 fix --
sha256 90f42b3bc925bb6b26bc049879c6bb4bf9a5f0b7991715246705f62e3f09a10f,
323735264 bytes -- with the shim rebuilt from `haiku_shim/haiku_shim.cc`
(sha256 e4b9ba3cc22db572307005bdfd31abf0b1a29b075b8cb4faef7b6359b693ac7f,
325344 bytes; build lines under "SHIM LOAD FIX" below:
`aarch64-unknown-haiku-g++ -O2 -fPIC -c` then
`-shared ... -Wl,-z,max-page-size=0x1000`), and `fonts/` (Noto Sans CJK
Regular+Bold OTCs + OFL license). The pak/icudtl/snapshot files are
byte-identical across the 09-13/14/15 builds. Verified on the VM: naver
(Korean headlines), ja.wikipedia, zh.wikipedia all render with correct glyphs,
window resize and new windows behave, and the fd-0 crash did not recur across
the three page loads (it reproduced 3 of the last 4 naver loads before the
resolver fix).

History of that choice: the first cut shipped the 2026-09-13 binary from the
test VM (sha256 not recorded, 323726096 bytes) because the 09-14 build had
failed once on the VM in the launcher's `--single-process` mode (FATAL in
`base/types/expected_internal.h:310` right after
`platform_shared_memory_region_posix.cc: fcntl(0, F_GETFL) failed: Bad file
descriptor`) and showed a blank page in its intended no-flag multi-process
mode. The rebuilt 09-15 binary (same tree + fixes) then ran the full
single-process test sequence without that crash, so the fd-0 failure is
intermittent, not deterministic -- keep an eye on it (fd 0 handling; see
`port-message-pump.py` and the `MessagePumpEpoll ... fd 0` note above). The
multi-process blank page on this VM is still real and is why the launcher uses
`--single-process`.

### Launcher flags

The launcher execs
`content_shell --ozone-platform=haiku --no-sandbox --single-process --disable-gpu --in-process-gpu --disable-gpu-compositing "$@"`
from the app dir with
`LIBRARY_PATH=%A/lib:~/config/non-packaged/lib:~/config/lib:/boot/system/non-packaged/lib:/boot/system/lib`
(`%A/lib` is how the runtime loader finds the shim next to the binary).

Why every flag, measured on the VM with the release binary:
- no flags: the display compositor runs in a separate viz process, which has no
  window manager -> `CHECK(surface_ozone)` FATAL (the crash analysed under
  "naver crash SOLVED" below);
- `--in-process-gpu --disable-gpu` only (multi-process renderers): no crash,
  page finishes loading, but the content area stays white -- frames are not
  delivered to the BWindow from out-of-process renderers on this build;
- the full set with `--single-process`: news.naver.com renders completely.
  (Passing these to a binary that already bakes the switches is harmless: the
  baked code checks `HasSwitch` first.)

### Manual deployment (without install.py)

Put the binary, its resources, and the shim together on any writable BFS
volume, e.g. `cs/`:

```
cs/content_shell                 # the binary
cs/content_shell.pak             # resources ...
cs/icudtl.dat
cs/snapshot_blob.bin
cs/v8_context_snapshot.bin
cs/locales/
cs/lib/libchromium_haiku.so      # the native BeAPI toolbar shim
cs/lib/libtest_trace_processor.so
```

then `cd cs && LIBRARY_PATH=$(pwd)/lib:/boot/system/lib ./content_shell <flags> <URL>`
with the launcher flags above. On the test VM `/boot` is tiny, so also point
`TMPDIR` at a writable volume.

### Troubleshooting

- **`libchromium_haiku.so: Troubles handling dynamic section` at launch** -- the
  shim was not linked with 4 KB pages. Relink with
  `-Wl,-z,max-page-size=0x1000` (see the shim-load section below).
- **`Bad data relocating` / the binary refuses to load** -- the image's loader
  lacks the `A0001` TLSDESC patch.
- **`install.py` fails with "No space left on device"** -- ~350 MB is needed on
  the volume holding the prefix, and the Desktop/Deskbar links need a few KB on
  `/boot`. On the test VM, stale `core-*` dumps on the Desktop were what filled
  `/boot`.
- **Window opens, content stays white** -- the launcher flags were bypassed
  (e.g. the binary was run directly); use `rchromium` or the Desktop link.
- **Black QMP screenshot** -- the VM's screen blanker; an `input-send-event`
  mouse move wakes it.
