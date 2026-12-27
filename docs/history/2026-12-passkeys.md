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
  -41/-32 stored the PIN as PBKDF2-HMAC-SHA256 (100,000 iterations, a
  16-byte random salt, 32 bytes); from -42/-33 on the PIN also encrypts the
  private keys (below, "Private keys encrypted with the PIN"). The lock
  counter is the file `Passkey PIN lock` in the profile.
- **Dialogs** (`PasskeyWindow` in the shim, Korean when the first preferred
  language in `~/config/settings/Locale settings` is Korean, else English):
  set a PIN, create (rp and account named), sign in (with a list when a site
  has more than one account), and notices for "no passkey for this site",
  "already saved" (an excludeCredentials match), "PIN locked" and keystore
  errors. Cancel, the close box and Escape end the request with
  NotAllowedError at once.
- **Menu -> Passkeys...** lists them (site -- account), deletes one,
  changes the PIN (-42/-33), or forgets the PIN and every passkey.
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
in Haiku. In -41/-32 anyone who could read the user's files could copy the
private keys, and the PIN only gated this browser's use of them. -42/-33
encrypt each key with the PIN; the next section. (The record format above is
format 1; it is still read, and moved to format 2 on the first right PIN.)

## Private keys encrypted with the PIN (-42 arm64, -33 x86_64)

Each private key is sealed with AES-256-GCM under a key-encryption key
(KEK) derived from the PIN; the KEK and the PIN are never stored. The
comment "What is in the keyring" in `haiku_passkeys.cc` is the reference;
in short:

	S        = scrypt(PIN, salt 16 B, N=2^15, r=8, p=1)        32 bytes
	verifier = HKDF-SHA256(S, salt=kek id, "R Chromium passkeys 2: PIN verifier")
	KEK      = HKDF-SHA256(S, salt=kek id, "R Chromium passkeys 2: key-encryption key")
	wrapped  = nonce 12 B || AES-256-GCM(KEK, PKCS#8, AD) || tag 16 B
	AD       = length-prefixed "rchromium-passkey 2", kek id, rp id,
	           credential id, user id

- **Why scrypt.** The point of the change is a copied
  `keystore_database` attacked offline, and a PIN is short. scrypt's 32 MB
  per guess costs GPUs and ASICs far more than PBKDF2's 100,000 HMACs; one
  derivation gives both the verifier and the KEK, and HKDF with different
  labels keeps the stored verifier from saying anything about the KEK beyond
  what guessing the PIN gives anyway. A PIN check took about 2 s end to end
  in QEMU x86_64 under TCG, sign-in included.
- **Records, versioned.** PIN: `pin-<kek id>`, magic
  `rchromium-passkey-pin 2`: kek id, gen, kdf `scrypt`, salt, n, r, p,
  verifier. Passkey: `passkey-<credential id>-<kek id>`, magic
  `rchromium-passkey 2`: rp, rpname, user, name, display, cred, created,
  kek, wrapped. Site and account names stay readable, for the Passkeys
  window and the account list before the PIN is asked. Format 1 (`pin`,
  `passkey-<credential id>` with `key=`) is still read.
- **Unwrapping** happens only after the PIN has been verified, on the
  browser's keystore sequence; the UI thread gets only the one key it signs
  with. Snapshots for the UI never carry format 1 keys in the clear. Keys,
  KEKs and PIN copies are wiped (`OPENSSL_cleanse`) when they go.
- **Migration from -41/-32**, on the first right PIN (create or sign in):
  a format 2 PIN record is written first, then each format 1 passkey is
  written sealed under it, and only then is the clear record removed; the
  old `pin` record goes last. keystore_server asks once for "Remove keys
  from the keyring" if R Chromium never removed a key before. A crash or a
  refusal at any point leaves every passkey readable with the same PIN: the
  next right PIN finishes the job (Tidy() in `haiku_passkeys.cc`).
- **Change PIN...** (Passkeys window): the current PIN and the new one
  twice in one dialog. A new PIN record (gen + 1, new kek id, salt and KEK)
  is written first; it carries the previous KEK sealed with the new one
  (`prevkek`, `prev`). Then every passkey is written sealed with the new
  KEK and its old record removed, and the old PIN record removed. A crash
  part-way leaves passkeys under the previous KEK that the new PIN still
  opens, and they are moved at the next PIN entry. Wrong current PINs count
  towards the same lock.
- **Forget PIN and all passkeys** removes every record of the keyring, as
  before. Delete in the Passkeys window removes every record of that
  credential (there can be two for a moment during a move).

### Tested (QEMU x86_64, -32 -> -33, 2026-12-27)

- -32 installed, PIN 1234, two passkeys made on webauthn.io (UV required,
  discoverable): `keystore_database` held two `key=3081...` PKCS#8 keys in
  hex. -32 removed, -33 installed (pkgman; the VM's /boot had no room for
  both, so the -32 keystore_database was put into a fresh instance with
  -33; same binary path, so keystore_server's permissions carried over).
- A wrong PIN against the format 1 record: "Wrong PIN. 4 tries left",
  database unchanged. The right PIN: the format 2 PIN record and alice's
  sealed record were in the database while keystore_server asked about
  removing (the "write first" order). The browser was killed there and the
  question refused: a crash mid-migration. After a restart the Passkeys
  window listed each passkey once; signing in as bob finished the move.
  Afterwards: no `key=` field, no PKCS#8 prefix in hex or raw DER, and
  neither private scalar of the -32 dump, anywhere in the file.
- Checked outside the browser (OpenSSL 4.1 on the Mac, the derivation
  above): PIN 1234 matched the verifier and opened both keys to 138-byte
  PKCS#8; 0000 did neither; the right PIN with another rp id in the AD
  failed the tag.
- Sign-in after a browser restart and after a guest restart; a new passkey
  (create) with the PIN; Change PIN: a wrong current PIN ("Wrong PIN. 4
  tries left"), then 1234 -> 5678, "PIN changed": gen 2 with prevkek, all
  keys under the new kek id, the gen 1 record gone; 5678 opens every key
  offline, 1234 none; the old PIN refused in a create dialog, the new one
  accepted. Escape on Change PIN, then Change PIN again: the dialog comes
  back. Delete one passkey; Forget PIN and all passkeys (no records left);
  a new passkey then sets a new PIN (format 2 from the start).

### Tested (QEMU arm64, -41 -> -42, 2026-12-27)

The RenkuOS arm64 live image (2026.12.15.6, hvf), both packages extracted
to /boot/home (the live /boot has 51 MB free), one after the other on the
same keyring. -41: PIN 1234, a passkey on webauthn.io, one `key=` in the
database. -42 (another path, so keystore_server asked again for enumerate,
add and remove): sign-in with 1234 moved it to format 2, no key in the
clear left; 1234 opens it offline, 4321 does not. Change PIN 1234 -> 4321,
sign-in with 4321, a second passkey with 4321: both under the gen 2 KEK.

Not tested: the Korean strings of the new dialog on screen.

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
