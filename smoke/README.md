# Smoke test for R Chromium releases

`smoke/run.sh` boots a throwaway copy of a RenkuOS/Haiku disk image in QEMU,
installs rchromium the way a user does (`install.sh`, from
pkgman.rainygirl.com or from a local `.hpkg`), opens a few pages one at a
time and checks over the DevTools protocol that each one loaded and drew.
It exists to catch a release that installs fine and then shows no page --
the RLIM_INFINITY regression, where every renderer died on the November
RenkuOS images, is the case it was written for.

    smoke/run.sh BASE-IMAGE [--arch arm64|x86_64] [--hpkg FILE]
                 [--url URL ...] [--repo-url BASE] [--user NAME] [--key FILE]
                 [--mem MB] [--smp N] [--page-timeout S] [--keep]
                 [--ime] [--imeprobe FILE] [--cookies] [--no-pages]

Example, as run on the build Mac (Apple Silicon, hvf), about 75 seconds:

    smoke/run.sh ~/Workspace/renku-arm64-build/renku-arm64.iso
    smoke/run.sh ~/Workspace/renku-arm64-build/renku-arm64.iso \
        --hpkg rchromium-154.0.8036.0-31-arm64.hpkg

It prints `PASS`/`FAIL` per page (and per extra check) and exits non-zero if any page failed (2
for a usage or setup error).

## What it checks

For each page (default `https://example.com`, `https://www.google.com`,
`https://news.naver.com`; `--url` replaces the list) the browser is started
fresh with `rchromium --remote-debugging-port=9222 --user-data-dir=...` and
the port is forwarded to the host over ssh. `cdp.py` then:

- waits for a page target and `document.readyState == "complete"`
  (`--page-timeout`, 90 s by default);
- requires a non-empty `document.title` and non-empty `document.body.innerText`;
- fails if the page is Chromium's error page (`chrome-error://...`: DNS,
  TLS, certificate date and similar failures land there);
- fails if the renderer goes away (`Inspector.targetCrashed`/`detached`)
  or stops answering;
- saves `Page.captureScreenshot` as `NN-host.png`.

Afterwards `run.sh` requires the browser process to still be running and at
least one `--type=renderer` process to be alive in the guest's `ps`. It also
saves a QMP `screendump` of the whole guest screen as `NN-host-screen.png`:
the CDP picture is what the renderer drew, the screendump is what reached the
Haiku window. The screendump is evidence for a human, not a check.

Screenshots over ssh (`screenshot`) give a black frame; that is why both
pictures are taken from outside the guest.

## Input method and chrome.cookies (`--ime`, `--cookies`)

Two optional checks, each with its own fresh browser after the pages.
Together they add about 15 seconds. They are the hand tests of the Hanja
list placement and of `chrome.cookies`, automated.

**`--cookies`** loads `smoke/cookieext` with `--load-extension`. Its MV3
service worker calls `chrome.cookies.set`, `get`, `getAll`,
`getAllCookieStores`, `set` again, `remove` and `get` once more, collecting
`onChanged` events, and then opens the extension's `done.html` with the
results as JSON in the URL fragment. `checks.py cookies` reads that URL from
the DevTools target list, so nothing has to listen on the host. Every value
must be what Chrome returns:

| key | expected |
| --- | --- |
| `start` | `object` (`typeof chrome.cookies`) |
| `set` | `rch=v1 domain=example.com` |
| `get` | `v1` |
| `getAll` | contains `rch` |
| `stores` | `0:1` (store `0`, one tab) |
| `remove` | `rch` |
| `afterRemove` | `null` |
| `events` | `set:rch:explicit\|removed:rch:overwrite\|set:rch:explicit\|removed:rch:explicit` |

Nothing is fetched; the cookie is set for `https://example.com/`. Without
`secure` it also belongs to `http://`, so the manifest's host permission is
`*://example.com/*`; `https://` only is not enough.

**`--ime`** opens `smoke/ime.html` (a textarea at the top left of the page),
focuses the textarea over DevTools and records its box, then runs
`imeprobe <browser team>` in the guest. imeprobe
(`smoke/imeprobe/imeprobe.cpp`) does what a Korean input method does before
showing the Hanja candidate list: it sends `B_INPUT_METHOD_EVENT` STARTED,
CHANGED "언어" (unconfirmed) and LOCATION_REQUEST to the window's content
view (`ChromiumView`; `Chromium canvas` in the 114 port) and prints each
`location_reply X,Y height H`. Then it moves the window by (+40,+30), asks
again, moves it back, confirms "言語" and stops. `checks.py ime-verdict`
fails unless:

- there is a reply, inside the window frame;
- its y lies within the textarea on screen (not above it) and its x within
  the textarea's width; the textarea's screen position is the window frame
  plus its CSS box, the viewport filling the bottom of the window;
- `height_reply` is positive;
- the reply after the move is the first reply plus the window's move;
- the textarea then holds the confirmed "言語".

imeprobe has to be a guest binary. `smoke/imeprobe/build.sh arm64`
cross-compiles it in the Docker container `haiku-builder` (a Haiku arm64
build tree: `cross-tools-arm64/bin/aarch64-unknown-haiku-g++`, headers from
the `haiku_devel` package and `libbe.so` from the `haiku` package of its
`generated.arm64` tree; `ARM64_CONTAINER` and `ARM64_GENERATED` override the
container and the tree) into `smoke/out/imeprobe/arm64/imeprobe`.
`build.sh x86_64` uses the `haiku/cross-compiler:x86_64-r1beta4` image.
`run.sh --ime` builds it when that file is missing; if the build fails it
compiles `imeprobe.cpp` in the guest with `g++`, which the renku-arm64 ISOs
do not have. `--imeprobe FILE` uses a binary built elsewhere.

`--no-pages` skips the page checks, for running only these two.
`SMOKE_HOLD=1` pauses before the input-method browser is stopped, so that
the guest can be looked at over ssh (the log says how to go on).

The same two checks run on a real x86_gcc2 machine with
renkuos-rchromium-x86's `scripts/check-on-device.sh`.

## Output

`smoke/out/<timestamp>/` (ignored by git):

| file | |
| --- | --- |
| `run.log` | everything printed, with times |
| `results.txt` | one PASS/FAIL line per page |
| `NN-host.png`, `NN-host.json` | CDP screenshot and the measured values |
| `NN-host-screen.png` | QMP screendump of the guest screen |
| `NN-host.guest.log` | the browser's stdout/stderr in the guest |
| `install.log` | `install.sh` output |
| `cookies.txt` | `--cookies`: the extension's results, one PASS/FAIL per value |
| `ime-page.json`, `imeprobe.txt`, `ime.txt`, `ime-screen.png` | `--ime`: textarea geometry, imeprobe's output, the verdicts, a screendump |
| `serial.log`, `syslog.txt` | guest serial console and syslog |

## What it needs

On the host: `qemu-system-aarch64` (or `qemu-system-x86_64`) and `qemu-img`
from Homebrew, `python3` (standard library only), `ssh`. On arm64 the edk2
firmware that comes with Homebrew's qemu.

From the base image:

- **sshd running at boot and a key it trusts.** The script logs in as
  `baron` (arm64) with `~/.ssh/renku_guest` unless told otherwise
  (`--user`, `--key` or `SMOKE_SSH_KEY`). Nothing is injected: password login
  does not work on these images, so an image without an authorized key cannot
  be tested. `renku-arm64-build/renku-arm64.iso` (2026-11-13) can be: it was
  built with renku-arm64's `9999-DIAG-authorized-key.patch`, which writes the
  `renku_guest` public key to baron's `authorized_keys` at every boot. A live
  ISO or installed disk without that key needs the key added (and the image
  rebuilt or re-saved) before it can serve as a base.
- **A clock.** arm64 images with the PL031 patch boot with the right time;
  older ones start at 1970, and the script sets the guest clock from the host
  before anything touches TLS. install.sh would also do it from the
  repository's Date header.

The base image is opened only as the backing file of a qcow2 overlay in the
output directory (deleted at the end unless `--keep`); the script refuses an
image that any running process, such as another QEMU, has open. Ports are
picked free on 127.0.0.1 per run, so it can run next to other VMs. The VM
gets 4 GB and 2 vCPUs by default.

## Differences from a user's machine

The renku-arm64 ISOs have a 300 MB `/boot` with about 120 MB free, and the
rchromium package is about 150 MB. If there is not enough room the script,
in the overlay only, and saying so in the log:

1. removes old package activation states,
2. uninstalls `webpositive` and `haikuwebkit` (`SMOKE_SACRIFICE` overrides
   the list; pkgman also removes `renku_imagetranslators` with them),
3. switches the swap file off and reboots.

That gives about 200 MB, enough for one copy of the package. pkgman copies a
local `.hpkg` into `/boot/system/packages`, so with `--hpkg` the file is put on
a second, scratch disk (1 GB qcow2, formatted BFS in the guest) and installed
from there with `install.sh --hpkg`. If installing replaces the `haiku`
system package (arm64-system), the guest is rebooted, as install.sh tells
the user.

## Status

- arm64: run end to end on the build Mac against
  `renku-arm64-build/renku-arm64.iso` (hrev60072+578, 2026-11-13) with
  rchromium 154.0.8036.0-31 from the repository and from a local `.hpkg`;
  three pages PASS, and an unresolvable host FAILs as it should.
  On 2026-12-14 with rchromium 154.0.8036.0-32 from a local `.hpkg`, also
  `--cookies` and `--ime`: PASS (reply 10,67 height 33 for a window at
  5,30 and a textarea at 5,60 - 415,150 on screen; 50,97 after moving the
  window by 40,30). Without the reply, the check FAILs as it should.
- x86_64: the QEMU command line (q35, AHCI, e1000, TCG on Apple Silicon) is
  in the script but has not been run; no x86_64 base image with a trusted
  key was at hand. Expect long boots under TCG, and pass `--user` if the
  login is not `user`.
