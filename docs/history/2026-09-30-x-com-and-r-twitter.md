# x.com and R Twitter: WebHID, the profile, V8 decommit, WebAuthn (2026-09-30)

Moved verbatim from AGENTS.md on 2026-12-14.

## x.com's sign-in killed the browser, and it was WebHID (2026-09-30)

Entering a handle on x.com and pressing Continue ended the process every time,
in under a second. Not a clean exit -- a SEGV, which is why the window simply
vanished.

    Received signal 11 SEGV_MAPERR 0000000000000040
    [haiku] elr=...ccc lr=...808
    image 0x...+0xad48000 /boot/system/apps/RChromium/content_shell

Deterministic: two runs, different image bases, the same offsets --
`content_shell+0x5296ccc`, called from `+0x5bed808`. Disassembling those:

    device::DeviceService::BindHidManager(...)
      bl   device::HidManagerImpl::HidManagerImpl()
      ldr  x0, [x21, #0x140]                     <- lr points here

    device::HidService::Create()
      mov  x0, xzr ; ret                         <- nullptr on Haiku

    device::HidManagerImpl::HidManagerImpl()
      bl   HidService::Create
      str  x0, [x19, #0x10]                      <- hid_service_ = nullptr
      ldr  x0, [x19, #0x10]
      b    device::HidService::AddObserver       <- tail call, x0 = nullptr

    device::HidService::AddObserver(...)
      add  x0, x0, #0x40                         <- observer_list_
      b    base::ObserverList<>::AddObserver
           ldp x10, x8, [x0]                     <- faults at 0x40

`HidService::Create()` returns nullptr for a platform it does not know, and
`HidManagerImpl`'s constructor follows a `DCHECK(hid_service_)` -- compiled out
of a release build -- with `Observe()` on that null. x.com asks for the HID
device list because a passkey is a HID device.

`port/port-hid-haiku.py` and `port/files/services/device/hid/hid_service_haiku.{h,cc}`
are the fix: the same empty stub Fuchsia uses, plus a Haiku arm in `Create()`.
The constructor has to call `FirstEnumerationComplete()` or `GetDevices()`
never answers and a page waiting for the list waits forever.

**`navigator.hid.getDevices()` does not reproduce it.** With no granted
permissions it answers with an empty list without binding the service, and the
browser lives -- which is exactly the false negative that sent this
investigation off course for an hour. Only x.com's Continue binds it.

Rebuilt in `out/haiku-arm64-nopa`: three edges, not a fresh tree. Verified on
the RENKU VM by driving the page over CDP (`--remote-debugging-address=0.0.0.0`
plus a QMP `hostfwd_add tcp::9222-:9222`, since the guest has no sshd): the old
binary died within 1 s of the click, the new one is still running a minute
later with a password field in the DOM.

## The profile was in memory, and the switch had been renamed (2026-09-30)

Two separate things kept R Twitter from having a profile of its own.

**`--data-path` is not the switch any more.** content_shell renamed it:

    87, 114   --data-path       content/shell/browser/shell_browser_context.cc
    154       --user-data-dir   kContentShellUserDataDir, shell_switches.h:21

Chrome's `--user-data-dir` is a different switch, which is why R Twitter's
launcher used to carry a comment warning against it -- correct for 114, and
wrong here. On the guest the effect was plain: `~/config/settings/RTwitter`
was never created and `~/config/settings/content_shell`, R Chromium's own
profile, was modified time-first in `ls -t`. The launcher now passes both
names; each build reads the one it knows.

**And the network context is still in memory.**
`ConfigureNetworkContextParamsForShell()` sets no `file_paths` and no
`http_cache_directory`, so there is no cookie file and no disk cache -- the
same gap the x86 114 port closed. `port/port-shell-profile.py` closes it here.
One difference from 114: `http_cache_directory` moved out of
`NetworkContextParams` and into `NetworkContextFilePaths`, which the compiler
pointed out.

**And one more, which only a persistent store can reach.**
`enable_encrypted_cookies` defaults to true, and `network_context.cc:3425`
walks into a `NOTREACHED()` when a persistent store has it set and no
`cookie_encryption_provider` -- content_shell has no OSCrypt provider to give
it. Revision 9 of the arm64 package shipped without that line and died at
startup, before a window; revision 10 sets it false. On Haiku, which has no
keyring, the cookie file is plain sqlite either way, so nothing is lost but
the crash.

Web storage does land on disk, because this port does not force an
off-the-record context. That is why a page can look signed in after a restart
with the cookie jar gone, and why "the session survived" is not evidence that
cookies persist. It was read as such here once, and was wrong.

## The browser went away a minute into x.com, and it was V8 decommitting a page (2026-09-30)

Reported as "R Twitter quits after I sign in". It is not about signing in and
it is not a crash in the sense Haiku means: `debug_server` logs every team it
has to kill, and there was nothing in the syslog. What there was, in the
browser's own stderr, was this:

	#
	# Fatal error
	# Check failed: success.
	#
	#FailureMessage Object: 0x1d068d68860
	Received signal 30 BUS_ADRALN 000000000000
	[haiku] elr=0000012c124deda4 lr=0000012c124d6c78

and an exit status of 158, which is 128 + 30 and so SIGBUS.

Reading it: `elr` is `v8::base::OS::Abort`, whose whole body is `brk #0`
(Haiku delivers that as SIGBUS/BUS_ADRALN rather than SIGTRAP), and `lr` is
inside `V8_Fatal`. The `#` banner is V8's own fatal handler, not Chromium's,
so the message is a V8 `CHECK`, and `CHECK(success)` narrows to a handful of
sites. The one that matters here is `BoundedPageAllocator::FreePages`:

	success = page_allocator_->DecommitPages(raw_address, size);
	// Since we require zero-initialized pages, we must fail here if we
	// cannot decommit the range.
	CHECK(success);

To pick that site out of the four `bl V8_Fatal` calls in the same object, read
the second argument each one sets up -- `CHECK(x)` is
`V8_Fatal("Check failed: %s.", "x")` -- and dump the string it points at. Only
one says `success`. (The first LOAD segment of this binary has file offset 0
at vaddr 0, so a rodata address is also a file offset and `dd` will read it.)

**So `OS::DecommitPages` returned false**, which it only does after
`CHECK_EQ(ENOMEM, errno)`, so the `mmap` failed with ENOMEM:

	mmap(address, size, PROT_NONE, MAP_FIXED | MAP_ANONYMOUS | MAP_PRIVATE, -1, 0)

Two things make that fail on Haiku where it would not on Linux.

- **No MAP_NORESERVE.** Haiku's `sys/mman.h` documents `MAP_NORESERVE` as
  "don't commit memory", and without it an anonymous mapping is committed
  whatever its protection -- so decommitting a range asks the kernel to find
  memory for a range that is about to hold nothing. Under the "low resource
  memory: note -> warning" the syslog shows around these failures, that is
  exactly the request that gets refused.
- **MAP_FIXED over a live range.** On Haiku that means deleting the area under
  it and creating another, and the new one has to be placed in an address
  space that a long-running renderer has fragmented. That is the same corner
  `VMUserAddressSpace::_InsertAreaSlot()` lives in -- see the x86 port's
  `haiku_kernel_patches/K0003`, which fixed a panic reachable from an ordinary
  `mmap()` once the address space is fragmented.

The fix (`port/port-v8.py`) does both halves: pass `MAP_NORESERVE` on Haiku,
and if the mapping still cannot be made, stop trying to make one. The callers
of `DecommitPages` do not need a new mapping; they need the range to stay
reserved and to read back as zero. So make it writable, zero it, and take the
permissions away again. That leaves the pages resident, which is why it is the
fallback and not the first choice -- and it prints one line to stderr the
first time it happens, so a log says which half was needed.

**Why it looked like a sign-in bug.** Signing in is when the page does the most
work, so it is when the allocator is most likely to free a page it must
zero -- but a logged-out load of `x.com/home` killed it in 14 seconds too. It
is not deterministic: three instrumented runs on the same profile survived
before one did not.

**What the fix was measured against, and what that is worth.** Very little, and
the honest answer is that the rate is too low to A/B in an afternoon:

	rev 10 (before)   logged out, 90 s    5 of 5 alive
	                  signed in, 150 s    6 of 6 alive
	                  4 at once, 180 s    4 of 4 alive
	rev 11 (after)    signed in, 150 s    6 of 6 alive

One death in something like fifteen launches, and the control never crashed,
so this pair of sixes says "no regression" and nothing else. Do not read it as
"fixed". The attempt to force the failure by memory pressure did not work
either: four browsers at once left 2.3 GB free on a 4 GB guest, which is not
pressure. What the fix rests on is the mechanism -- the process can no longer
end on this path because the path no longer ends the process -- and the line
it prints when the fallback runs is how a future log will say whether the
MAP_NORESERVE half was enough. Neither run above printed it.

A caveat on the fallback's own limits: it returns false, and the `CHECK` fires
as before, if `mprotect()` also fails. `mprotect()` over a sub-range needs the
same area split the `mmap` needed, so that is not impossible -- it is only
less likely, because a split is less than a delete and a create.

**And why the sign-in never stuck.** The cookie store writes to
`~/config/settings/RTwitter/Network/Cookies` on a timer, so a process that
dies a minute after the login has never written `auth_token`. Fix the death
and the session persists on its own; there was never a second bug there. A
clean run confirms it -- sign in, quit the browser, start it again, and the
timeline comes straight up.

## No authenticator, and an API that says otherwise (2026-09-30)

Found while driving x.com's sign-in form, and unrelated to everything above.

	PublicKeyCredential.isConditionalMediationAvailable()          true
	PublicKeyCredential.isUserVerifyingPlatformAuthenticatorAvailable()  false
	navigator.credentials.get({publicKey})    never resolves, never rejects
	navigator.credentials.create({publicKey}) never resolves, never rejects

There is nothing here for a credential request to reach: no platform
authenticator, and `HidService` is the stub added earlier in these notes,
which enumerates nothing. But the first answer above is what a site asks
before it offers a passkey, so x.com offers one -- and a handle whose account
has a passkey lands on "Sign in with passkey" with a spinner that never stops
and no way back to the password form. The hang is the second half: the request
is dispatched and nothing ever completes it, so the promise stays pending
rather than rejecting with NotAllowedError the way a timeout would.

The fix (`port/port-content.py`) turns the feature off in
`SetCustomizedRuntimeFeaturesFromCombinedArgs()`:

	WebRuntimeFeatures::EnableFeatureFromString("WebAuth", false);

which removes `window.PublicKeyCredential` -- the thing sites feature-detect --
so they offer passwords instead. That function runs *before* the
`--enable-blink-features` handling in the same file, so
`--enable-blink-features=WebAuth` puts it back, which is how to reproduce the
hang. Verified on the guest with 154.0.8036.0-12:

	default                            PublicKeyCredential = undefined
	--enable-blink-features=WebAuth    PublicKeyCredential = function

**This is a workaround, not a fix.** The right end state is a WebAuthn
implementation, or at least a request path that rejects promptly instead of
hanging. Undo this when there is something to authenticate with.

(2026-12-27: undone. R Chromium has a platform authenticator of its own now,
and a request it cannot serve ends at once; see `2026-12-passkeys.md`.)

R Twitter's launcher passes `--disable-blink-features=WebAuth` as well. That
is deliberate duplication: it has to keep working against an R Chromium older
than this one.

### Reading a crash here without symbols

The release binary is stripped to 1,915 dynamic symbols, so nearest-symbol
lookup is useless -- it reports offsets of 9 MB. What works is
`llvm-objdump -d --start-address=<elr-imagebase>`: the disassembly carries
function symbols even when `llvm-symbolizer` has nothing to say. Beware ICF:
the crash site reads as `ObserverList<RunLoop::NestingObserver>::AddObserver`
and the HidService::Create call as `xsltStrxfrm`, because identical code was
folded. Follow the addresses, not the names.
