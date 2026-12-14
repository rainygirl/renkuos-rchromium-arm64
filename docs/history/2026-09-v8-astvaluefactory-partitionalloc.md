# x.com and the V8 AstValueFactory corruption: PartitionAlloc (2026-09-20 to 2026-09-23)

Moved verbatim from AGENTS.md on 2026-12-14. Build scripts cite this as "The allocator under V8 is PartitionAlloc" / "Do not use PartitionAlloc".

## x.com and the V8 AstValueFactory corruption (cause found 2026-09-23)

**It is PartitionAlloc.** Built with `use_partition_alloc_as_malloc = false`
(plus the two flags that have to move with it), x.com ran 10 of 10 without a
crash against the shipping binary's 7 of 10, interleaved in one boot. The
section "The allocator under V8 is PartitionAlloc" below has the measurement
and how it was nearly missed. Everything between here and there is the three
weeks of looking in the wrong place, kept because the eliminations are still
sound and the methodology notes cost more to learn than to write down.

**It is not x.com's bug.** Five sites, three runs each, then ten runs of the
one that mattered:

	https://x.com/i/flow/login   XX.
	https://x.com/               ..X
	https://ko.wikipedia.org/    .X.      and 2 of 10 on a rerun
	https://news.naver.com/      ...
	https://www.google.com/      ...

A plain Wikipedia article takes the same `Check failed` about one run in five.
x.com is the reliable reproducer, not the cause, and the section title and
everything below it are narrower than the problem. Whatever this is, it wants
a page with real JavaScript and a few seconds of work, not anything x.com does
in particular.

Loading `https://x.com/i/flow/login` crashes the renderer, usually as
`Check failed: std::numeric_limits<int>::max() >= length_.` in
`v8::base::Vector::length()`, sometimes as a SIGSEGV. Both land in
`AstRawString::Equal`, reached from `AstValueFactory::GetString` through the
string table's `Resize`/`Probe`: a key in that map does not point at a live
`AstRawString`.

What the memory looks like at the failure: the object's 16 bytes hold other
strings' bytes (`.countries-zh`, `ondemand`), or a pointer plus a 32-bit hash,
or `length_ == (size_t)-1`. It differs every run. The surrounding zone memory
is live and coherent, and an `AstRawString` can only be allocated from
`AstStringConstants`' own zone or from `ast_raw_string_zone` -- so what is
being read is not a freed string but memory that something else is now using.

Ruled out, each with a diagnostic build rather than by argument: thread stack
overflow (8 MB stack, 16 kB used at the failure); V8's own stack limit
(`--stack-size=200` changes nothing); Haiku dynamic TLS (a six-thread
local-dynamic test passes, and the whole PT_TLS segment is 1144 bytes); ICU
symbol collision (content_shell exports no ICU symbols); `memcpy`/`memmove`
overrun (48 sizes x 16 alignments, clean); arm64 outline atomics (all 101
helpers are defined in the binary); the rehash loop walking off the end of the
old map; the allocator handing out overlapping blocks
(**this one was measured against libroot's allocator, not the one the browser
uses -- see the PartitionAlloc section below**); a use-after-free of a
released zone segment (checked with a ring of released segments that is
invalidated when the address is handed out again); use of a destroyed
`AstValueFactory`; and V8's lazy compile dispatcher
(`--js-flags=--no-lazy-compile-dispatcher` still crashes).

**Read the next paragraph with the 2026-09-20 measurement in mind: every
"makes it go away" here may be an artefact.** The crash is intermittent. Twelve
runs of the same binary on the same page, three per configuration, came out:

	baseline                CRASH  ok     CRASH
	--single-threaded       ok     CRASH  ok
	--single-threaded-gc    CRASH  CRASH  ok
	--no-concurrent-sweeping ok    CRASH  ok

Every configuration both crashed and survived, `--single-threaded` included.
Ten runs per arm then settled it:

	baseline          XXXXXXXXXX   10 of 10 crashed
	--single-threaded .X..XX.XXX    6 of 10 crashed

	(X = crashed, . = still up after 70 s)

So **`--single-threaded` does not make the crash go away.** It lowers the rate,
which is what a timing change does, and on a 70-second limit some of those
dots are probably runs that had not got far enough yet rather than runs that
were safe. Baseline is deterministic, which makes it a good control; nothing
else measured here is.

That matters beyond the flag. "It goes away under `--single-threaded`" is what
made this look like a race between V8's own threads, and the list below --
every entry of it -- was built by running a diagnostic build once and seeing
whether the crash appeared. At one run per hypothesis, a change that does
nothing at all looks like a fix a third of the time. Treat the rest of this
section as leads, not as eliminated.

What does make it go away: `--js-flags=--single-threaded`, and, unhelpfully,
almost any change that shifts timing or layout -- guard pages under the hash
map's allocator, leaking zone segments instead of freeing them, adding a
member to `AstValueFactory`, adding an atomic to `GetString`, and, as of
2026-09-20, building the whole tree with `dcheck_always_on=true`. That pattern is
the strongest evidence there is that this is a race, and it is also why every
diagnostic has to be weighed against the possibility that it hid the bug
rather than explained it.

Where to look next: what this port supplies underneath V8 that could break the
sequencing Chromium assumes. The message pump is the first suspect, because
`eventfd` here is a UDP socket connected to itself
(`port/files/base/message_loop/epoll_shim_haiku.h`) and a lost or misdelivered
wake-up would let work run out of order. A build with `dcheck_always_on=true`
is the other obvious move: V8's zone and parser carry thread-affinity DCHECKs
that would name the violation outright.

### What the dcheck_always_on build said (2026-09-20)

The build finished, and it never got as far as V8. Three of this port's own
defects fired first, and two of them are the kind of thing the V8 corruption
has looked like all along -- an unsynchronised cross-thread access that a
release build says nothing about.

Three build fixes were needed before it would compile and start:

1. `base/message_loop/message_pump_epoll.cc` -- upstream's epoll_ctl debug
   history (`TODO(361611793)`) is DCHECK-only and reads the `epoll_event`
   handed to `epoll_ctl`. Haiku has neither. `port-message-pump.py` guards the
   three sites.
2. `gpu/config/gpu_control_list.cc` -- `GetOsType()` returned `kOsAny`, which
   in a release build silently makes every software-rendering and driver-bug
   entry match nothing, and with DCHECKs on is fatal on the first GPU-info
   lookup. `port-gpu.py` puts Haiku with Linux.
3. `ui/ozone/platform/haiku/haiku_window_manager.cc:29` --
   `DCHECK failed: thread_checker_.CalledOnValidThread()`. **A real bug.** viz
   calls `CreateCanvasForWidget()`, and so `GetWindow()`, on the compositor
   thread while windows are added and removed on the UI thread. The class
   asserted the opposite and held a `base::IDMap`, which is a hash map with no
   synchronisation at all. Note that locking `IDMap` is not the fix: it
   carries its own `SEQUENCE_CHECKER` on every method and means the same
   single-sequence promise. It is now a `std::map` under a `base::Lock`.

Then, on the first composited frame:

	FATAL:base/sequence_checker.cc:21 DCHECK failed:
	checker.CalledOnValidSequence(&bound_at)

	viz::DelayBasedTimeSource::OnTimerTick
	  viz::DisplayScheduler::OnBeginFrame ... viz::Display::DrawAndSwap
	  viz::SoftwareRenderer::FinishDrawingFrame
	  ui::HaikuCanvasSurface::PresentCanvas       <- haiku_surface_factory.cc
	  base::internal::WeakReference::IsValid

**The second real bug.** The canvas surface held a
`base::WeakPtr<HaikuWindow>` and dereferenced it every frame from the
compositor thread; a WeakPtr belongs to the sequence that created it, which is
the UI thread. In a release build that check is gone and what is left is an
unsynchronised read of `HaikuWindow::window_` racing the UI thread's
`DestroyWindow()`. The shim's own `PresentBitmap()` locks the looper and is
safe from anywhere, so the handle was the only unsafe part: it is now
`HaikuPresentTarget`, ref-counted, one pointer under a lock, cleared by the UI
thread in `Detach()`.

With those three fixed, the DCHECK build reaches the page, renders its splash
and goes on grinding without a single V8 complaint. **That was timing, not a
fix.** Rebuilt from the same sources with `/root/args.nodcheck.bak` restored,
x.com dies exactly as it always has:

	# Fatal error
	# Check failed: std::numeric_limits<int>::max() >= length_.

So the entry for the ruled-out list is: **the two Ozone cross-thread defects
are not the cause** (14), and, more usefully, **`dcheck_always_on` does not
reproduce the bug at all, so it cannot diagnose it** (15). That closes the
route this file recommended. Nothing was learned about V8's own thread and
zone DCHECKs, because the bug never occurred for them to fire on.

The two fixes are worth keeping on their own merits -- they are real
unsynchronised cross-thread access -- but they belong in the port's hygiene,
not in this investigation.

`/root/args.dcheck.bak` and `/root/args.nodcheck.bak` in the container hold
the two arg sets, and the DCHECK binary is kept at `/root/dcheck-build/` so it
does not have to be built again. A full rebuild between the two is about
65,000 edges and roughly 2.5 hours at `-j 14`; the container has 14 CPUs, so
do not leave ninja at the `-j 11` it was last found running with.

Note also that the x86 port fails differently on the same page -- V8's
embedded builtin code reads as zeros there -- so do not assume one fix covers
both. **(Settled 2026-09-20: the x86 zeros were not V8 at all. Its binary had
142 page-aligned zero pages written into `.text` and `.rodata` by a link run
outside `linkretry-verified.sh`, 59 of them over `Builtins_JSEntry`. A gated
relink plus a missing `/boot/home/rchromium-fonts.conf` got x.com rendering
there. Nothing carries over to this port -- the arm64 binary is built in a
container with memory to spare -- except the habit of checking that the bytes
you are reasoning about are actually in the file.)**

Comparing against an upstream Linux arm64 build of the same revision would
settle whether this is the port at all, but that build is blocked: Chromium's
Rust host build tools are x86_64 and fail under this aarch64 container, and
`enable_rust=false` breaks content_shell's mojom rust target.

### The allocator under V8 is PartitionAlloc, and it is the cause (2026-09-22, settled 09-23)

Every native test written against this crash -- 45 million concurrent
allocations with no overlap, the mmap reservation test, `ordertest.c` -- was
built with `aarch64-unknown-haiku-gcc` and linked against libroot. So all of
them exercised **Haiku's allocator**. The browser does not use it:

	out/haiku-arm64/gen/.../partition_alloc/buildflags.h
	  PA_BUILDFLAG_INTERNAL_USE_PARTITION_ALLOC_AS_MALLOC()  1
	  PA_BUILDFLAG_INTERNAL_USE_ALLOCATOR_SHIM()             1
	  PA_BUILDFLAG_INTERNAL_USE_RAW_PTR_BACKUP_REF_IMPL()    1
	  PA_BUILDFLAG_INTERNAL_ENABLE_BACKUP_REF_PTR_SUPPORT()  1
	  PA_BUILDFLAG_INTERNAL_USE_PARTITION_COOKIE()           0

`malloc` in content_shell is PartitionAlloc, every `raw_ptr<T>` is
BackupRefPtr, and PartitionAlloc's platform layer is something this port wrote
(`port-feature-flags.py` patches its separate copy of the platform detection,
its `sys/syscall.h` include and its POSIX page allocator;
`stack_trace_haiku.cc` is ours). The one component that has never been tested
is the one the corruption happens in. That is not a small gap -- it is the
gap.

Two details make it more than a general suspicion:

- **The map that comes back wrong is malloc memory, not zone memory.**
  `AstRawStringMap` is
  `base::TemplateHashMapImpl<..., base::DefaultAllocationPolicy>`
  (`v8/src/ast/ast-value-factory.h:233`), and `DefaultAllocationPolicy` is
  plain `malloc`/`free`. So the hash table whose keys stop pointing at live
  `AstRawString`s lives in PartitionAlloc, while the strings themselves live
  in a Zone. "A key does not point at a live AstRawString" is a corrupt
  *pointer in the table*, not an overwritten string -- which fits the table's
  backing array being damaged far better than it fits the zone being handed
  out twice, and the zone is exactly what has already been cleared.
  (`AstValueFactory`'s constructor `memcpy`s that array out of
  `AstStringConstants::string_table()` on every parse, on every thread --
  `base/hashmap.h:202`.)

- **BackupRefPtr decides what it owns by testing addresses against
  PartitionAddressSpace's pools**, which are many-gigabyte PROT_NONE
  reservations. Whether Haiku's mmap honours a reservation of that size, and
  whether the pool test then answers correctly, has not been checked. A pool
  test that answers wrongly has `raw_ptr` writing refcounts into memory
  PartitionAlloc does not own, which is the shape of the damage.

`ENABLE_BACKUP_REF_PTR_FEATURE_FLAG` is 1, so BRP is runtime-switchable.
Ten runs each against `repro2.html`, interleaved (`serve/xr2brp.sh`):

	baseline  XX.X.X....   4 of 10 crashed
	no-brp    .X....XXX.   4 of 10 crashed

**BackupRefPtr is not it** (16). Identical rates, and turning BRP off changes
slot layout, which is the one kind of change this bug has always been
sensitive to -- so this is a null result that would have been hard to get by
accident.

That does not clear PartitionAlloc. BRP is the pointer-authentication layer on
top of it; the thread cache, the slot spans and the freelist encoding are
untouched by that flag and untested by anything. The test that does clear it
is `use_partition_alloc_as_malloc=false`, which swaps the whole allocator for
Haiku's, and which the port already builds -- see the `malloc_dump_provider.cc`
note in `port-content.py`: that file is compiled only when PartitionAlloc is
not the malloc, and Haiku's missing `mallinfo()` is already handled there.
`base/allocator/allocator.gni` asserts that BRP cannot be used without
PartitionAlloc-Everywhere, so `enable_backup_ref_ptr_support = false` goes with
it; and the shim then has no dispatch to fall back to -- its non-PA default is
`allocator_shim_default_dispatch_to_glibc.cc`, which calls `__libc_malloc`,
and Haiku's libroot has no such symbol -- so `use_allocator_shim = false` goes
with it too. All three are one decision: do not use PartitionAlloc.
`out/haiku-arm64-nopa`, 40,030 edges after the first attempt failed at the
link on exactly that missing dispatch.

Both binaries went onto the transfer disk at once (`serve/reload-xfer-nopa.sh`
grows it from 700 MB to 1.4 GB), so the arms could be interleaved in one boot.
`serve/xpa.sh`, ten runs each against `repro2.html`:

	partitionalloc  .....X....   1 of 10
	libroot         ..........   0 of 10

That was read as "PartitionAlloc is not it" and it was wrong. The baseline had
moved from 4 of 10 to 1 of 10 between two runs of the same binary on the same
page, with a VM reboot the only thing in between, and a 1-in-10 control cannot
separate anything from anything. The same table rerun against x.com, which is
the heavier page, in the same boot, ten runs each interleaved:

	partitionalloc  .XXX.XX.XX   7 of 10
	libroot         ..........   0 of 10

and again, immediately, same boot, same script:

	partitionalloc  X.XXXXXX..   7 of 10
	libroot         ..........   0 of 10

**It is PartitionAlloc.** Fourteen of twenty against none of twenty, which
Fisher's exact test puts near 1e-5, and it is the first thing in three weeks
that has separated at all -- every other arm, including `--single-threaded`
and `dcheck_always_on`, only moved the rate around. The crashes are the usual
`Check failed: std::numeric_limits<int>::max() >= length_`, sometimes followed
by `Received signal 30 BUS_ADRALN 0x0`.

The build without it is a working browser, not merely a surviving one: x.com's
login card renders complete -- the X mark, the three provider buttons with
their glyphs, the terms text, the footer links -- and clicking "Email or
username" and typing `rainygirl` fills the field and turns Continue black.

`port/apply-haiku-port.sh` and `port/iterate.sh` now pass the three flags by
default. What the port gives up is PartitionAlloc's hardening (BackupRefPtr,
its guard pages and freelist checks) and its thread cache, so allocation is
slower and a use-after-free is no longer caught for free. That is the trade,
and it is worth taking until the actual defect inside PartitionAlloc's Haiku
platform layer is found.

Where to look for that defect, in the order the evidence supports:

- **`partition_alloc/page_allocator_internals_posix.h`**, which this port
  already patched once for `sys/syscall.h`. PartitionAlloc reserves its pools
  as large PROT_NONE mappings and then `mprotect`s pieces of them readable;
  whether Haiku's mmap honours a reservation of that size, and whether
  `mprotect` on part of one behaves, has never been checked.
- **The thread cache.** It is per-thread, it hands out and takes back slots
  without the central lock, and the crash needs more than one thread and
  disappears under any change of timing.
- **`partition_alloc_base/` platform code in general.** The port's own
  `port-feature-flags.py` records that PartitionAlloc keeps a third, separate
  copy of the platform detection, and that `PA_BUILDFLAG(IS_POSIX)` was 0
  until it was patched. Anything else that detection got wrong is still
  wrong.

The cheapest next measurement is `PA_BUILDFLAG(USE_PARTITION_COOKIE)`: build
with PartitionAlloc **and** cookies on, and see whether PartitionAlloc detects
the corruption itself and says where. That is a much smaller build than this
one and it turns "the allocator is at fault" into "the allocator says this
slot was overrun/double-freed at this size".

The lesson in the first table is worth as much as the finding in the second: a
null result measured against a weak control is not a null result. The note
under it said the control had no power and then drew a conclusion from it
anyway. When an arm comes out clean, check what the baseline was doing before
believing it.

### A local page that parses as hard as x.com does not crash (2026-09-22)

`serve/genjs.py` generates `repro.html`: eight `<script src>` bundles of about
800 kB each, 1,400 functions per bundle with unique identifiers and unique
object keys, seven of every eight never called so they are lazily skipped and
reparsed later, plus a driver that keeps calling `new Function()` and `eval()`
on source the process has not seen before. Served from the M4 over QEMU's user
network at `http://10.0.2.2:8000/repro.html`, so the bytes are identical every
run -- which x.com's are not, and that is why its baseline rate moved from
10/10 on 09-21 to 3/6 on 09-22 and why no flag can be bisected against it.

First run: **103,840 fresh parses in 50 seconds, no crash.** So raw parser
volume is not the trigger. What the page stops doing after its first few
seconds is the thing to look at: `new Function()` and `eval()` parse on the
main thread, and V8 only streams a script that is still arriving over the
network. `repro2.html` (`serve/gen2.py`) keeps four `<script src="gN.js?v=K">`
in flight for the whole run so background streaming parses never stop, which
is the shape of a real site's bundle load.

Ten runs of each, interleaved (`serve/xrep.sh`, 60 s limit):

	local  ....X..XX.    3 of 10 crashed
	x.com  .XXXXX.X.X    7 of 10 crashed

`repro2.html`, which keeps four `<script src="gN.js?v=K">` in flight for the
whole run so background streaming parses never stop, came out at **4 of 10**
in the run below. So the thing repro.html stopped doing after its first few
seconds was not the missing ingredient either; a local page sits at three or
four in ten whatever it parses and however.

**A page served from this machine does reproduce it.** That is the first time
this crash has been seen on anything whose bytes are known and repeatable, and
it retires the reason no flag could be bisected: x.com's rate moved from 10/10
to 3/6 to 7/10 across three days because the site does not serve the same
bundles twice, and nothing can be measured against a control that moves.

Two cautions. 3 of 10 against 7 of 10 does not separate (Fisher p is about
0.18), so this says the local page crashes, not that it crashes less. And 3 in
10 is a weak control in its own right -- an arm that comes out 0 of 10 against
it proves much less than one that comes out 0 of 10 against a 10 of 10
baseline. Strengthening the reproducer comes before using it, which is what
`repro2.html` is for.
