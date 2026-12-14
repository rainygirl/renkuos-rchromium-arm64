#!/usr/bin/env python3
"""Out of memory: exit with a code the browser can recognise, not a crash.

When an allocation fails for good, every path -- base::TerminateBecause-
OutOfMemory, the new handler, PartitionAlloc itself -- ends in
partition_alloc::internal::OnNoMemoryInternal(), which off Windows is
PA_IMMEDIATE_CRASH(): a brk, SIGILL on Haiku. The browser then sees a renderer
that crashed like any other, and the page just stays white: the user is never
told that memory ran out, which is the one thing they could act on.

On Haiku the handler now writes one line to stderr (write(2) only -- nothing
may allocate here) and _exit()s with 79, and GetTerminationStatus() reports
that exit code as TERMINATION_STATUS_OOM. The shell then shows its
out-of-memory notice (shell_platform_delegate_haiku.cc's OutOfMemoryObserver).

79 is otherwise unused by Chromium on POSIX; the two edits must agree on it.

Usage: port-oom-exit.py <chromium src>. Idempotent.
"""
import sys

src = sys.argv[1]
MARK = "RCH oom exit"


def patch(path, old, new):
    full = "%s/%s" % (src, path)
    s = open(full).read()
    if MARK in s:
        print("  %s: already applied" % path)
        return
    n = s.count(old)
    if n != 1:
        print("  %s: DRIFTED (%r found %d times)" % (path, old[:60], n))
        sys.exit(1)
    open(full, "w").write(s.replace(old, new, 1))
    print("  %s: patched" % path)


OOM = "base/allocator/partition_allocator/src/partition_alloc/oom.cc"

patch(OOM,
      "#include \"partition_alloc/partition_alloc_base/immediate_crash.h\"\n",
      "#include \"partition_alloc/partition_alloc_base/immediate_crash.h\"\n"
      "\n"
      "#if defined(__HAIKU__)\n"
      "#include <unistd.h>  // RCH oom exit\n"
      "#endif\n")

# The include above carries the marker, so the second edit to the same file
# goes through a plain replacement.
full = "%s/%s" % (src, OOM)
s = open(full).read()
old = ("  // address, which is particularly an issue on Android.\n"
       "  PA_IMMEDIATE_CRASH();\n")
new = ("  // address, which is particularly an issue on Android.\n"
       "#if defined(__HAIKU__)\n"
       "  // RCH oom exit: exit with a code the browser reports as\n"
       "  // TERMINATION_STATUS_OOM (base/process/kill_posix.cc), so it can say\n"
       "  // that memory ran out instead of leaving a white page.\n"
       "  static const char kMessage[] = \"Out of memory: exiting\\n\";\n"
       "  (void)!write(STDERR_FILENO, kMessage, sizeof(kMessage) - 1);\n"
       "  _exit(79);\n"
       "#endif\n"
       "  PA_IMMEDIATE_CRASH();\n")
if new in s:
    print("  %s: exit already applied" % OOM)
elif s.count(old) == 1:
    open(full, "w").write(s.replace(old, new, 1))
    print("  %s: exit patched" % OOM)
else:
    print("  %s: DRIFTED (crash site)" % OOM)
    sys.exit(1)

patch("base/process/kill_posix.cc",
      "  if (WIFEXITED(status) && WEXITSTATUS(status) != 0) {\n"
      "    return TERMINATION_STATUS_ABNORMAL_TERMINATION;\n",
      "#if BUILDFLAG(IS_HAIKU)\n"
      "  // RCH oom exit: partition_alloc's OOM handler exits with 79 on Haiku.\n"
      "  if (WIFEXITED(status) && WEXITSTATUS(status) == 79) {\n"
      "    return TERMINATION_STATUS_OOM;\n"
      "  }\n"
      "#endif\n"
      "  if (WIFEXITED(status) && WEXITSTATUS(status) != 0) {\n"
      "    return TERMINATION_STATUS_ABNORMAL_TERMINATION;\n")
