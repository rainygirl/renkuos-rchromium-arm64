#!/usr/bin/env python3
"""--disk-cache-size=<bytes>: cap the HTTP cache and the code cache.

Chrome reads --disk-cache-size in chrome/; content_shell never did, so both
caches took disk_cache::PreferredCacheSize()'s share of the free space (up to
320 MB for the HTTP cache, more for the code cache). The launcher picks a cap
from the free space on the profile's volume (README, "Disk use") and passes
it; this makes the shell honour it, for the HTTP cache (NetworkContextParams.
http_cache_max_size) and the generated code cache, as Chrome does. Without
the switch, or with 0, the old automatic sizes stay.

Usage: port-shell-disk-cache.py <chromium src>. Idempotent. After
port-shell-profile.py, whose cache directory it anchors next to.
"""
import sys

src = sys.argv[1]
path = "%s/content/shell/browser/shell_content_browser_client.cc" % src
MARK = "RCH disk cache size"
s = open(path).read()
if MARK in s:
    print("  shell_content_browser_client.cc: disk cache size already applied")
    raise SystemExit

helper_anchor = ("GeneratedCodeCacheSettings\n"
                 "ShellContentBrowserClient::GetGeneratedCodeCacheSettings(\n")
helper = ("// RCH disk cache size: --disk-cache-size=<bytes>, as in Chrome; 0 when\n"
          "// absent, which lets disk_cache pick from the free space.\n"
          "static int RchDiskCacheSize() {\n"
          "  int size = 0;\n"
          "  if (!base::StringToInt(\n"
          "          base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII(\n"
          "              \"disk-cache-size\"),\n"
          "          &size) ||\n"
          "      size < 0) {\n"
          "    size = 0;\n"
          "  }\n"
          "  return size;\n"
          "}\n"
          "\n")
code_old = "  return GeneratedCodeCacheSettings(true, 0, context->GetPath());\n"
code_new = ("  return GeneratedCodeCacheSettings(true, RchDiskCacheSize(),\n"
            "                                    context->GetPath());\n")
http_old = ("    context_params->file_paths->http_cache_directory =\n"
            "        profile.Append(FILE_PATH_LITERAL(\"Cache\"));\n"
            "  }\n")
http_new = (http_old +
            "  context_params->http_cache_max_size = RchDiskCacheSize();\n")

for old, what in ((helper_anchor, "code cache settings"),
                  (code_old, "code cache size"),
                  (http_old, "http cache directory (port-shell-profile.py)")):
    if s.count(old) != 1:
        print("  shell_content_browser_client.cc: DRIFTED (%s, %d)" %
              (what, s.count(old)))
        sys.exit(1)
s = s.replace(helper_anchor, helper + helper_anchor, 1)
s = s.replace(code_old, code_new, 1)
s = s.replace(http_old, http_new, 1)
open(path, "w").write(s)
print("  shell_content_browser_client.cc: --disk-cache-size honoured")
