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

Example, as run on the build Mac (Apple Silicon, hvf), about 75 seconds:

    smoke/run.sh ~/Workspace/renku-arm64-build/renku-arm64.iso
    smoke/run.sh ~/Workspace/renku-arm64-build/renku-arm64.iso \
        --hpkg rchromium-154.0.8036.0-31-arm64.hpkg

It prints `PASS`/`FAIL` per page and exits non-zero if any page failed (2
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
- x86_64: the QEMU command line (q35, AHCI, e1000, TCG on Apple Silicon) is
  in the script but has not been run; no x86_64 base image with a trusted
  key was at hand. Expect long boots under TCG, and pass `--user` if the
  login is not `user`.
