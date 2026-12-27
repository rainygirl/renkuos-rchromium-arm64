// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef UI_OZONE_PLATFORM_HAIKU_HAIKU_SHIM_H_
#define UI_OZONE_PLATFORM_HAIKU_HAIKU_SHIM_H_

// The boundary between Chromium and the BeAPI.
//
// Nothing on the Chromium side of this header may derive from a BeAPI class.
// Chromium carries its own C++ runtime (libc++), and libbe is built against
// the system one (libstdc++). The two agree on how a type_info object is laid
// out but not on the vtable its pointer names, so when libbe runs
// dynamic_cast -- BWindow::_DetermineTarget() does it for every message a
// window dispatches -- it reads a Chromium subclass's type_info through
// libstdc++'s vtable and calls the wrong virtual slot. The process dies in
// __dynamic_cast before it draws anything.
//
// So the subclasses live in libchromium_haiku.so, which is built with the
// same gcc that built libbe and therefore agrees with it about RTTI. This
// header is all the two sides share: plain virtual interfaces, which both
// compilers lay out identically, and no RTTI or exceptions across the line.

#include <stddef.h>

class BBitmap;

namespace haiku_shim {

// Implemented by Chromium, called by the shim. Every method runs on the
// BWindow's own thread, never on Chromium's UI thread.
class Delegate {
 public:
  // `modifiers` and `buttons` are the BeAPI values, untranslated: the
  // mapping to Chromium's event flags needs ui/events, which this side of
  // the boundary cannot see.
  virtual void OnMouseDown(float x,
                           float y,
                           unsigned int modifiers,
                           int buttons,
                           int clicks) = 0;
  virtual void OnMouseUp(float x,
                         float y,
                         unsigned int modifiers,
                         int buttons) = 0;
  virtual void OnMouseMoved(float x,
                            float y,
                            unsigned int modifiers,
                            int buttons,
                            unsigned int transit) = 0;
  virtual void OnKey(bool pressed,
                     const char* bytes,
                     int num_bytes,
                     unsigned int modifiers) = 0;
  virtual void OnViewResized(float width, float height) = 0;
  virtual void OnQuitRequested() = 0;
  virtual void OnActivated(bool active) = 0;
  virtual void OnFrameMoved(float x, float y, float width, float height) = 0;

  // R Chromium native toolbar events. Fired on the BWindow's own thread,
  // like the input callbacks above. Non-pure with empty defaults so a
  // delegate that does not draw a toolbar (the plain ozone event bridge)
  // need not implement them.
  virtual void OnNavigateBack() {}
  virtual void OnNavigateForward() {}
  // Reload when idle, Stop when loading; the shim tells them apart from the
  // loading state last pushed through NativeWindow::SetLoadingState.
  virtual void OnReloadOrStop() {}
  virtual void OnNavigateToURL(const char* utf8) {}
  // The install button, which only exists while the page has a usable
  // web app manifest. See HaikuShimWindow::SetInstallable().
  virtual void OnInstall() {}

  // The mouse wheel, and two-finger scrolling on a touchpad or through QEMU's
  // tablet. The BeAPI deltas, untranslated: notches, positive meaning down
  // (or right), fractional from smooth-scrolling devices. Appended after the
  // toolbar callbacks and non-pure, so the vtable slots above keep their
  // places; the shim and Chromium still have to be rebuilt together.
  virtual void OnMouseWheel(float x,
                            float y,
                            unsigned int modifiers,
                            float delta_x,
                            float delta_y) {}

  // An extension's toolbar button was clicked. `x`, `y`, `width`, `height`
  // are its frame in screen coordinates, to anchor the extension's popup
  // under it. Appended after the callbacks above, like OnMouseWheel.
  virtual void OnExtensionActionClicked(const char* id,
                                        float x,
                                        float y,
                                        float width,
                                        float height) {}

  // An input method event (B_INPUT_METHOD_EVENT) for the content view:
  // `opcode` is B_INPUT_METHOD_STARTED, _CHANGED or _STOPPED, `utf8` the
  // composition ("be:string"). `key_mark` is -1 when the method does not say
  // which changes come from keys, else 1 for the first change a key caused
  // and 0 for the rest (koreanime's "koreanime:key"). Appended last, like the
  // callbacks above.
  virtual void OnInputMethod(int opcode,
                             const char* utf8,
                             bool confirmed,
                             int key_mark) {}

  // Command+N or Command+T in a window with the toolbar: open a new browser
  // window. Appended last, like the callbacks above.
  virtual void OnNewWindow() {}

  // "Save image" was picked in the menu ShowImageMenuWindow() opened. Appended
  // last, like the callbacks above.
  virtual void OnSaveImage() {}

 protected:
  // Not virtual on purpose: the shim never owns or destroys a delegate.
  ~Delegate() {}
};

// Implemented by the shim, called by Chromium from any thread. Each method
// takes the window's lock itself. The names carry a Window suffix so that
// none of them accidentally overrides a BWindow virtual of the same shape in
// the implementation, which inherits from both.
class NativeWindow {
 public:
  virtual void ShowWindow(bool inactive) = 0;
  virtual void HideWindow() = 0;
  virtual void SetWindowBounds(float x, float y, float width, float height) = 0;
  // Writes x, y, width, height.
  virtual void GetWindowFrame(float out_xywh[4]) = 0;
  virtual void SetWindowTitle(const char* utf8) = 0;
  virtual void ZoomWindow() = 0;
  virtual void MinimizeWindow(bool minimize) = 0;
  virtual void ActivateWindow(bool active) = 0;
  // Takes ownership of `bitmap` and drops the one the view held.
  virtual void PresentBitmap(BBitmap* bitmap,
                       float x,
                       float y,
                       float width,
                       float height) = 0;
  // R Chromium native toolbar state, pushed from Chromium's UI thread. Each
  // takes the window lock itself. No-ops when the window was created without
  // a toolbar.
  virtual void SetAddressText(const char* utf8) = 0;
  // The page title, filed by the star button when a page is bookmarked.
  virtual void SetPageTitleText(const char* utf8) = 0;
  virtual void SetLoadingState(bool loading) = 0;
  virtual void SetNavigationEnabled(bool back, bool forward) = 0;
  // Show or hide the install button. `app_name` is for its tooltip.
  virtual void SetInstallable(bool installable, const char* app_name) = 0;

  // Quits the window thread, which deletes the BWindow and this object with
  // it. No delegate call can arrive after this returns.
  virtual void DestroyWindow() = 0;

  // Extension toolbar buttons, appended after DestroyWindow so the slots
  // above keep their places. Adds the button for extension `id`, or updates
  // it: `argb` is width*height non-premultiplied 0xAARRGGBB pixels (null for
  // a blank button), `badge_text` empty for no badge. No-ops without a
  // toolbar.
  virtual void SetExtensionAction(const char* id,
                                  const unsigned int* argb,
                                  int width,
                                  int height,
                                  const char* badge_text,
                                  unsigned int badge_background_argb,
                                  unsigned int badge_text_argb,
                                  const char* tooltip,
                                  bool enabled) = 0;
  virtual void RemoveExtensionAction(const char* id) = 0;

  // Tells the input method that started the current composition to drop it
  // (Chromium has kept the text). Appended after RemoveExtensionAction.
  virtual void CancelInputMethodWindow() = 0;

  // Where the composition starts (or the caret, with none), in the content
  // view's coordinates, pushed from Chromium's UI thread whenever it moves.
  // The shim answers an input method's B_INPUT_METHOD_LOCATION_REQUEST with
  // it, so a candidate window (koreanime's Hanja list) opens under the text
  // instead of where the method guesses. Appended after
  // CancelInputMethodWindow.
  virtual void SetInputMethodRectWindow(float x,
                                        float y,
                                        float width,
                                        float height) = 0;

  // Opens the menu for a right-clicked image, at a point in the content view.
  // Appended after SetInputMethodRectWindow.
  virtual void ShowImageMenuWindow(float x, float y) = 0;

 protected:
  ~NativeWindow() {}
};

extern "C" {

// Starts the BApplication if it is not running, and returns once be_app is
// set. Safe to call more than once. BWindow's constructor requires be_app, so
// this has to happen before any window is built.
void HaikuShimEnsureApp();

// Builds the window and its view and leaves the window hidden and running on
// its own thread.
NativeWindow* HaikuShimCreateWindow(float x,
                              float y,
                              float width,
                              float height,
                              bool has_frame,
                              bool with_toolbar,
                              Delegate* delegate);

// The main screen's frame, as x, y, width, height.
void HaikuShimScreenFrame(float out_xywh[4]);

// Write a file's Haiku icon attributes from a 32-bit ARGB image, so an
// installed web app's launcher carries the site's own icon. `argb` is
// width*height non-premultiplied 0xAARRGGBB pixels -- SkColor's layout --
// which is how the caller avoids naming a BeAPI type and this file avoids
// naming a Skia one. Scaled here to 32x32 and 16x16.
bool HaikuShimSetFileIcon(const char* path,
                          const unsigned int* argb,
                          int width,
                          int height);


// Downloads. The shim keeps one "Downloads" window: a row per download with
// its progress, Cancel, "Show in folder" and "Clear finished". It opens on the
// first update for a new download, and when a download completes the file is
// given a MIME type and its folder opens in Tracker.
enum {
  kShimDownloadInProgress = 0,
  kShimDownloadComplete = 1,
  kShimDownloadCancelled = 2,
  kShimDownloadFailed = 3,
};

// Called on the downloads window's thread when the user presses Cancel.
typedef void (*DownloadCancelHandler)(unsigned int id);
void HaikuShimSetDownloadCancelHandler(DownloadCancelHandler handler);

// Any thread. `total` is -1 when the size is not known.
void HaikuShimDownloadUpdate(unsigned int id,
                             const char* file_name,
                             const char* full_path,
                             long long received,
                             long long total,
                             long long bytes_per_second,
                             int state);

// Opens a folder in Tracker, or the folder holding a file.
void HaikuShimShowInTracker(const char* path);

// Any thread. Tells the user that a page could not be shown because memory
// ran out (its renderer exited out of memory); `page` names it, and may be
// empty. At most one such alert is up at a time.
void HaikuShimNotifyOutOfMemory(const char* page);

// Links and files from other applications (B_ARGV_RECEIVED and
// B_REFS_RECEIVED to the application): `handler` gets each address or file
// path, on the application's thread, and opens it in a new window. Those that
// came before a handler was set go to it as it is set.
typedef void (*OpenURLHandler)(const char* url_or_path);
void HaikuShimSetOpenURLHandler(OpenURLHandler handler);

// The system clipboard (be_clipboard), for Chromium's PlatformClipboard. Call
// after HaikuShimEnsureApp(). Buffers handed back are malloc()ed; the caller
// free()s them.
//
// `handler` runs on a looper thread of the shim's whenever the clipboard
// changes, whoever changed it. Only the first call starts watching.
typedef void (*ClipboardChangedHandler)();
void HaikuShimClipboardWatch(ClipboardChangedHandler handler);
// Replaces the clipboard with `count` entries of MIME type `types[i]`. Returns
// the clipboard's count after the change, 0 if it failed;
// HaikuShimClipboardCount() stays that number while the data is still ours.
unsigned int HaikuShimClipboardWrite(int count,
                                     const char* const* types,
                                     const void* const* data,
                                     const size_t* sizes);
unsigned int HaikuShimClipboardCount();
// A copy of the entry of MIME type `type`, or null when there is none.
void* HaikuShimClipboardRead(const char* type, size_t* size);
// The MIME types on the clipboard, `size` bytes, each ended by a NUL; null
// when the clipboard is empty.
char* HaikuShimClipboardTypes(size_t* size);

// Passkeys: R Chromium's own platform authenticator (WebAuthn). Chromium does
// the cryptography and decides what to ask; the shim keeps the keys in the
// Haiku KeyStore and draws the dialogs. See
// content/shell/browser/haiku_passkeys.cc in the port.
//
// The KeyStore calls block until keystore_server answers, which can include
// its own "Application keyring access" window the first time, so call them
// off the UI thread. They return one of these.
enum {
  kShimKeyStoreOk = 0,
  kShimKeyStoreDenied = 1,  // the user disallowed access to the keyring
  kShimKeyStoreFailed = 2,  // no keystore_server, or another error
};
enum {
  kShimKeyPurposeGeneric = 0,
  kShimKeyPurposeWeb = 1,
};
// The keyring R Chromium keeps its passkeys and PIN in.
#define HAIKU_SHIM_PASSKEY_KEYRING "R Chromium passkeys"
// Every key in `keyring` (created if missing), as one malloc()ed buffer the
// caller free()s: for each key a 32-bit little-endian length and the
// identifier, then a length and the data. `*out` is null when there are none.
int HaikuShimKeyStoreReadAll(const char* keyring, void** out, size_t* size);
// Adds a generic key, replacing the one with the same identifier if any.
int HaikuShimKeyStoreAdd(const char* keyring,
                         int purpose,
                         const char* identifier,
                         const char* secondary_identifier,
                         const void* data,
                         size_t size);
// Removes the key with this identifier; one that is not there is not an
// error.
int HaikuShimKeyStoreRemove(const char* keyring, const char* identifier);

// The passkey dialog. `kind` says what it asks; the shim words it, in Korean
// when that is the user's first language and in English otherwise.
enum {
  kShimPasskeySetPin = 0,    // a new PIN, twice; no PIN exists yet
  kShimPasskeyCreate = 1,    // the PIN, to save a passkey for user_name
  kShimPasskeyGet = 2,       // the PIN, to sign in as one of `accounts`
  kShimPasskeyNoPasskey = 3, // notice: none saved for rp_id
  kShimPasskeyExcluded = 4,  // notice: rp_id already has one for this user
  kShimPasskeyLocked = 5,    // notice: too many wrong PINs, `minutes` to wait
  kShimPasskeyFailed = 6,    // notice: the KeyStore could not be used
  kShimPasskeyDenied = 7,    // notice: keyring access was disallowed
  // The current PIN and a new one, entered twice (Menu -> Passkeys... ->
  // Change PIN...). The handler's `pin` is the current PIN followed by the
  // new one, and `account` the length in bytes of the current one.
  kShimPasskeyChangePin = 8,
  kShimPasskeyPinChanged = 9,  // notice: the PIN was changed
  kShimPasskeyNoPin = 10,      // notice: no PIN has been set yet
};
struct PasskeyPrompt {
  int kind;
  const char* rp_id;
  const char* user_name;
  const char* const* accounts;
  int account_count;
  // Shown above the PIN field: the PIN last given was wrong, and how many
  // tries are left before the PIN locks.
  bool wrong_pin;
  int tries_left;
  int minutes;
  int min_pin_length;
};
// Runs once on the dialog's thread when the user answers it: `accepted` is
// false for Cancel, the close box or Escape. `pin` is valid only for the
// call. `account` indexes `accounts` (kShimPasskeyGet), else -1.
typedef void (*PasskeyPromptHandler)(int prompt_id,
                                     bool accepted,
                                     const char* pin,
                                     int account);
// Opens the dialog; `prompt_id` is the caller's, handed back to `handler`.
// Strings are copied.
void HaikuShimPasskeyPrompt(int prompt_id,
                            const PasskeyPrompt* prompt,
                            PasskeyPromptHandler handler);
// Closes the dialog without calling its handler (the request went away).
void HaikuShimPasskeyPromptClose(int prompt_id);

// "Change PIN..." in the Passkeys window: `handler` runs on that window's
// thread, and Chromium then asks with a kShimPasskeyChangePin dialog. The
// button is off until a handler is set.
typedef void (*PasskeyChangePinHandler)();
void HaikuShimSetPasskeyChangePinHandler(PasskeyChangePinHandler handler);

}  // extern "C"

}  // namespace haiku_shim

#endif  // UI_OZONE_PLATFORM_HAIKU_HAIKU_SHIM_H_
