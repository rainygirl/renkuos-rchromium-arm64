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
update notice), `packaging/memory-watch.sh` (the low-memory warning) and
`packaging/clean-profile.sh` (the cache cleaner) next to it; see README.md.
From -39 (x86_64 -30) `packaging/default-browser.sh` (README "Default
browser") and `Open in R Chromium` go there too. The latter is a small
BApplication (`packaging/opener/open-in-rchromium.cpp`), the preferred
application of `text/html` while R Chromium is the default browser: Tracker
and `open` hand a file to an application as a `B_REFS_RECEIVED` message,
which the launcher, a shell script, cannot receive, so it passes the paths on
to the launcher. Build it with Haiku's gcc for each architecture:
`sh packaging/opener/build.sh <cross g++> <sysroot> <out>` (strip it; arm64
gets 4 KB pages as the shim does). To ship a change to only these files,
make the next revision from the published package instead of rebuilding:

```sh
PACKAGE_TOOL=<package> packaging/replace-in-hpkg.sh \
    rchromium-154.0.8036.0-33-arm64.hpkg 34 out \
    "apps/RChromium/R Chromium=packaging/rchromium-launcher.sh" \
    "apps/RChromium/update-check.sh=packaging/update-check.sh" \
    "apps/RChromium/memory-watch.sh=packaging/memory-watch.sh" \
    "apps/RChromium/clean-profile.sh=packaging/clean-profile.sh" \
    "apps/RChromium/default-browser.sh=packaging/default-browser.sh" \
    "apps/RChromium/Open in R Chromium=<built opener>"
```

A rebuilt binary goes in the same way:
`"apps/RChromium/bin/R Chromium=<content_shell>"` (arm64 as linked, x86_64
through `llvm-strip`, as the published packages have them); the shim in
`lib/` stays unless `haiku_shim/` changed. -35 (arm64) and -26 (x86_64) were
made like this from -34 and -25, in about a minute each; -39 and -30 from
-38 and -29 with a rebuilt binary and shim (the shim takes the links a
running browser is sent, see `HaikuShimSetOpenURLHandler`), in an
incremental build of under a minute each.

It drops every file attribute of the old package and sets the launcher's
again -- `BEOS:TYPE` text/x-shellscript, `BEOS:APP_SIG`
application/x-vnd.rainygirl-RChromium and `BEOS:ICON` from
`apps/RChromium/rchromium.hvif`, as `packaging/x86_64/make-hpkg.sh` does --
and checks that the new package has these three and no others. For
renkuos-rchromium-x86's `rchromium_x86`, whose launcher is
`apps/RChromium/rchromium.sh` and whose `apps/RChromium/R Chromium` is the
browser binary, the launcher gets those three and the binary keeps its icon,
its own signature (`application/x-vnd.rchromium-native`) and the ELF
application type: six in all. `Open in R Chromium`, when the package has
it, gets the ELF application type, its own signature
(`application/x-vnd.rainygirl-RChromium-open`) and the icon: three more. A
file written over keeps its mode; a new file gets 755, or 644 under
`documentation/`. arm64
packages come out zlib; others keep the old package's compression unless
`HPKG_COMPRESSION=zlib|zstd` says otherwise (the published arm64 -33 and -35
are zstd, against the zlib rule above, and install; x86_64 -24 is zlib).

Run it on Haiku, or inside the build container (`GENERATED=<generated>`,
default `/root/renku-arm64-work/generated.arm64`). The Linux builds of
`package` and `addattr` keep attributes in their build tree's attribute
emulation, which files them by inode number and never forgets a deleted
file's, so a new file can come out with a dead file's icon and signature
(the first -35 build gave `clean-profile.sh` an icon this way; the published
-35 still carries an installed rchromium_x86's `SYS:PACKAGE` attributes on a
dozen files, and a font with the launcher's type, signature and icon). The
script therefore runs them with a private copy of their libraries whose
emulation uses an empty directory of the run; the build tree's database is
neither read nor changed.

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
when the system runs short of memory. Chromium on Haiku had none of the
pieces: `CreateMemoryPressureMonitor()` made no monitor on Haiku,
`SystemMemoryPressureEvaluator::CreateDefaultSystemEvaluator()` had no Haiku
case, content_shell has no tab manager (`chrome/browser/resource_coordinator`
and `performance_manager` are not built, so `chrome://discards` and the
Chrome features that tune discarding have nothing to act on), and
`WebContents::Discard()` is behind `features::kWebContentsDiscard`, off
outside Android. The 154 port (arm64 -35, x86_64 -26 and later) now has all
of it; Chromium 114 (x86) still has none (below).

**154: what the port adds** (`port/port-memory-pressure.py`,
`port/files/components/memory_pressure/`, the shell delegate):

1. **A Haiku evaluator,**
   `components/memory_pressure/system_memory_pressure_evaluator_haiku.{h,cc}`.
   Every 5 s it reads `get_system_info()`: free is `(max_pages -
   used_pages) * B_PAGE_SIZE`, the number `sysinfo -mem` prints and the
   launcher's warning reads (`used_pages` already leaves the file cache out).
   It votes MODERATE below one share of RAM and CRITICAL below another, with
   the Windows evaluator's voting: a new level is announced at once, a lasting
   MODERATE again every 10 s, CRITICAL every 5 s. The shares come from
   `--rch-memory-pressure=<moderate>,<critical>` (percent, default `25,12`;
   `off` turns the evaluator off). It logs `[RCH] memory pressure: ...` with
   the thresholds in MB at startup and each change of level.
   `port-memory-pressure.py` adds it to `components/memory_pressure/BUILD.gn`
   under `is_haiku`, returns it from `CreateDefaultSystemEvaluator()`, and
   adds `BUILDFLAG(IS_HAIKU)` to the `#if` in `CreateMemoryPressureMonitor()`.
2. **The level reaches the renderers.**
   `RenderProcessHostImpl::OnMemoryPressure()` forwards it to the child
   process only on Android and CastOS; the script adds Haiku. The renderers
   then purge Blink's memory cache and fonts, collect V8 garbage and drop
   decoded images, which is where most of a page's memory is. The browser
   process's own listeners (cc, Skia, the network service, the back/forward
   cache) hear it as well.
3. **Discarding, in the shell** (`ShellDiscarder` in
   `shell_platform_delegate_haiku.cc`). One window is one page here, so on
   CRITICAL it discards the window that has been in the background for the
   longest: `WebContents::Discard()` (the script turns
   `kWebContentsDiscard` on for Haiku) frees the page and its share of the
   renderer but keeps the window and its history. Never the active window,
   one playing sound, being captured or still loading, or one that is not an
   http(s) page; only windows inactive for `--rch-discard=<minutes>` (default
   5; `off` turns discarding off); at most one window every 30 s, so the
   memory one discard frees is counted before the next. Aura does not track
   activation on this platform (`WindowTreeHostPlatform::OnActivationChanged`
   is empty), so `HaikuWindow` passes the BWindow's activation to the
   delegate through `HaikuToolbarObserver::OnWindowActivationChanged()`; the
   discarder keeps its own last-active times from it.
   `GetLastActiveTimeTicks()` would not do: a Haiku window behind others
   stays VISIBLE to Aura, so no `WasShown()` ever updates it, and for the
   same reason the navigation controller never reloads a discarded page by
   itself: the discarder calls `GetController().LoadIfNecessary()` when the
   window is activated again.
4. **The user is told.** The discarded window's title gets
   " (unloaded to free memory)" until it reloads, and a `notify`
   notification ("A page was unloaded to free memory", message ID
   `rchromium-discard`, so each replaces the last) names the page. The log
   says `[RCH] memory is critical; discarded <url> (inactive N s)`.

The launcher passes `--rch-memory-pressure` and `--rch-discard` from
`launcher.conf` (`memory_pressure=25,12`, `discard_after_min=5`; README,
"Low memory"). An installed web app's own launcher passes neither and gets
the defaults. History survives a discard; form contents and the scroll
position do not, as in Chrome.

5. **A kernel bug it walked into.** The first CRITICAL level took the whole
   arm64 VM into the kernel debugger: `PANIC: _mutex_lock(): double lock`
   in `wait_if_address_range_is_wired()` under `_user_unmap_memory`, on the
   browser's main thread. On CRITICAL the browser purges its discardable
   shared memory segments (`madvise(MADV_FREE)`) and then unmaps them, and
   Haiku's `discard_area_range()` (`src/system/kernel/vm/vm.cpp`) returns
   early for any cache that is not private anonymous memory without unlocking
   the cache that `vm_area_get_locked_cache()` locked; the next `munmap()` of
   the range then locks it again. A 20-line program (`shm_open`, `mmap`
   shared, `madvise(MADV_FREE)`, `munmap`) panics the same way;
   `MADV_DONTNEED` does not (Haiku ignores it). `port-memory-pressure.py`
   leaves the `madvise()` out of `DiscardableSharedMemory::Purge()` on Haiku:
   the kernel never discards such pages anyway, and the memory goes when the
   segment is unmapped. The kernel fix is a `vm_area_put_locked_cache(cache)`
   before that early `return B_OK`; any other `MADV_FREE` on a shared mapping
   would still hit it.

Tested on arm64 (`smoke/run.sh`, QEMU on the M4): the package installs, the
three smoke pages load, the evaluator logs its thresholds (1022 and 490 MB of
4090 MB). Then, with `--rch-memory-pressure=99,98 --rch-discard=0` (CRITICAL
from the start) and three windows (example.com, Wikipedia, Hacker News)
opened from one page: the background windows were discarded one at a time,
30 s apart, their titles read "... (unloaded to free memory)", activating one
(`hey <team> set Active of Window <n> to true`) reloaded its page with the
title restored, and the next discard took another background window. The
notification shows the page's title with the browser's icon. No panic
(before item 5, the first CRITICAL panicked). A CRITICAL level that lasts
with nothing left to discard is logged once a minute. x86_64 is compiled and
linked only: there was no x86_64 Haiku machine to run it on. An incremental
build after these port scripts is 14 to 250 steps, about a minute per
architecture on the M4.

**114 (x86): not done.** It needs more than the 154 patch:

- An evaluator as above (114 declares `base::GetSystemMemoryInfo()` for Haiku
  but does not define it; `get_system_info()` directly is simpler).
- Forwarding to renderers is Android-only in more places in 114:
  `ChildProcess.OnMemoryPressure` in `content/common/child_process.mojom`,
  its handler in `content/child/child_thread_impl.cc` and
  `RenderProcessHostImpl::NotifyMemoryPressureToRenderer()` are all under
  `BUILDFLAG(IS_ANDROID)`, so the change reaches a mojom and a widely
  included header. Without it only the browser process's listeners hear the
  level (with the low-memory mode's in-process network service, that
  includes the network service).
- 114 has no in-place `Discard()`, only `SetWasDiscarded()`. A discard has to
  create a new `WebContents` for the same `BrowserContext`,
  `CopyStateFrom(&old->GetController(), /*needs_reload=*/true)`, mark it
  discarded and swap it into the `Shell`, which owns `web_contents_` and binds
  its window, toolbar, extensions and out-of-memory observer to it (a
  `Shell::ReplaceWebContents()` that the x86 port's
  `shell_platform_delegate_aura.cc` would have to follow, including its
  `ToolbarWidgets()` map keyed by `WebContents*`); then `LoadIfNecessary()`
  on activation. The x86 ozone window would also have to report activation.

So the x86 launcher still only warns (`packaging/memory-watch.sh` there).
Measured on the VAIO P (x86, low-memory mode, three windows: Wikipedia,
Hacker News, BBC News opened from one page with `window.open`): used memory
grew by 229 and 261 MB, the watcher itself takes 648 KB, the warning fired
once (a test limit of 1700 MB) and the watcher ended with the browser.

## Disk use

The launcher caps the HTTP cache and the code cache with
`--disk-cache-size=<bytes>` (`disk_cache_mb` in `launcher.conf`, README "Disk
use"). content_shell never read that switch (Chrome does, in `chrome/`);
`port/port-shell-disk-cache.py` makes it set
`NetworkContextParams.http_cache_max_size` and the generated code cache's
size. Without it both take `disk_cache::PreferredCacheSize()`'s share of the
free space, up to 320 MB for the HTTP cache. Chromium has had no separate
media cache for years, so there is no `--media-cache-size` to pass.
`packaging/clean-profile.sh` empties the caches: on request
(`rchromium --clean-profile`) and, from the launcher, when they have grown
past twice the cap. It refuses while any R Chromium process runs: Haiku's
`ps` cuts command lines at 64 characters, too short to tell which profile a
browser has open.

## Passkeys

`port/port-shell-passkeys.py` gives content_shell a WebAuthn platform
authenticator (`port/files/content/shell/browser/haiku_passkeys.cc`): keys in
the Haiku KeyStore (keyring "R Chromium passkeys"), user verification by an R
Chromium PIN, dialogs and the Passkeys window in the shim. The KeyStore is
not encrypted at rest. Design, limits and what was tested:
`docs/history/2026-12-passkeys.md`.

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
