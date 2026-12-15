#!/usr/bin/env python3
"""Memory pressure on Haiku, and the means to discard a page.

Chromium on Haiku had no memory pressure monitor: CreateMemoryPressureMonitor()
in browser_main_loop.cc made one only on Apple, Windows, Fuchsia, Linux,
ChromeOS and Android, and CreateDefaultSystemEvaluator() had no Haiku case, so
no MemoryPressureListener ever heard a level. This adds:

- components/memory_pressure/system_memory_pressure_evaluator_haiku.{h,cc}
  (in port/files/): polls get_system_info() every 5 s and votes MODERATE or
  CRITICAL below a share of RAM (--rch-memory-pressure=<moderate>,<critical>,
  percent; default 25,12; "off" turns it off). Wired into the component's
  BUILD.gn and returned from CreateDefaultSystemEvaluator().
- IS_HAIKU in CreateMemoryPressureMonitor()'s platform list.
- IS_HAIKU in RenderProcessHostImpl::OnMemoryPressure(), which forwards the
  level to the renderer only on Android and CastOS: the renderers are where
  the memory is, and they purge Blink's caches and collect V8 garbage on it.
- No madvise(MADV_FREE) in DiscardableSharedMemory::Purge() on Haiku. The
  kernel's discard_area_range() (vm.cpp) returns early, with the area's
  cache still locked, for a cache that is not private anonymous memory --
  which a shared memory mapping never is -- so the next munmap() of that
  range panics: "_mutex_lock(): double lock" in
  wait_if_address_range_is_wired(). The browser purges discardable segments
  on CRITICAL pressure and then unmaps them, so with the evaluator above the
  first critical level took the whole system into the kernel debugger
  (reproduced on arm64 hrev60072+578 with a 20-line shm_open/MADV_FREE/
  munmap program). The kernel never discards such pages anyway, so skipping
  the call loses nothing; the memory goes when the segment is unmapped.
- features::kWebContentsDiscard on by default on Haiku (it is off outside
  Android, and WebContents::Discard() is NOTREACHED() without it). The shell
  calls it (shell_platform_delegate_haiku.cc, ShellDiscarder).

Usage: port-memory-pressure.py <chromium src>. Idempotent.
"""
import sys

src = sys.argv[1]
MARK = "RCH memory pressure"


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


patch("components/memory_pressure/BUILD.gn",
      "  if (is_apple) {\n"
      "    sources += [\n"
      "      \"system_memory_pressure_evaluator_mac.cc\",\n",
      "  # RCH memory pressure: Haiku polls get_system_info().\n"
      "  if (is_haiku) {\n"
      "    sources += [\n"
      "      \"system_memory_pressure_evaluator_haiku.cc\",\n"
      "      \"system_memory_pressure_evaluator_haiku.h\",\n"
      "    ]\n"
      "  }\n"
      "\n"
      "  if (is_apple) {\n"
      "    sources += [\n"
      "      \"system_memory_pressure_evaluator_mac.cc\",\n")

# Two edits to one file: the include carries the marker, so the second goes
# through a plain replacement.
EVAL = "components/memory_pressure/system_memory_pressure_evaluator.cc"
patch(EVAL,
      "#elif BUILDFLAG(IS_WIN)\n"
      "#include \"components/memory_pressure/system_memory_pressure_evaluator_win.h\"\n"
      "#endif\n",
      "#elif BUILDFLAG(IS_WIN)\n"
      "#include \"components/memory_pressure/system_memory_pressure_evaluator_win.h\"\n"
      "#elif BUILDFLAG(IS_HAIKU)  // RCH memory pressure\n"
      "#include \"components/memory_pressure/system_memory_pressure_evaluator_haiku.h\"\n"
      "#endif\n")
full = "%s/%s" % (src, EVAL)
s = open(full).read()
old = ("  return evaluator;\n"
       "#else\n")
new = ("  return evaluator;\n"
       "#elif BUILDFLAG(IS_HAIKU)\n"
       "  return memory_pressure::haiku::SystemMemoryPressureEvaluator::\n"
       "      CreateFromCommandLine(monitor->CreateVoter());\n"
       "#else\n")
if new in s:
    print("  %s: Haiku evaluator already returned" % EVAL)
elif s.count(old) == 1:
    open(full, "w").write(s.replace(old, new, 1))
    print("  %s: returns the Haiku evaluator" % EVAL)
else:
    print("  %s: DRIFTED (CreateDefaultSystemEvaluator)" % EVAL)
    sys.exit(1)

patch("content/browser/browser_main_loop.cc",
      "#if BUILDFLAG(IS_APPLE) || BUILDFLAG(IS_WIN) || BUILDFLAG(IS_FUCHSIA) || \\\n"
      "    BUILDFLAG(IS_LINUX) || BUILDFLAG(IS_CHROMEOS) || BUILDFLAG(IS_ANDROID)\n"
      "  monitor =\n",
      "// RCH memory pressure: and Haiku.\n"
      "#if BUILDFLAG(IS_APPLE) || BUILDFLAG(IS_WIN) || BUILDFLAG(IS_FUCHSIA) || \\\n"
      "    BUILDFLAG(IS_LINUX) || BUILDFLAG(IS_CHROMEOS) || BUILDFLAG(IS_ANDROID) || \\\n"
      "    BUILDFLAG(IS_HAIKU)\n"
      "  monitor =\n")

patch("content/browser/renderer_host/render_process_host_impl.cc",
      "#if BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_CASTOS)\n"
      "  child_process_->OnMemoryPressure(memory_pressure_level);\n",
      "// RCH memory pressure: Haiku's renderers purge on it too.\n"
      "#if BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_CASTOS) || BUILDFLAG(IS_HAIKU)\n"
      "  child_process_->OnMemoryPressure(memory_pressure_level);\n")

patch("content/public/common/content_features.cc",
      "BASE_FEATURE(kWebContentsDiscard,\n"
      "#if BUILDFLAG(IS_ANDROID)\n",
      "// RCH memory pressure: the Haiku shell discards background windows.\n"
      "BASE_FEATURE(kWebContentsDiscard,\n"
      "#if BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_HAIKU)\n")

patch("base/memory/discardable_shared_memory.cc",
      "#if BUILDFLAG(IS_POSIX)\n"
      "// Linux and Android provide MADV_REMOVE which is preferred as it has a\n",
      "// RCH memory pressure: not on Haiku, whose kernel leaves the cache of a\n"
      "// shared mapping locked after MADV_FREE, so that the segment's munmap()\n"
      "// then panics (port-memory-pressure.py).\n"
      "#if BUILDFLAG(IS_POSIX) && !BUILDFLAG(IS_HAIKU)\n"
      "// Linux and Android provide MADV_REMOVE which is preferred as it has a\n")
