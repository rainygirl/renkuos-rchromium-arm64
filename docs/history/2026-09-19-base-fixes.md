# Backtraces, thread stacks, thread names and the wake-up socket (2026-09-19 to 2026-09-20)

Moved verbatim from AGENTS.md on 2026-12-14.

## Backtraces on Haiku (added 2026-09-19)

Every crash used to print `[end of stack trace]` with nothing above it, which
is why the bugs below took so long to find. `stack_trace_posix.cc` looks for
`<execinfo.h>`, which on Haiku is the HaikuPorts libexecinfo package rather
than part of the base system, so `HAVE_BACKTRACE` stayed unset and
`CollectStackTrace()` returned zero frames.

Nothing extra is needed: the build emits `.eh_frame` and libc++abi already
links an unwinder, so `_Unwind_Backtrace` walks the stack.
`port/files/base/debug/unwind_backtrace_haiku.h` does that and also prints the
image map -- a Haiku executable is ET_DYN, so a bare runtime address cannot be
handed to `addr2line` without knowing where its image was mapped. Subtract the
image base from the printed address and run
`aarch64-unknown-haiku-addr2line -Cfpie content_shell <offset>`.

**The unwinder cannot walk through a Haiku signal frame.** For a SIGSEGV the
trace stops at the handler and says nothing useful. What does say something is
`elr` (the faulting PC) and `lr` from `struct vregs`
(`headers/posix/arch/arm64/signal.h`), which the handler now prints as
`[haiku] elr=... lr=...`. That is what located the null dereference in the
media capture factory; the backtrace alone never would have.

`<ucontext.h>` does not exist on Haiku -- `<signal.h>` declares `ucontext_t`
and the arm64 `mcontext_t`.

## Thread stacks: 256 kB is not enough (fixed 2026-09-19)

Haiku gives the main thread 64 MB (`USER_MAIN_THREAD_STACK_SIZE`) and every
other thread 256 kB (`USER_STACK_SIZE`, `64 * B_PAGE_SIZE`). Chromium and V8
are written against the glibc default of 8 MB; V8 in particular sets its own
stack limit from `--stack-size`, which defaults to about 1 MB, so the
interpreter recurses past the end of a 256 kB stack long before its own guard
fires.

Chromium already fills this hook in for the platforms whose default is too
small -- `platform_thread_apple.mm` returns 8 MB because macOS gives 512 kB,
and iOS asks for 1 MB. This port left `GetDefaultThreadStackSize()` returning
0, which means "keep the platform default". It now returns 8 MB.

The x86 port had the identical hole; see its
`0090-give-non-main-threads-a-usable-stack-on-haiku.patch`, where the symptom
was unmistakable -- a Haiku crash report full of
`Builtins_InterpreterEntryTrampoline` frames ending in "Frame memory:
Unavailable (Bad address)".

## Thread names were never set (fixed 2026-09-19)

`PlatformThreadBase::SetName` skipped `rename_thread` for the main thread, as
Linux does, but tested `thread_info::team == getpid()`. That is the team id,
which is the same for every thread in the team, so *no* thread was ever
renamed and `top`, `ps` and the crash reporter showed them all alike. Haiku
gives a team the id of its main thread, so comparing the thread id against
`getpid()` is the test that was meant.

## The wake-up socket was never drained (fixed 2026-09-20)

Haiku has no `eventfd`, so the shim uses a UDP socket connected to itself
(`port/files/base/message_loop/epoll_shim_haiku.h`). A real eventfd is a
counter: `ScheduleWork()` bumps it, and the single `read()` in
`MessagePumpEpoll::HandleWakeUp()` empties it, after which the descriptor is
no longer readable. The socket is a queue instead -- every `ScheduleWork()`
leaves its own 8-byte datagram -- so one read removed one datagram and any
backlog kept `poll()` returning immediately. That is what had a renderer
thread burning a full core with nothing rendering.

The shim's comment said spurious wake-ups were fine, and they are; what is
not fine is waking until the queue happens to empty. `HandleWakeUp()` now
drains to EAGAIN on Haiku.

Fixing this did not change the V8 corruption below.
