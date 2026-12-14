# Windows, typing, web apps, the close box and scrolling (2026-09-15 to 2026-09-30)

Moved verbatim from AGENTS.md on 2026-12-14.

## Window title bar and resizing (fixed 2026-09-15)

The x86 port's two visible window bugs were reproduced on arm64 and fixed
here; the causes are the same on both.

**No title bar / title bar gone after a link opens a new window.** The window
was never undecorated: content_shell's `ShellPlatformDataAura` creates the one
shared host window with `properties.bounds = gfx::Rect(initial_size)`, i.e. at
(0,0), and Haiku draws the tab *above* the frame -- off the top of the screen.
Every new Shell (a link with `target=_blank`, `window.open`) then called
`ResizeWindow(size)` = `SetBoundsInPixels(gfx::Rect(size))`, which yanked the
window back to (0,0) if the user had moved it. Fixes:
- `haiku_shim.cc` `ShimWindow::KeepDecorOnScreen()` (constructor and
  `SetWindowBounds`): a decorated window is moved so its tab and border are on
  screen, using `GetDecoratorSettings()` ("tab frame", "border width") with
  25/5 px fallbacks; `FrameMoved` reports the result back.
- `shell_platform_delegate_haiku.cc` `CreatePlatformWindow`: keeps the host's
  current origin and applies only the size instead of `ResizeWindow()`.
- `haiku_window.cc` `SetToolbarTitle`: also sets the BWindow title (aura
  content_shell never calls `PlatformWindow::SetTitle`), so the tab shows the
  page title instead of "Chromium".
Note all Shells share one BWindow: a "new window" is a second WebContents
stacked in the same window, which is the upstream aura content_shell model.

**Resizing the window did not resize the page** (renderer stayed 800x600; the
toolbar re-laid out, the content did not). Cause: upstream `FillLayout` in
`shell_platform_data_aura.cc` fits children to the host *once*
(`has_bounds_`), because nobody resizes the upstream shell by hand. Fix: a
`HostResizeObserver` (`aura::WindowTreeHostObserver::OnHostResized`) in the
Haiku delegate refits every child of the root window to the host size. The
ozone side also got `HaikuWindow::OnSizeChangedFromWindowThread`: the shim's
`FrameResized` only knows the new size, and the old path posted a rect at
(0,0), silently corrupting the tracked origin on every resize.

**Frame accounting.** The shim now treats the rect Chromium passes as the
*content* rect: the BWindow is `kChromeHeight` (30 px) taller so the content
view is exactly that size, and `FrameMoved`/`GetWindowFrame` report the
content rect (origin below the toolbar). Before, Chromium believed the content
was 800x600 while the view was 800x570, so the bottom 30 px of every page were
cut off.

How it was verified: `--remote-debugging-port=9222` + an ssh tunnel + a
40-line raw-websocket CDP client (`Runtime.evaluate` of
`[innerWidth, innerHeight]`) before and after a QMP corner drag; `window.open`
from CDP for the new-window case; QMP screendumps for the tab.

## Typing into web pages (fixed 2026-09-19)

Symptom: clicking a form field showed the focus ring and caret, but typed
text never arrived (an X login could not be filled in). The address field
took typing normally.

**Fixed in the shim: keyboard focus.** `ShimView` never called `MakeFocus`,
so BWindow sent `B_KEY_DOWN` to the address field or to no view, and
`ShimView::KeyDown` never ran. The view now takes focus in
`AttachedToWindow` and `MouseDown`. Pressing Enter in the address field also
moves focus back to the page, as other browsers do. Before, the next
keystrokes edited the URL, and `SetAddress` kept skipping updates because the
field was focused. Verified on the renku-stock-2g VM over QMP: after a click,
`abc XYZ 123`, Backspace and Tab reach the page.

**Fixed in the ozone layer: punctuation.** `HaikuEventBridge::OnKey`
(`haiku_beapi.cc`) built its `KeyEvent` from `KeyboardCodeFromByte(bytes[0])`,
which knows only B_* keys, a-z and 0-9, so `. , - _ / @` arrived as
`Unidentified`/keyCode 0 and were never inserted. The event now carries a
`DomKey::FromCharacter()` decoded from the UTF-8 bytes (skipped when Ctrl,
Alt or Command is held, so shortcuts still work), with the DomCode and, if
needed, the key code derived from it.

**Fixed in the shell delegate: focus before the first click.** At startup
`document.hasFocus()` was false and keys were dropped even though `ShimView`
had focus; only a mouse press in the page fixed it, via
`RenderWidgetHostViewEventHandler::SetKeyboardFocus()`. Calling
`WebContents::Focus()` from `SetContents` is not enough on its own:
`RenderWidgetHostViewAura::Focus()` does nothing until the view has a focus
client and its window can take focus, and the view is created and shown
asynchronously. `shell_platform_delegate_haiku.cc` now retries the focus on
later turns of the loop (50 ms apart, up to 30 times) and stops as soon as
the view reports focus.

Verified against the real x.com login form on the renku-stock-2g VM:
`test.user_99@example.com` types into the username field with no click first,
the password field accepts text, and Tab moves between them.

**Building only the shim, without the Chromium container.** The local
`haiku-builder` container (colima) has Haiku's own arm64 cross gcc 13.3.0 at
`/root/renku-arm64-work/generated.arm64/cross-tools-arm64/bin`. Its sysroot
directory no longer exists, so point `--sysroot` at a directory whose
`boot/system/develop/headers` links to the `haiku_devel` package contents
(`objects/haiku/arm64/packaging/packages_build/minimum/hpkg_-haiku_devel.hpkg/contents/develop/headers`).
Link with `-L` pointing at real copies of `release/kits/libbe.so`,
`release/system/libroot/revisioned/libroot.so` and gcc_syslibs'
`libstdc++.so*`. The `.so` links inside `haiku_devel` are relative Haiku paths
and dangle on Linux. Built unchanged, the shim matches the release shim's
dynamic symbols and LOAD layout exactly. To test without repackaging, run
`content_shell` with `LIBRARY_PATH=/boot/home/shim:%A/lib:/boot/system/lib`.
The stock VM has no curl, python, awk or bash `/dev/tcp`; WebPositive can
download from a host `http.server` at `http://10.0.2.2:<port>/`.

## Installing a web app as a Haiku application (2026-09-23)

The toolbar shows an install button on a page with a usable web app manifest,
and pressing it writes a Haiku application:

	~/config/non-packaged/apps/<Name>/<Name>            the launcher, +x
	~/config/settings/deskbar/menu/Applications/<Name>  a symlink to it

The launcher is a shell script that runs this same content_shell at the
manifest's `start_url` with `RCH_NO_TOOLBAR=1`, `RCH_APP_NAME=<Name>` and its
own `--user-data-dir`. Deskbar does not scan `non-packaged/apps`; it lists the
symlinks in that menu directory, so both are needed. Deleting them uninstalls.

Chrome's version of this is in `chrome/browser/web_applications`, which
content_shell does not have and does not need: `ManifestManagerHost` hands
over the parsed manifest and `WebContents::DownloadImage()` fetches its icons.

**Three layers, not two.** This port's BeAPI lives in a separate shim library,
so a toolbar button travels:

	haiku_shim.cc  BrowserChromeView -> Delegate::OnInstall()
	haiku_beapi.cc HaikuEventBridge::OnInstall() -> UI thread
	haiku_window.cc HaikuWindow::OnToolbarInstall() -> HaikuToolbarObserver
	shell_platform_delegate_haiku.cc  ShellToolbarObserver::OnInstall()

Adding the button to the shim and the handler to content_shell is not enough.
`HaikuEventBridge::OnInstall()` is the link, and leaving it out gives a button
that draws, shows the right tooltip and does nothing -- which is exactly what
the first build did.

**Trunk is not 87.** `WebContents::GetManifest()` has been removed;
`ManifestManagerHost::GetOrCreateForPage(contents->GetPrimaryPage())` replaces
it and answers with a `blink::mojom::ManifestPtr`. Its `icons` are typemapped,
so they are values inside a mojo pointer: `icon.src`, not `icon->src`. The
x86 port's version of this file needs both changes to come the other way.

**The installability test** is Chrome's minus the service worker -- a
manifest, a valid `start_url`, a name, a display mode of
standalone/fullscreen/minimal-ui, and an icon with purpose any or maskable.
Chrome wants a fetch handler because an installed app there should work
offline; here it is a Deskbar entry that opens a URL, and requiring one would
rule out most of what anyone would install.

Measured on the VM: squoosh.app judged installable, tooltip reads
"Install Squoosh", the launcher and symlink appear, the 512x512 manifest icon
is downscaled into the launcher's icon attributes, and Deskbar's Applications
menu lists Squoosh with the site's own icon.

## Close box, RCH_NO_TOOLBAR and RCH_APP_NAME (fixed 2026-09-30)

Until this date the arm64 build ignored all three. The installer wrote
`RCH_NO_TOOLBAR`/`RCH_APP_NAME` into launchers, but nothing read them, and
`ShimWindow::QuitRequested()` reached `WindowTreeHost::OnHostCloseRequested()`
with no observer at the end.

- `haiku_window.cc` builds the window without the toolbar when
  `RCH_NO_TOOLBAR` is set, and `RCH_APP_NAME` wins over the page title.
- `shell_platform_delegate_haiku.cc` has a `HostCloseObserver` that closes
  every Shell (they share the one host); Shell quits the loop after the last.
- Closing then crashed in `Compositor::ReleaseAcceleratedWidget()`:
  `~HaikuWindow` called `OnAcceleratedWidgetDestroyed()` on a
  WindowTreeHostPlatform that had already destroyed its compositor. The
  destructor no longer calls the delegate (X11/Wayland do not either).

Verified on the RENKU VM with rchromium rev 5: R Twitter opens without the
toolbar, titled "R Twitter"; the close box ends R Twitter and R Chromium
with exit status 0.

Build trap: run the same `ninja` that last built an output directory. The
depot_tools one found `out/haiku-arm64-nopa` written by another version,
printed "build log version is too old; starting over", and rebuilt all
70,896 edges (about 10 hours at `-j 14`). `locales/en-US.pak` is not a
content_shell output; the release reuses the one from the previous tarball.

## The mouse wheel and two-finger scrolling (fixed 2026-09-30)

Nothing scrolled: not the wheel, not two-finger scrolling from a trackpad
through QEMU's usb-tablet. There was no path for it at all. Haiku delivers the
wheel as a `B_MOUSE_WHEEL_CHANGED` message rather than a BView hook, `ShimView`
had no `MessageReceived()`, and BView's own dropped it; the Delegate had no
callback to carry it either.

- `haiku_shim.h` (both copies): `Delegate::OnMouseWheel()`, appended after the
  toolbar callbacks and non-pure, so no existing vtable slot moves. The shim and
  Chromium must still be rebuilt together.
- `haiku_shim.cc`: `ShimView::MessageReceived()` reads `be:wheel_delta_x/y`
  and, since the message carries no position, the pointer from `GetMouse()`.
- `haiku_beapi.cc`: a `MouseWheelEvent` of `-delta * kWheelDelta` -- Haiku
  counts notches with positive meaning down/right, Chromium the opposite.

Rebuilt in `haiku-chromium` on the M4 (`out/haiku-arm64-nopa`, the shipping
directory; the dry run with `third_party/ninja/ninja -n` showed 7 edges, so the
right ninja), the shim relinked with the flags from "SHIM LOAD FIX". Packaged as
rchromium 154.0.8036.0-7 and installed on the RENKU VM with `pkgman` from a
repository served on the Mac; wheel-down and wheel-up both scroll a Wikipedia
article.

The package was made without a Haiku machine: `package extract` rev 6 with
the Linux-hosted tool from a Haiku build tree (`vaio-p-builder`), swap
`content_shell` and the shim, bump `.PackageInfo`, `package create -z zlib -2`.
BFS attributes survive the round trip (the launcher keeps `BEOS:ICON`).

The RENKU arm64 image has no curl, wget, tar or python, and its bash has no
`/dev/tcp`; `pkgman` is the one thing in it that fetches over HTTP, which is
why the VM got the build as a package from a local repository
(`pkgman add-repo http://10.0.2.2:<port>/<dir>`).
