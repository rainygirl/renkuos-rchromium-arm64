# Building R Chromium (arm64 and x86_64)

**English** | [한국어](BUILDING.ko.md)

This repository builds Chromium **154.0.8036.0** for 64-bit Haiku, AArch64 and
x86_64, from one Chromium tree. The Chromium checkout is not included here
(it is tens of GB). `port/` is applied on top of a fetched `chromium/src`.

This is a long, cross-compiled build, and parts of it were done by hand. Where
this guide could not be checked against a script in this repository, it says
**(unverified)**.

## Overview

The port has four parts, and each one is built separately:

| layer | where | what it is |
| --- | --- | --- |
| cross toolchain | `toolchain-build/` | Haiku arm64 sysroot, Python 3.14, gn/ninja, clang/lld 19.1.7 (arm64 only; there is no prebuilt Haiku arm64 toolchain) |
| Rust | `rust/` | rustc with an `aarch64-unknown-haiku` target. Chromium's Rust cannot be switched off (`//skia:bridge_rust_side`) |
| the port | `port/` | `apply-haiku-port.sh` and `port-*.py` edit the Chromium tree. `port/files/` holds the whole files the port adds |
| BeAPI shim | `haiku_shim/` | `libchromium_haiku.so`, the `BWindow`/`BView` code, built with Haiku's gcc instead of Chromium's clang |

The arm64 image also needs the `A0001` runtime_loader TLSDESC patch
(`haiku_kernel_patches/`). Without it, a binary that uses `thread_local` will
not load. Stock x86_64 Haiku needs no kernel patch.

## Prerequisites

- **A Linux build host.** The recorded builds ran in an arm64 Linux container
  (Ubuntu 24.04) on Apple Silicon. x86_64 can also be built on an x86_64 Linux
  host (`build-x64.sh`).
- **depot_tools**, on the container's own filesystem. It locks its caches with
  `flock()`, which fails on a virtiofs bind mount with `EAGAIN`.
- **Disk:** about 27 GB for the Chromium fetch, plus the output directories.
  Building rustc takes about 6 GB more.
- **Time:** a full arm64 build is about 71,000 ninja edges, about 10 hours at
  `-j 14` on an Apple Silicon Mac. A clean x86_64 `content_shell` is about
  13,500 steps and takes several hours. Building clang/lld takes a couple of
  hours, and rustc about 15 minutes. RAM use has not been measured
  (unverified).
- **arm64:** a Haiku arm64 build tree configured with cross tools
  (`aarch64-unknown-haiku-*`, gcc). `toolchain-build/make-sysroot.sh` puts the
  sysroot together from that tree's `haiku_devel` package and build output.
- **x86_64:** Haiku's x86_64 cross gcc (13.3.0, from a Haiku buildtools build),
  and a sysroot copied from an x86_64 Haiku system that has `haiku_devel`
  installed:

  ```sh
  # on the Haiku machine
  cd / && tar cf - boot/system/develop/headers boot/system/develop/lib \
      boot/system/lib boot/system/develop/tools/lib/gcc > haiku-sysroot-x64.tar
  ```

The scripts' defaults point at the original author's container layout. Set
the environment variables the scripts read (`SRC`, `SYSROOT`, `RUSTBUILD_DIR`,
`RENKU_GEN`, `RENKU_TREE`, `PYBUILD_DIR`, ...) or pass the arguments shown
below. `rust/build-rust-arm64.sh` hard-codes the location of the arm64 cross
tools in its `CT=` line, so edit that line for your layout.

## 1. Get Chromium 154.0.8036.0

```sh
git clone https://chromium.googlesource.com/chromium/tools/depot_tools
export PATH=$PWD/depot_tools:$PATH
mkdir chromium && cd chromium
fetch --nohooks chromium
cd src
git checkout 154.0.8036.0
gclient sync -D --with_branch_heads --with_tags
```

`port/README.md` records `fetch --nohooks --no-history chromium`. The
checkout and sync steps above are the standard depot_tools procedure for a
release tag. They are not written down in this repository (unverified).

## 2. Toolchain and Rust (arm64)

```sh
toolchain-build/build-all-arm64.sh          # sysroot, Python, gn/ninja, clang/lld; skips finished steps
rust/build-rust-arm64.sh                    # needs curl; clones rustc and adds the target
rust/install-rust-toolchain.sh <chromium-src>   # swaps it into third_party/rust-toolchain
```

`install-rust-toolchain.sh` keeps the bundled toolchain as
`third_party/rust-toolchain.orig` and replaces only the compiler and its
libraries. Chromium ships crubit's `cc_bindings_from_rs` as an x86_64 binary.
`rust/build-crubit-arm64.sh` builds it for an arm64 Linux host against the
same rustc. Whether a fresh build needs this step has not been recorded
(unverified).

x86_64 builds with the stock rustc and needs nothing from this step.

## 3. Apply the port

```sh
port/apply-haiku-port.sh <chromium-src>
python3 port/port-ozone.py <chromium-src>     # the Ozone platform, ui/ozone/platform/haiku
python3 port/port-x64.py <chromium-src>       # x86_64 only; adds x64 branches, leaves arm64 alone
```

`apply-haiku-port.sh` can be run again safely. It runs, in order:
`port-build-config.py`, `port-buildconfig-gn.py`, `port-rust-gni.py`, then the
source fixes (`port-feature-flags.py` and the rest of the `port-*.py` calls listed in the script). It then copies
`port/files/` into the tree, applies `haiku-port.diff` with `--forward`, runs
`port-gfx-sources.py`, and finally `port-shell-extensions.py`. Only one
ordering rule matters: `port-rust-gni.py` must run before `port-crubit.py`.
Some `haiku-port.diff` hunks are reported as already applied. That is
expected. On 2026-10-25, `gn gen` succeeded on a clean 154.0.8036.0 checkout
for x64 after this step.

## 4. Build the BeAPI shim

The BeAPI subclasses cannot live in Chromium's `-fno-rtti` clang objects:
libbe runs `dynamic_cast` on every window message, and a missing `type_info`
crashes. They are compiled with **the gcc that built libbe** into
`libchromium_haiku.so`, which the Ozone `source_set` links through
`libs = [ "be", "chromium_haiku" ]` (see `haiku_shim/haiku_shim.h`). Build the
shim before linking `content_shell`.

**arm64** (no script; these are the recorded commands):

```sh
CXX=<cross-tools>/bin/aarch64-unknown-haiku-g++
$CXX --sysroot=<sysroot> -O2 -fPIC -c haiku_shim/haiku_shim.cc -o haiku_shim.o
$CXX --sysroot=<sysroot> -shared haiku_shim.o \
    -Wl,-soname,libchromium_haiku.so -Wl,--hash-style=both \
    -Wl,-z,max-page-size=0x1000 \
    -L<sysroot>/boot/system/lib -lbe -lstdc++ -lroot -o libchromium_haiku.so
cp libchromium_haiku.so <sysroot>/boot/system/lib/
cp libchromium_haiku.so <sysroot>/boot/system/develop/lib/
```

- `-fPIC` and `-shared`: it is a shared library, loaded into an ET_DYN
  executable.
- `-Wl,-soname,libchromium_haiku.so`: `content_shell`'s `DT_NEEDED` must be a
  bare name that the Haiku loader finds in the app's `lib/`, not a build path.
- `-Wl,-z,max-page-size=0x1000`: gcc aligns arm64 segments to 64 KB by
  default, and Haiku's arm64 runtime_loader maps those wrongly or refuses them
  ("Could not map image: Bad data"). Check with `llvm-readelf -lW`: every LOAD
  segment except the text one should have Align `0x1000`. For the same reason,
  the port's gn config links Chromium itself with `-z max-page-size=4096`.

The recorded notes say the result is copied to the sysroot's `lib/` and
`develop/lib/`. The `-L` path above assumes the layout that `make-sysroot.sh`
creates (unverified).

**x86_64:**

```sh
sh haiku_shim/build-shim.sh <sysroot> <cross-tools>/bin/x86_64-unknown-haiku-g++
# or, without a cross gcc, on a Haiku x86_64 machine reached over ssh:
sh haiku_shim/build-shim-vm.sh <ssh-host> <sysroot>
```

Both scripts put the library into `<sysroot>/boot/system/lib` and link it into
`develop/lib`.

The shim's `Delegate` interface is a vtable shared by two compilers. Add new
callbacks at the end, and do not make them pure virtual, so that no existing
slot moves. Rebuild the shim and Chromium together.

## 5. Configure and build

arm64:

```sh
cd <chromium-src>
gn gen out/haiku-arm64 --args='
    target_os="haiku" target_cpu="arm64"
    is_debug=false symbol_level=0
    haiku_sysroot="<sysroot>"
    haiku_gcc_lib_dir="<dir of: aarch64-unknown-haiku-gcc -print-file-name=crtbeginS.o>"
    use_partition_alloc_as_malloc=false
    enable_backup_ref_ptr_support=false
    use_allocator_shim=false'
ninja -C out/haiku-arm64 -k 0 content_shell
```

x86_64: `build-x64.sh` on an x86_64 Linux host does the port, `gn gen`,
`ninja` and dist steps:

```sh
SRC=<chromium-src> SYSROOT=<sysroot> ./build-x64.sh     # SKIP_PORT=1, JOBS, KEEP
```

`build-x64-on-arm64-host.sh` does the same on an arm64 Linux host. V8 has no
x64 simulator, so `mksnapshot` must run as a real x86-64 Linux binary.
`setup-x64-host.sh` installs the amd64 sysroot and the multiarch libc, and
Rosetta's binfmt handler (Docker Desktop) runs the binary. qemu-user 8.2
crashes on it. Both x86_64 scripts set `use_v8_context_snapshot = false`, so
Blink does not have to be built a second time for the host.

**The three allocator flags are required, and they go together.** With
PartitionAlloc as malloc, x.com kills the renderer in V8's AstValueFactory
about seven runs in ten. `allocator.gni` requires PartitionAlloc for
BackupRefPtr, and without PartitionAlloc the allocator shim falls back to its
glibc dispatch, which calls `__libc_malloc` and does not link on Haiku. The
investigation is in
`docs/history/2026-09-v8-astvaluefactory-partitionalloc.md`.

Build with `ninja -k 0`: one pass then collects every error instead of
stopping at the first one.

## 6. Package

Put a deployable `RChromium/` directory together: `content_shell` (stripped),
`content_shell.pak`, `icudtl.dat`, `snapshot_blob.bin` (arm64 also needs
`v8_context_snapshot.bin`), `locales/`, `lib/libchromium_haiku.so`,
`lib/libtest_trace_processor.so` and `fonts/`. Fill `fonts/` with
`packaging/fetch-fonts.sh <dir>/fonts`, which downloads pinned, checksummed
Noto CJK, Arabic and colour emoji fonts. The x86_64 scripts' dist step does
this for you. Then:

```sh
packaging/make-release-tarball.sh <dir> [out]            # arm64 -> rchromium-arm64.tar.gz + .sha256
packaging/x86_64/make-release-tarball.sh <dir> [out]     # x86_64
```

**An hpkg.** On Haiku x86_64, `packaging/x86_64/make-hpkg.sh <dist> [out]`
builds a standalone package for local testing. It must run on Haiku, because
the icon and app signature are BFS attributes. No script makes an arm64 hpkg
from scratch. The recorded way works without a Haiku machine: use the
Linux-hosted `package` tool from a Haiku build tree on the previous revision.

```sh
package extract rchromium-<old>.hpkg              # into an empty directory
# replace apps/RChromium/content_shell and lib/libchromium_haiku.so
# bump the revision in .PackageInfo
package create -z zlib -2 -C . -i .PackageInfo rchromium-<new>.hpkg
```

(The `package create` flags above other than `-z zlib -2` follow the x86
repository's recorded command and are unverified for arm64.) BFS attributes
survived this round trip.

- **zlib, not zstd.** A zstd-compressed hpkg installs silently empty on the
  arm64 kernel. Check bytes 18-19 of the file: `0001` is zlib, `0002` is zstd.
- **`vendor` must be exactly `Haiku Project`**, or `package_repo` refuses the
  repository index (`packaging/x86_64/rchromium.PackageInfo` follows this
  rule; the older `packaging/Chromium.PackageInfo` does not).
- Check `readelf -d` after every large link. A cross-built binary can carry an
  absolute sysroot path in `DT_NEEDED`; `patchelf` can cut it down to the
  basename.

**The launcher.** `apps/RChromium/R Chromium` in both packages is
`packaging/rchromium-launcher.sh`, with `packaging/update-check.sh` (the
update notice) and `packaging/memory-watch.sh` (the low-memory warning) next
to it; see README.md. To ship a change to only these files,
make the next revision from the published package instead of rebuilding:

```sh
PACKAGE_TOOL=<package> packaging/replace-in-hpkg.sh \
    rchromium-154.0.8036.0-33-arm64.hpkg 34 out \
    "apps/RChromium/R Chromium=packaging/rchromium-launcher.sh" \
    "apps/RChromium/update-check.sh=packaging/update-check.sh" \
    "apps/RChromium/memory-watch.sh=packaging/memory-watch.sh"
```

It writes over the old launcher in place, so the launcher keeps its icon,
type and signature attributes, and it keeps the old package's compression
unless `HPKG_COMPRESSION=zlib|zstd` says otherwise. The published arm64 -33
is zstd, against the zlib rule above, and installs; x86_64 -24 is zlib. The Linux build of
`package` keeps attributes only through the attribute emulation of its own
Haiku build tree, so run it inside that build container; check with
`package list -a`.

Maintainers publish releases.

To make a GitHub release from packages that are already published, so that
the release holds exactly the published build:

```sh
packaging/release-from-hpkg.sh --repo-url <package repo URL> --title "..." \
    --notes notes.md v<version>-<rev> rchromium-<ver>-<rev>-arm64.hpkg \
    rchromium-<ver>-<rev>-x86_64.hpkg
```

It checks each hpkg against the repository, extracts it, packs the
`install.py` tarball and creates the release (or replaces its assets). It
needs Haiku's `package` tool (`PACKAGE_TOOL`, on `PATH`, or inside a build
container via `PACKAGE_DOCKER` / `PACKAGE_DOCKER_TOOL`); `--dry-run` stops
before uploading.


## 7. Test

`smoke/run.sh` boots a throwaway qcow2 overlay of a Haiku/RenkuOS disk image
in QEMU. It installs the package the way a user would, loads example.com,
google.com and news.naver.com over the DevTools protocol, and fails if a page
does not load or no renderer survives:

```sh
smoke/run.sh <base-image> --arch arm64 --hpkg rchromium-<version>-arm64.hpkg
```

The script needs `qemu-system-aarch64`, `qemu-img`, `python3` and `ssh` on the
host. The guest image must start sshd at boot and trust your key
(`--key`/`SMOKE_SSH_KEY`, `--user`), because password login does not work.
Results go to `smoke/out/<timestamp>/`. See `smoke/README.md`. The arm64 run
has been tested from start to finish. `--arch x86_64` is in the script but has
never been run.

On a real machine, `screenshot` over ssh gives a black frame. Use
`--remote-debugging-port`, an ssh tunnel and `Page.captureScreenshot`
instead. If the guest clock resets to 1970, set it before testing, or TLS
fails with `ERR_CERT_DATE_INVALID`.

## Memory pressure and discarding

Chrome unloads ("discards") tabs that have not been looked at for a while
when the system runs short of memory. R Chromium cannot do that, in either
port (Chromium 114 for x86, 154 for arm64 and x86_64), and no switch changes
it:

- **No memory pressure monitor.** `CreateMemoryPressureMonitor()` in
  `content/browser/browser_main_loop.cc` makes a
  `MultiSourceMemoryPressureMonitor` only on Apple, Windows, Fuchsia, Linux,
  ChromeOS (and Android in 154); on Haiku it returns null.
  `SystemMemoryPressureEvaluator::CreateDefaultSystemEvaluator()` has no Haiku
  case either. So `base::MemoryPressureMonitor::Get()` is null and no
  `MemoryPressureListener` ever hears a level: renderers never purge their
  caches or collect V8 garbage early because memory is low.
- **No tab manager.** The browser is content_shell. Discarding lives in
  `chrome/browser/resource_coordinator` and `performance_manager`, which are
  not built, so the Chrome features that tune it, and `chrome://discards`,
  have nothing to act on. The shell's `chrome.tabs` reports
  `discarded: false, autoDiscardable: true` and has no `tabs.discard`.
- **154 has the primitive, nobody calls it.** `WebContents::Discard()` exists
  (behind `features::kWebContentsDiscard`, off outside Android;
  `--enable-features=WebContentsDiscard` only turns the guard off). 114 has no
  `Discard()`, only `SetWasDiscarded()`.
- **Nothing from outside.** Without a remote debugging port (which the
  launcher does not open) a script cannot reach the browser. Killing
  renderer teams does not map to windows: in low-memory mode two renderers
  serve all pages, and content_shell does not reload a page whose renderer
  died.

So the launcher only warns (`packaging/memory-watch.sh`, README "Low-memory
warning"). Measured on the VAIO P (x86, low-memory mode, three windows:
Wikipedia, Hacker News, BBC News opened from one page with `window.open`):
used memory grew by 229 and 261 MB, the watcher itself takes 648 KB, the
warning fired once (a test limit of 1700 MB) and the watcher ended with the
browser.

What a real implementation needs (a rebuild of each port):

1. **A Haiku evaluator.** `components/memory_pressure/system_memory_pressure_evaluator_haiku.{h,cc}`:
   a `SystemMemoryPressureEvaluator` with a `base::RepeatingTimer` (about
   5 s) that reads `get_system_info()` (free = `(max_pages - used_pages) *
   B_PAGE_SIZE`) and votes MODERATE / CRITICAL below two thresholds (for
   example 25 % and 12 % of RAM free, with the cooldown the Linux evaluator in
   114 uses). Add it to `components/memory_pressure/BUILD.gn` under
   `is_haiku`, return it from `CreateDefaultSystemEvaluator()` under
   `BUILDFLAG(IS_HAIKU)`, and add `|| BUILDFLAG(IS_HAIKU)` to the `#if` in
   `CreateMemoryPressureMonitor()`. 154 already has a Haiku
   `base::GetSystemMemoryInfo()` (`base/process/process_metrics_haiku.cc`);
   114 declares it for Haiku but does not define it. This alone makes the
   existing listeners (Blink and V8 purges, cc and Skia caches) work.
2. **A discarder in the shell.** A `base::MemoryPressureListener` owned by
   `ShellBrowserMainParts`: on CRITICAL (and on MODERATE after a few minutes)
   it walks `Shell::windows()` and discards the one inactive longest
   (`GetLastActiveTimeTicks()` in 154, `GetLastActiveTime()` in 114), never
   the active window, one that is audible or capturing, or one with a
   navigation in flight, and only if it has been inactive for longer than a
   setting (passed by the launcher as a switch, like the other launcher
   settings).
   - 154: `web_contents->Discard(base::DoNothing())`, with
     `kWebContentsDiscard` enabled by the port. The navigation controller
     reloads it in `SetActive()` on `WasShown()`, but a Haiku window that is
     merely behind others stays VISIBLE to Aura, so the shell's activation
     handler must call `GetController().LoadIfNecessary()` when
     `WasDiscarded()`.
   - 114: no in-place discard. Create a new `WebContents` for the same
     `BrowserContext`, `CopyStateFrom(&old->GetController(),
     /*needs_reload=*/true)`, `SetWasDiscarded(true)`, swap it into the
     `Shell` (which owns `web_contents_` and binds its window to it, so this
     needs a `Shell::ReplaceWebContents()`), and call `LoadIfNecessary()`
     when the window is activated. History survives; form contents and
     scroll position do not.
3. **A notification** from the shell when it discards, so a blank window is
   not a surprise; the launcher's warning can then stay as it is.

## Traps

- **Use the same `ninja` that last built an output directory.** A different
  ninja version printed "build log version is too old; starting over" and
  rebuilt all ~71,000 edges. `third_party/ninja/ninja -n` shows how many
  edges a build would run.
- **4 KB pages everywhere** (see the shim section above).
- **One Chromium tree, two architectures.** Re-running `apply-haiku-port.sh`
  copies `port/files/` again and touches every arm64 object that uses them;
  `SKIP_PORT=1` avoids this for x86_64 builds. A port change made since the
  tree was last ported needs one full re-apply.
- **Changes under `port/` affect both architectures.** Build and check both.
- **An intermittent crash needs repeated runs.** Measure about ten runs per
  variant, interleaved in one boot (`serve/` has a harness for this).
- **Haiku executables are ET_DYN.** To symbolise a crash, subtract the image
  base shown in the printed image map, then run
  `aarch64-unknown-haiku-addr2line -Cfpie content_shell <offset>`. For a
  signal, use the printed `elr`.
- `pkill -f "ninja -C out/haiku-x64"` inside `bash -c` kills its own shell.
  Use `pkill ninja`.

Further reading: `port/README.md` (what `//base` needed; it stops in early
September), `rust/README.md`, `docs/X86_64.md`, `docs/SANDBOX.md`,
`docs/EXTENSIONS.md`, `docs/PARITY.md` and `docs/history/`.
