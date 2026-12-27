# Feature parity across the R Chromium ports

R Chromium is built from two source trees:

| Port | Chromium | Repository | Port scripts |
| --- | --- | --- | --- |
| arm64 | 154 | this one | `port/` |
| x86_64 | 154 | this one (was `renkuos-rchromium-x86_64`) | `port/` + `port/port-x64.py` |
| 32-bit x86 (x86_gcc2) | 114 | [renkuos-rchromium-x86](https://github.com/rainygirl/renkuos-rchromium-x86) | `chromium114_port/port/` |

arm64 and x86_64 share every line of `port/`, so a fix there reaches both.
Chromium 114 and 154 differ too much to share patches: a feature lands in
each tree separately, as its own port script. This table is how the two are
kept in step. When a user-visible feature or fix lands in one tree, add a
row, and fill in the other column with the commit that brings it there, or
with why it is not needed.

Checked 2026-12-14 against the port scripts of both trees.

| Feature | 154 (arm64, x86_64) | 114 (x86) | Notes |
| --- | --- | --- | --- |
| BeAPI toolbar, bookmarks window | yes | yes | Same design and on-disk bookmark format; separate code. |
| Star shows a page is bookmarked | yes (fa33623) | yes (-19) | |
| Downloads to `~/Downloads`, progress window | yes (`port-shell-downloads.py`) | yes (`port-shell-downloads.py`, -19) | |
| Input method composition, `isComposing`, keyCode 229 | yes (aca2bde) | yes (-18) | Needed by the Korean IME. |
| Links of other schemes handed to Haiku (`slack:`, `mailto:`) | yes (`port-shell-external-protocol.py`) | yes | |
| `--rch-load-first` | yes (`port-shell-load-first.py`) | yes | Used by R Slack, R Twitter. |
| `RCH_NO_TOOLBAR`, `RCH_APP_NAME`, close box | yes | yes | |
| Install a web app as a Haiku application | yes | yes | |
| Mouse wheel and two-finger scrolling | yes | yes | |
| User agent names Chromium on Haiku | yes (`port-shell-user-agent.py`) | yes | |
| `--user-agent=` honoured | not needed | yes (`port-shell-ua-switch.py`) | 114 needs it because Slack refuses Chrome < 138; 154 is new enough. |
| `chrome.loadTimes()`, `chrome.csi()`, `chrome.app` (Google sign-in) | yes (`port-shell-chrome-object.py`) | yes (`port-shell-chrome-object.py`) | Without all three Google's sign-in refuses the browser ("This browser or app may not be secure"), whatever the user agent says. Built 2026-12-25 as -38 (arm64), -29 (x86_64), -35 (x86); not published. |
| WebHID service for Haiku (x.com sign-in) | yes (`port-hid-haiku.py`) | yes (`port-hid-haiku.py`) | |
| Extensions (Manifest V3, toolbar buttons) | yes | yes | |
| `chrome.cookies` for extensions | yes | yes, in the source (5943233); ran on the VAIO P 2026-12-14, published in -26 | 114 has no cookie partition keys and one INSERTED change cause; follows Chrome 114's own cookies_api.cc. |
| Answers the input method's location request (Hanja list under the text) | yes, built and typed in QEMU arm64 2026-12-14; published in -32; under the start of the word since -33 (x86_64 -24) | yes (e94ca75, 9c8dafa), probed on the VAIO P | In both, Chromium's "screen" coordinates are the content view's, so the reply adds the view's screen position. 154's `RenderWidgetHostViewAura` did not pass composition character bounds on, so up to -32 the list opened under the end of the word; `port-ime-composition-bounds.py` (70156d5) makes it report them, and both versions now open it under the start. |
| Renderers drop root | yes | yes (`port-sandbox.py`) | |
| CJK, Arabic, colour emoji fonts | bundled | bundled | |
| Interactive window resize reflows the page | yes (`HostResizeObserver`) | yes (0b99cc5, `ShellContentFillLayoutManager`) | Same bug, fixed independently. |
| Haiku UI scale (Retina) | yes (d01649c) | not needed | HiDPI (R Retina) is x86_64 and arm64 only. |
| Either `RLIM_INFINITY` accepted | yes (`port-rlimit.py`) | not needed | Only 64-bit Haiku changed the value. The x86_64 package built before 2026-11-09 needs a rebuild. |
| reCAPTCHA timers stretched on slow CPUs | no | yes (`port-recaptcha-time.py`) | Written for the VAIO P's Atom. Port it if a slow 64-bit machine shows "reCAPTCHA Timeout". |
| H.264 video, GMA500 hardware decode | no | yes (`port-video.py`, `port-msvdx.py`) | GMA500 is 32-bit hardware. |
| 2 MB data pipes reduced | no | yes (`port-datapipe-size.py`) | Low-memory machines only. |
| Text that is not an address searches Google | yes (`shell_address_input.cc`) | yes (same file) | Published 2026-12-25 in -37 (arm64), -28 (x86_64), -34 (x86). |
| Address field suggests pages from the history | yes (`haiku_shim.cc`) | yes (`haiku_beapi_views.cc`) | Published 2026-12-25 in -37 (arm64), -28 (x86_64), -34 (x86). |
| Right click on an image: Save image | yes (`port-shell-address-image.py`) | yes (`port-shell-address-image.py`) | Published 2026-12-25 in -37 (arm64), -28 (x86_64), -34 (x86). Goes through the normal download path. |
| Middle and right button releases reported as such | yes (`haiku_beapi.cc`) | yes (`haiku_beapi_views.cc`) | They were reported as left, so a middle click opened no window. Published 2026-12-25 in -37 (arm64), -28 (x86_64), -34 (x86). |
| PartitionAlloc decommits with `MADV_FREE`, not `mmap(MAP_FIXED)` | yes (`port-feature-flags.py`) | yes (`port-memory-pressure.py`) | `mmap(MAP_FIXED)` over part of a reservation makes the kernel commit 16 MB per resident page behind the hole (`compute_area_page_commitment()` in vm.cpp). Published 2026-12-25 in -37 (arm64), -28 (x86_64), -34 (x86). |
| Default browser (opt-in): links and HTML files from other applications, a new window in the running browser | yes (`haiku_shim.cc`, `shell_platform_delegate_haiku.cc`, `packaging/default-browser.sh`, `packaging/opener/`) | yes (`haiku_beapi_views.cc`, `shell_platform_delegate_aura.cc`, same two packaging parts) | Menu -> "Default browser..." or `rchromium --default-browser on/off/status`. The launcher hands an address or file to a running browser of its profile as a `B_ARGV_RECEIVED` message (`hey`); the browser answers it with `rchromium:opened`. A launcher the roster started (it owns an `rAppLooperPort`) starts itself again as a team of its own first: exec() deletes that port, and on x86_64 and x86 (no arm64-patch 0024) the browser's BApplication took the dead port over, got no message and spun a core in `task_looper()`. Built 2026-12-26 as -39 (arm64), -30 (x86_64), -36 (x86); not published. |
| Command+C, V, X, A and Z edit text in pages (Command is Haiku's shortcut key, where Alt is on a PC keyboard) | yes (`haiku_shim.cc`, `haiku_beapi.cc`) | yes (`haiku_beapi_views.cc`, a2c9dc9) | BWindow eats every key pressed with Command, so the page never saw them: the window's default `B_COPY` and friends went to the content view, which did nothing with them. Both windows now give the page Command keys that are not the window's own shortcuts (Q, W, N, T, L, the arrows, Control+Command), and Chromium reads Command as Control (114 already did). 154 also sends Control and Command keys as their unmodified character (`raw_char`), so Control+C names VKEY_C instead of a control byte. Built 2026-12-26 as -40 (arm64), -31 (x86_64), -37 (x86); not published. |
| Copy and paste with other applications (`be_clipboard`) | yes (`haiku_clipboard.cc`, `HaikuShimClipboard*`) | yes (`haiku_clipboard.cc`, since 87) | 154 had no `PlatformClipboard`, so Chromium kept a clipboard of its own that no other application could see. Built 2026-12-26 as -40 (arm64), -31 (x86_64); not published. |
| Command+Left and Command+Right go back and forward, Command+L selects the address | yes (`haiku_shim.cc`) | yes (`haiku_beapi_views.cc`, a2c9dc9) | As in WebPositive. In the address field Command+arrow still moves to the start or end of the line. Built 2026-12-26 as -40 (arm64), -31 (x86_64), -37 (x86); not published. |
| Passkeys (WebAuthn): a platform authenticator, keys in the Haiku KeyStore, an R Chromium PIN, Menu -> Passkeys... | yes (`port-shell-passkeys.py`, `haiku_passkeys.cc`, `haiku_shim.cc`) | no | 154 had WebAuthn switched off (`port-content.py`) because requests hung; that switch is gone. Not ported to 114: there is no 114 build tree on the build machine now. 114 never switched WebAuthn off; R Twitter's `--disable-blink-features=WebAuth` covers x.com there. Built 2026-12-27 as -41 (arm64), -32 (x86_64). |
| Passkey private keys encrypted with the PIN (scrypt + HKDF, AES-256-GCM), Menu -> Passkeys... -> Change PIN... | yes (`haiku_passkeys.cc`, `haiku_shim.cc`; -42 arm64, -33 x86_64) | no | Keys from -41/-32 are sealed on the first right PIN (`docs/history/2026-12-passkeys.md`). |

## Open items

- Rebuild and republish the x86_64 package so it carries `port-rlimit.py`.
- Release smoke test (`smoke/`) on x86_64: the script has an x86_64 path that has never run.
