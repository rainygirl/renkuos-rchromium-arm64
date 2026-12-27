# Passkeys: a platform authenticator with a PIN (2026-12-27)

Until now WebAuthn was switched off on Haiku (`port-content.py` took
`window.PublicKeyCredential` away; see
`2026-09-30-x-com-and-r-twitter.md`, "WebAuthn"), because there was nothing
for a request to reach and the request then hung. R Chromium now has its own
platform authenticator, and the switch is gone.

## What a site sees

	PublicKeyCredential                                  function
	isUserVerifyingPlatformAuthenticatorAvailable()      true
	isConditionalMediationAvailable()                    false
	getClientCapabilities().conditionalCreate            false
	create(): authenticatorAttachment "platform", transports ["internal"],
	          flags UP|UV|AT, credProps.rk true, ES256 (-7), "none" attestation
	get():    flags UP|UV, discoverable (empty allowCredentials) or by id

Only ES256 is offered: a request without -7 is answered with
kNoCommonAlgorithms (not tried). Every credential is discoverable, whatever the site
asks for. The AAGUID is all zeros and the attestation is always "none".
There is no passkey list in a page's sign-in field (no conditional
mediation), so a site must offer a button. A conditional `get()` stays
pending, as the spec allows; a conditional `create()` (a passkey upgrade)
is refused with NotAllowedError.

## The user's side

- **The PIN.** The first passkey asks for a new PIN, twice, of at least 4
  characters. Each later create and get asks for it, and only then reports
  user verification. Wrong PINs can be retried; 5 in a row lock the PIN for
  5 minutes, and once it has locked, each further wrong PIN locks it again.
  The PIN is stored as PBKDF2-HMAC-SHA256 (100,000 iterations, a 16-byte
  random salt, 32 bytes); the lock counter is the file `Passkey PIN lock` in
  the profile.
- **Dialogs** (`PasskeyWindow` in the shim, Korean when the first preferred
  language in `~/config/settings/Locale settings` is Korean, else English):
  set a PIN, create (rp and account named), sign in (with a list when a site
  has more than one account), and notices for "no passkey for this site",
  "already saved" (an excludeCredentials match), "PIN locked" and keystore
  errors. Cancel, the close box and Escape end the request with
  NotAllowedError at once.
- **Menu -> Passkeys...** lists them (site -- account), deletes one, or
  forgets the PIN and every passkey.
- **The Haiku KeyStore asks first.** keystore_server shows "Application
  keyring access" for each kind of access (enumerate, add, remove) the first
  time an application, by signature and path, uses the keyring. The
  signature shown is `application/x-vnd.Chromium-Ozone`. "Allow always" is
  remembered per path, so a test copy elsewhere asks again.

## Where things are

- `port/files/content/shell/browser/haiku_passkeys.cc`: the
  `HaikuPasskeyRequestDelegate` (an `AuthenticatorRequestClientDelegate`)
  that `ShellContentBrowserClient::GetWebAuthenticationRequestDelegate()`
  returns, the discovery, and the `FidoAuthenticator`. Key generation and
  signing are `crypto::keypair` (BoringSSL); the authenticator data, the
  attested credential data and the "none" attestation object are
  `device/fido`'s own types.
- `port/files/ozone/haiku/haiku_passkeys_bridge.cc`: the C++ side of the
  shim calls (KeyStore read/add/remove, dialogs), answering on the thread
  that asked.
- `haiku_shim/haiku_shim.cc`: `HaikuShimKeyStore*` over `BKeyStore`, the
  dialogs and the Passkeys window. Only extern "C" functions were added.
- `port/port-shell-passkeys.py`: the content/shell wiring, IsUVPAA true and
  conditional mediation false on Haiku, resident keys supported
  (`WebAuthenticationDelegate::SupportsResidentKeys`: without it content
  refuses `residentKey: "required"` before any authenticator sees it), and
  the old off switch taken out of an already ported tree.

Storage: the keyring "R Chromium passkeys" in the user's KeyStore. A
passkey is a generic key with identifier `passkey-<credential id, hex>`,
secondary identifier the rp id and purpose "web"; its data is text, a
`rchromium-passkey 1` line and `name=hex` lines (rp, rp name, user id, user
name, display name, credential id, the PKCS#8 private key, created). The
PIN record is `pin`. Saving a passkey for an rp and user id that already
have one replaces it. Keystore calls block (the server may be showing its
access window), so they run on a MayBlock sequence; the dialogs and their
answers go through the UI thread.

**The KeyStore is not encrypted at rest.** keystore_server keeps the
database as a flattened BMessage in
`~/config/settings/system/keystore/keystore_database`; encryption is a TODO
in Haiku. Anyone who can read the user's files can copy the private keys.
The PIN gates this browser's use of them, it does not protect the file.
Wrapping the keys with a key derived from the PIN would; not done.

## Requests nothing here can serve

There are no security keys (the HID service enumerates nothing) and no
phones (no Bluetooth). When the transports are enumerated and the passkey
authenticator was not added, or a create asks for `cross-platform`, the
delegate ends the request at once with NotAllowedError instead of waiting
for the timeout (3 minutes at the least). `GetTouch` always answers, and
errors are reported as kUserConsentDenied, never
kAuthenticatorResponseInvalid, which the get-assertion handler ignores for
a non-phone authenticator -- either would have hung the request again.

## Tested (QEMU x86_64, 154.0.8036.0-32, 2026-12-27)

On a local page (http://localhost) and https://webauthn.io:

- PIN set: two different PINs are refused ("The two PINs are not the
  same."), then set; create gives platform, UP+UV, rk, ES256, internal.
- webauthn.io: register and authenticate with user verification required,
  and with preferred plus a required discoverable credential; a username-less
  sign-in lists both accounts and signs in with the chosen one.
- Wrong PIN: "Wrong PIN. 4 tries left before it locks.", then the right one
  signs in. Five wrong: "PIN locked", NotAllowedError; the next request
  shows the lock notice right away.
- Cancel button and Escape: NotAllowedError right away. AbortSignal closes
  the dialog (AbortError). A timeout (180 s, Chromium's minimum) closes it
  (NotAllowedError). `cross-platform`: NotAllowedError in 15 ms.
  excludeCredentials match: InvalidStateError. An unknown allowCredentials
  id: the "no passkey" notice, then NotAllowedError; github.com's "Sign in
  with a passkey" ends in its own "Authentication failed." with the password
  form still there.
- The passkeys survive a browser restart and a guest reboot.
- Passkeys window: lists, deletes one (after the keystore's remove prompt).
- Password sign-in pages and Command(Alt)+A/C/V in their fields still work.

QEMU arm64 (hvf, the RenkuOS arm64 live image, -41 extracted to
/boot/home because the live /boot has no room for it): the keystore
prompts, PIN set, create and get on the local page, Escape
(NotAllowedError), and register and authenticate on webauthn.io.

Not tested: the Korean dialog strings on screen (both guests' locale is
English).

R Twitter's launcher still passes `--disable-blink-features=WebAuth`; it
needs no change to keep working, and takes passkeys out of x.com there.
