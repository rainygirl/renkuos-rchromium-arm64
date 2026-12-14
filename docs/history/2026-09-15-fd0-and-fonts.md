# fd 0, CJK fonts, Arabic and colour emoji

Moved verbatim from AGENTS.md on 2026-12-14.

## fd 0 closed under the browser: the intermittent naver crash (fixed 2026-09-15)

Symptom (2026-09-14/15 builds, single-process launcher, heavy pages): a few
seconds into news.naver.com,

    MessagePumpEpoll: unhandled poll revents 0x1000 on fd 0   (POLLNVAL)
    net_errors_posix.cc: Socket operation on non-socket
    platform_shared_memory_region_posix.cc: fcntl(0, F_GETFL) failed: Bad file descriptor
    FATAL base/types/expected_internal.h:310 Check failed: state_ == State::kValue

Root cause, caught with Haiku's strace (`strace -s -i -e
close,open,socket,socketpair,dup,dup2,create_pipe,accept -o log ./content_shell
...`; syscall names are given WITHOUT the `_kern_` prefix): 78 `close(0)` calls
in ~90 s, each from the thread that had just read
`/boot/system/settings/network/resolv.conf` and `hostname`, each paired with a
second `close(<stale number>)`. That is `res_nclose()` after `res_ninit()`.
Chromium memsets a `struct __res_state` to zero and calls `res_ninit()`;
glibc/BSD set `_vcsock` and `_u._ext.nssocks[]` to -1 there, Haiku's libbind
copy does not, and its `res_nclose()` closes every slot that is not -1 -- so
fd 0 (stdin) goes first, and afterwards whichever descriptor was most recently
handed out as 0 (a net socket, then a shared-memory file) is closed under its
owner. Two callers:
- `net/dns/dns_reloader.cc` (`DnsReloader`, per getaddrinfo call, per thread:
  `res_nclose`+`res_ninit` on every resolver-generation change) -- now
  compiled out on Haiku (`USE_RES_NINIT` excludes `IS_HAIKU`), as it already
  is on Android/Apple/Fuchsia; Haiku's libnetwork keeps its own state.
- `net/dns/public/scoped_res_state.cc` (`ScopedResState`, every DNS config
  read) -- on Haiku the destructor sets `_vcsock` and all `nssocks[]` to -1
  before `res_nclose()`; the state never sent a query so nothing leaks.
Both edits are in `port/port-net.py`. This also explains why earlier runs of
the same binary sometimes survived: the race is between the resolver's stray
close and whoever currently owns fd 0.

## CJK text and the font manager (fixed 2026-09-15)

Korean (and any CJK) text rendered as boxes wherever the page's first-choice
family lacked the glyph -- naver's nav happened to resolve straight to the
system Noto Sans CJK KR, its headlines did not. Cause: Chromium's Haiku font
manager was Skia's `SkFontMgr_New_Custom_Directory("/boot/system/data/fonts")`
and `SkFontMgr_Custom::onMatchFamilyStyleCharacter()` is literally
`return nullptr;`, so Blink's per-character fallback
(`font_cache_haiku.cc` -> `MatchFamilyStyleCharacter`) never found anything.
Its default family was also "whatever the scanner met first" (none of Skia's
defaults "Arial", "Verdana", ... exist on Haiku).

Fix, in `skia/ext/font_utils.cc` (now recorded as
`port/files/skia/ext/font_utils.cc`; this file, `skia/BUILD.gn`'s Haiku
directory-manager block and
`third_party/blink/renderer/platform/fonts/haiku/font_cache_haiku.cc` had
only existed in the container tree before -- the latter two are still
unrecorded drift): `HaikuFontMgr` wraps one `SkFontMgr_Custom` per font
directory, in priority order
`<exe dir>/fonts`, `/boot/system/data/fonts`, `/boot/system/non-packaged/data/fonts`,
`~/config/non-packaged/data/fonts`, `~/config/data/fonts`, and implements
`onMatchFamilyStyleCharacter`: try the requested family, then the Noto Sans
CJK regional face for the request's BCP 47 tags (ko -> KR, ja -> JP,
zh-Hant/TW -> TC, zh-HK/MO -> HK, other zh -> SC), then any CJK face, then
every other family, each tested with `SkTypeface::unicharToGlyph() != 0`.
`onLegacyMakeTypeface` falls back to "Noto Sans" before the scanner's first
family. Web fonts (`makeFromStream` & co.) delegate to the first directory
manager; all of them share the FreeType scanner.

Bundled fonts: the release tarball carries `fonts/NotoSansCJK-Regular.ttc` and
`fonts/NotoSansCJK-Bold.ttc` (Noto CJK OTCs from github.com/notofonts/noto-cjk,
`Sans/OTC/`, 10 faces each: Sans + Mono for JP/KR/SC/TC/HK; ~19-20 MB apiece)
plus `fonts/LICENSE-NotoSansCJK.txt` (SIL OFL 1.1). The RENKU image only ships
`NotoSansCJKkr-{Regular,Bold}.otf`, so JP/SC/TC glyph variants come from the
bundle. `packaging/make-release-tarball.sh` requires the three files.

## Arabic and colour emoji (added 2026-10-26)

A Renku nightly has no Arabic or emoji font, so both rendered as boxes.
`packaging/fetch-fonts.sh <dist>/fonts` (run by build-x64.sh's dist step)
now fetches every bundled font from pinned tags, checks SHA-256 sums and
caches them in `~/.cache/rchromium-fonts`: the CJK OTCs above (noto-cjk
`Sans2.004`, byte-identical to the old release tarball's),
`NotoSansArabic-{Regular,Bold}.ttf` (notofonts/arabic `NotoSansArabic-v2.013`,
hinted static) and `Noto-COLRv1.ttf` (googlefonts/noto-emoji `v2.051`), each
with its OFL 1.1 licence as `LICENSE-<family>.txt`.

Arabic needs no code: per-character fallback's last pass finds Noto Sans
Arabic, and `<app>/fonts` is scanned first. Emoji did: Chromium's FreeType is
built without `TT_CONFIG_OPTION_COLOR_LAYERS` and `FT_CONFIG_OPTION_USE_PNG`,
so neither COLRv1 nor CBDT draws through the FreeType scanner (Linux avoids
this by scanning with Fontations). `HaikuFontMgr` therefore reopens the
"Noto Color Emoji" family's file with `SkTypeface_Make_Fontations`, drops the
FreeType copy from its family list, answers `matchFamily("Noto Color Emoji")`
with it, returns it first when the request carries Blink's `und-Zsye` tag
(emoji presentation), and uses it as the very last fallback otherwise.
