# R Chromium -- arm64 and x86_64

**English** | [日本語](README.ja.md) | [한국어](README.ko.md)

Chromium 154 running natively on 64-bit Haiku -- AArch64 (Apple Silicon and
other arm64 machines) and x86_64 -- with a BeAPI toolbar: back/forward/reload,
an address field, and bookmarks. Noto Sans CJK, Noto Sans Arabic and Noto
Color Emoji are bundled, so Korean, Japanese, Chinese and Arabic pages, and
colour emoji, render without extra fonts. On arm64 it runs on the RENKU arm64
image (Haiku arm64 with the TLSDESC loader patch); stock Haiku arm64 images
cannot load it. On x86_64 a stock Haiku system runs it.

Both builds come from this repository; the x86_64 one used to live in
[renkuos-rchromium-x86_64](https://github.com/rainygirl/renkuos-rchromium-x86_64).
For 32-bit x86 see [renkuos-rchromium-x86](https://github.com/rainygirl/renkuos-rchromium-x86);
[docs/PARITY.md](docs/PARITY.md) tracks what each port has.

![R Chromium rendering news.naver.com on the Haiku arm64 desktop](docs/images/screenshot-naver.png)

## Install on x86_64

```sh
pkgman add-repo https://pkgman.rainygirl.com/x86_64
pkgman install rchromium
```

No reboot is needed. If pkgman asks whether to overwrite an existing
repository entry, answer yes. `sh install.sh` (below) does the same and picks
the repository for the machine it runs on. The rest of this section is about
arm64.

## Install with pkgman (arm64)

R Chromium is published in the `pkgman.rainygirl.com` package repository.
Open Terminal on the device:

```sh
pkgman add-repo https://pkgman.rainygirl.com/arm64
pkgman add-repo https://pkgman.rainygirl.com/arm64-system
pkgman install rchromium
```

On a **RENKU image built with the renku-arm64 patch set** the system package
already carries the fixes (it provides `haiku_rchromium_fixes`), so skip
`arm64-system`: `pkgman install rchromium` is all it takes, with no reboot.
Adding `arm64-system` there would replace the system package with one that has
no media stack.

On other arm64 systems, then **reboot**. R Chromium needs two fixes in the kernel and the runtime
loader that the RenkuOS nightly arm64 image does not carry yet (the TLSDESC
loader patch and the `query-valid-pte` kernel patch). The `arm64-system`
repository publishes a `haiku` system package with both; `pkgman install
rchromium` pulls it in as a dependency, and it takes effect on the next boot.
Until then R Chromium exits with `Troubles relocating: Bad data` or panics the
kernel.

The package is about 150 MB; keep that much free on `/boot`. It installs into
`/boot/system/apps/RChromium/`, adds **R Chromium** to
**Deskbar -> Applications**, and adds an `rchromium` command. Remove it with
`pkgman uninstall rchromium`.

If `pkgman add-repo` fails with `Operation not supported`, the image was built
without TLS support in its network kit (the RenkuOS nightly minimum image is).
Set the clock first -- that image boots at 1970-01-01 -- and use the HTTP
address instead:

```sh
date -u 091612002026        # MMDDhhmmYYYY, the current UTC time
yes | pkgman add-repo http://pkgman.rainygirl.com/arm64
yes | pkgman add-repo http://pkgman.rainygirl.com/arm64-system
pkgman install rchromium
```

and reboot afterwards. The clock is lost again on every boot of that image;
set it before starting R Chromium or every HTTPS site fails with
`ERR_CERT_DATE_INVALID`.

`yes |` answers the "overwrite?" question pkgman asks when a failed HTTPS
attempt left a repository entry behind.

## Install with the installer script

`install.sh` does the same as the commands above -- sets the clock if it is
wrong, registers both repositories (falling back to HTTP when the image has no
TLS), installs `rchromium` and tells you to reboot when the system package was
replaced. It needs nothing but `sh`, `openssl` and `pkgman`, so it also works
on the minimum image. From a checkout:

```sh
sh install.sh
```

Without a checkout, fetch it with openssl (the minimum image has no curl, wget
or python3):

```sh
printf 'GET /rainygirl/renkuos-rchromium-arm64/main/install.sh HTTP/1.0\r\nHost: raw.githubusercontent.com\r\n\r\n' | openssl s_client -quiet -connect raw.githubusercontent.com:443 -servername raw.githubusercontent.com 2>/dev/null > /tmp/i.raw
{ while IFS= read -r l; do [ "$l" = $'\r' ] && break; done; cat; } < /tmp/i.raw > /tmp/install.sh
sh /tmp/install.sh
```

The old tarball path still exists as `sh install.sh --tarball` (delegates to
`install.py`, which needs python3); it unpacks the release into
`~/config/non-packaged/apps/RChromium/` without the kernel and loader fixes.

## Run

Double-click **R Chromium** on the Desktop, or pick it from
**Deskbar -> Applications**. From Terminal:

```sh
rchromium https://news.naver.com
```

- **Back / Forward / Reload** -- icon buttons on the left; Reload turns into Stop
  while a page is loading.
- **Address field** -- type a URL and press Enter; a bare `example.com` opens
  `https://example.com`.
- **Star** -- bookmarks the current page under a date group ("Today", ...).
  It stays pressed in (gold) on a bookmarked page; press it again to remove
  the bookmark.
- **Menu** -- opens a searchable bookmarks window; double-click an entry to
  open it. **Default browser...** is there too (below).
- **Downloads** -- files are saved to `~/Downloads` (an existing name gets
  ` (1)`). A Downloads window shows each one's progress, speed and time left,
  with Cancel, Show in folder and Clear finished; when a download completes,
  the folder opens in Tracker.

### Default browser

R Chromium never makes itself the default browser. To have links you open in
other applications (Mail, Terminal's `open https://...`, R oca, a link in a
document) and HTML files open in R Chromium, choose **Menu -> Default
browser...** and **Make default**, or run `rchromium --default-browser on`.
Choose it again and **Stop using R Chromium** (or run
`rchromium --default-browser off`) to give them back: to the application that
had them before, or to WebPositive. `rchromium --default-browser status`
prints `on` or `off`.

It sets the preferred application of `application/x-vnd.Be.URL.http`,
`application/x-vnd.Be.URL.https` and `text/html` to R Chromium, the way
FileTypes would: links go to the launcher
(`application/x-vnd.rainygirl-RChromium`), HTML files to **Open in R
Chromium** next to it (`application/x-vnd.rainygirl-RChromium-open`), a small
application that takes the files Tracker and `open` send and hands them to
the launcher. It keeps
the ones it replaced in `~/config/settings/rchromium/default-browser`. When R
Chromium is already running, a link opens in a new window of it; otherwise
it starts with the link.

### Update notice

When R Chromium starts, the launcher checks in the background, at most once a
day, whether the package repository has a newer `rchromium` for this
architecture. If it does, a notification says so; update in R AppMarket, or
with `pkgman update rchromium`. Startup never waits for the check, and it is
silent when there is no network. It needs `curl`, `wget` or `python3`, and an
install from the package (the tarball install has no package version to
compare). To switch it off, put `update_check=off` in
`~/config/settings/rchromium/launcher.conf`, or set `RCH_UPDATE_CHECK=0`. The
time of the last check is kept in
`~/config/settings/rchromium/last-update-check`.

### Low-memory warning

While R Chromium runs, the launcher checks the free memory every 20 seconds
(`sysinfo -mem`). When less than 256 MB is free, a notification says so, so
that you can close windows before the system runs out. It warns once, and
again only after free memory has come back above one and a half times the
limit. The watcher ends with the browser and takes under 1 MB.

```
memory_warning=off       # in ~/config/settings/rchromium/launcher.conf: no warning
memory_warning_mb=400    # warn below 400 MB instead of 256
```

`RCH_MEMORY_WARNING=0` and `RCH_MEMORY_WARNING_MB=<MB>` do the same for one
launch. The watcher is `packaging/memory-watch.sh`.

### Low memory

When free memory runs short, R Chromium frees memory by itself, as Chrome
does:

- Below 25 % of RAM free, the pages drop what they can rebuild: cached
  images and fonts, JavaScript garbage, the back/forward cache.
- Below 12 % free, it also unloads the window that has been in the
  background for the longest, if that has been at least 5 minutes: the
  page is closed to free its memory, the window stays, its title says
  "(unloaded to free memory)", and a notification names the page. Switch
  to the window and the page loads again (form contents and the scroll
  position are lost, as in Chrome). It never unloads the window you are
  using, a page playing sound or one still loading, and it unloads at most
  one window every 30 seconds.

```
memory_pressure=30,15    # in launcher.conf: percent of RAM free (default 25,12)
memory_pressure=off      # no memory pressure handling at all
discard_after_min=10     # unload only windows unused for 10 minutes (default 5)
discard_after_min=off    # free caches, but never unload a window
```

`RCH_MEMORY_PRESSURE` and `RCH_DISCARD_AFTER_MIN` do the same for one launch.
Installed web apps use the defaults.

### Disk use

The page cache and the script cache are each kept to a limit that suits the
disk: 64 MB when the volume holding the profile has less than 4 GB free, and
256 MB otherwise (Chromium alone would take up to 320 MB for the page cache).
If the caches have grown past twice the limit (under an older version, for
example), the launcher empties them before the browser starts.

```
disk_cache_mb=128        # in launcher.conf: a fixed limit in MB
disk_cache_mb=auto       # 64 or 256 MB from the free space (the default)
disk_cache_mb=off        # Chromium's own sizes, and no emptying
```

`RCH_DISK_CACHE_MB=<MB>` does the same for one launch.

To free the space now, close every R Chromium window (and any installed web
app) and run

```sh
rchromium --clean-profile
```

It deletes the caches of the profile (`~/config/settings/content_shell`, or
the directory given after it) -- the page, script and GPU caches, service
worker caches and leftover blob files -- and says how much space that freed.
Cookies, history, bookmarks, site data, extensions and settings are not
touched. It does nothing while R Chromium is running.

## Uninstall

```sh
pkgman uninstall rchromium
```

or `sh install.sh --uninstall`. The patched `haiku` system package stays; it
is a superset of the stock one.

## Extensions

Chrome extensions (Manifest V3) load from the `Extensions` folder of the
profile, `~/config/settings/content_shell/Extensions`, one unpacked extension
per folder; `--load-extension=<dir>` loads one for a single run. Each one with
an action gets a button in the toolbar, with its badge and popup. Brave
Shields' ad blocking has been tested; see [docs/EXTENSIONS.md](docs/EXTENSIONS.md)
for what works and what is left out.

Pages render in their own processes, and those drop root before they touch
web content ([docs/SANDBOX.md](docs/SANDBOX.md)). That keeps a compromised
page from writing your files, but it is not a full sandbox.

## Contributors

To build from source, see [BUILDING.md](BUILDING.md).

- [idumych](https://github.com/idumych) -- extensions, the renderer sandbox,
  multi-process, Arabic and colour emoji fonts, the x86_64 Linux host build

## AI disclosure

This program was written with Claude.
