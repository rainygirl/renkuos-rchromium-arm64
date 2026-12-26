#!/bin/sh
#
# Makes the next revision of a published package with some files replaced or
# added, without rebuilding anything: the launcher scripts, for example.
#
# Usage:
#   packaging/replace-in-hpkg.sh <old.hpkg> <new-revision> <out-dir> \
#       <path-in-package>=<file>...
#
#   packaging/replace-in-hpkg.sh rchromium-154.0.8036.0-33-arm64.hpkg 34 out \
#       "apps/RChromium/R Chromium=packaging/rchromium-launcher.sh" \
#       "apps/RChromium/update-check.sh=packaging/update-check.sh" \
#       "apps/RChromium/memory-watch.sh=packaging/memory-watch.sh"
#
# The package is extracted, each file is written over the old one or added,
# every file attribute is dropped and the launcher's are set again (see
# below), the revision in .PackageInfo is set, and the package is created
# again: zlib for arm64, otherwise with the old one's compression (zlib or
# zstd, bytes 18-19 of the file); HPKG_COMPRESSION=zlib|zstd overrides it.
# Writes <out-dir>/<name>-<version>-<new-revision>-<arch>.hpkg.
#
# The only file attributes the package gets are the launcher's
# (apps/RChromium/R Chromium): BEOS:TYPE text/x-shellscript, BEOS:APP_SIG
# application/x-vnd.rainygirl-RChromium and BEOS:ICON from
# apps/RChromium/rchromium.hvif, as packaging/x86_64/make-hpkg.sh sets them.
# Whatever else the old package carried is not passed on: -35 still had
# SYS:PACKAGE attributes of an installed rchromium_x86 on a dozen files, and
# a font with the launcher's type, signature and icon.
#
# "Open in R Chromium" (apps/RChromium/Open in R Chromium, packaging/opener/),
# when the package has it, gets the ELF application type, its own signature
# (application/x-vnd.rainygirl-RChromium-open) and the launcher's icon.
#
# rchromium_x86 (renkuos-rchromium-x86, 32-bit x86) is laid out differently:
# its launcher is apps/RChromium/rchromium.sh, which gets those three, and
# apps/RChromium/R Chromium is the browser itself, which keeps its icon and
# its own signature (application/x-vnd.rchromium-native, from its resources)
# with the ELF application type: six attributes in all.
#
# Needs Haiku's `package` and `addattr`. On Haiku they are the system's
# (PACKAGE_TOOL overrides `package`). Elsewhere, run it in the RenkuOS build
# container: GENERATED (default /root/renku-arm64-work/generated.arm64) is
# the build tree whose Linux builds of the tools are used. Those keep
# attributes in the tree's attribute emulation,
# <generated>/attributes/<inode>/, which never forgets a deleted file's
# attributes: a new file with a reused inode would carry them into the
# package. So the tools run here with a private copy of their libraries whose
# emulation uses an empty directory of this run; the build tree's database is
# neither read nor changed. Check the result with `package list -a`.
set -eu

OLD=${1:?old hpkg}; REV=${2:?new revision}; OUT=${3:?out dir}; shift 3
[ $# -gt 0 ] || { echo "nothing to replace" >&2; exit 1; }
case $REV in *[!0-9]*|'') echo "revision must be a number" >&2; exit 1 ;; esac

OLD=$(cd "$(dirname "$OLD")" && pwd)/$(basename "$OLD")
mkdir -p "$OUT"; OUT=$(cd "$OUT" && pwd)

W=$(mktemp -d /tmp/replace-in-hpkg.XXXXXX)
trap 'rm -rf "$W"' EXIT
mkdir "$W/x"
if [ "$(uname -s)" = Haiku ]; then
	PKG=${PACKAGE_TOOL:-package}; ADDATTR=addattr
	drop_attributes() { find "$W/x" -exec rmattr -P -p '*' {} + 2>/dev/null || true; }
else
	G=${GENERATED:-/root/renku-arm64-work/generated.arm64}
	T=$G/objects/linux/arm64/release/tools
	PKG=${PACKAGE_TOOL:-$T/package/package}; ADDATTR=$T/addattr/addattr
	[ -x "$ADDATTR" ] || ADDATTR=$T/addattr
	mkdir "$W/lib" && cp "$G"/objects/linux/lib/*.so "$W/lib/"
	# The library has the database's path built in, and its length: the new
	# path must be as long.
	old=$(grep -ao '/[[:alnum:]/._-]*/attributes' "$W/lib/libroot_build.so" | head -1)
	new="$W/a"; while [ ${#new} -lt ${#old} ]; do new="${new}a"; done
	[ -n "$old" ] && [ ${#new} -eq ${#old} ] || { echo "cannot redirect $old" >&2; exit 1; }
	OLD_DB=$old NEW_DB=$new perl -0777 -pi -e 's/\Q$ENV{OLD_DB}\E\0/$ENV{NEW_DB}\0/' "$W/lib/libroot_build.so"
	grep -q "$new" "$W/lib/libroot_build.so" && mkdir "$new"
	export LD_LIBRARY_PATH=$W/lib
	drop_attributes() { find "$new" -mindepth 1 -delete; }
fi
(cd "$W/x" && "$PKG" extract "$OLD")

for m in "$@"; do
	dest=${m%%=*}; src=${m#*=}
	[ -f "$src" ] || { echo "$src: no such file" >&2; exit 1; }
	# a file written over keeps its mode; a new one is 755, or 644 under
	# documentation/
	if [ -e "$W/x/$dest" ]; then
		cat "$src" > "$W/x/$dest"
	else
		mkdir -p "$(dirname "$W/x/$dest")"
		cp "$src" "$W/x/$dest"
		case $dest in
		documentation/*) chmod 644 "$W/x/$dest" ;;
		*) chmod 755 "$W/x/$dest" ;;
		esac
	fi
done

drop_attributes
A=$W/x/apps/RChromium
case $(sed -n 's/^name[[:space:]]*//p' "$W/x/.PackageInfo" | head -1) in
rchromium_x86) L=$A/rchromium.sh; B="$A/R Chromium"; expect=6 ;;
*) L="$A/R Chromium"; B=; expect=3 ;;
esac
[ -f "$L" ] && [ -f "$A/rchromium.hvif" ] || { echo "no launcher or icon in the package" >&2; exit 1; }
"$ADDATTR" -t mime BEOS:TYPE text/x-shellscript "$L"
"$ADDATTR" -t mime BEOS:APP_SIG application/x-vnd.rainygirl-RChromium "$L"
"$ADDATTR" -f "$A/rchromium.hvif" -c VICN BEOS:ICON "$L"
if [ -n "$B" ]; then
	[ -f "$B" ] || { echo "no browser binary in the package" >&2; exit 1; }
	"$ADDATTR" -t mime BEOS:TYPE application/x-vnd.Be-elfexecutable "$B"
	"$ADDATTR" -t mime BEOS:APP_SIG application/x-vnd.rchromium-native "$B"
	"$ADDATTR" -f "$A/rchromium.hvif" -c VICN BEOS:ICON "$B"
fi
# "Open in R Chromium" (packaging/opener/), when the package has it: an
# application of its own, the preferred application of text/html while R
# Chromium is the default browser.
O="$A/Open in R Chromium"
if [ -f "$O" ]; then
	"$ADDATTR" -t mime BEOS:TYPE application/x-vnd.Be-elfexecutable "$O"
	"$ADDATTR" -t mime BEOS:APP_SIG application/x-vnd.rainygirl-RChromium-open "$O"
	"$ADDATTR" -f "$A/rchromium.hvif" -c VICN BEOS:ICON "$O"
	expect=$((expect + 3))
fi

info=$W/x/.PackageInfo
old_ver=$(sed -n 's/^version[[:space:]]*//p' "$info" | head -1)
new_ver=${old_ver%-*}-$REV
sed "s/^\(version[[:space:]]*\)$old_ver/\1$new_ver/" "$info" > "$W/PackageInfo"
grep -q "^version[[:space:]]*$new_ver\$" "$W/PackageInfo" || { echo "could not set the revision" >&2; exit 1; }
rm "$info"

name=$(sed -n 's/^name[[:space:]]*//p' "$W/PackageInfo" | head -1)
arch=$(sed -n 's/^architecture[[:space:]]*//p' "$W/PackageInfo" | head -1)
# arm64 packages are zlib-compressed (a zstd heap once installed empty on the
# arm64 kernel); others keep the old package's compression.
case $arch:$(od -An -tx1 -j18 -N2 "$OLD" | tr -d ' \n') in
arm64:*) z=zlib ;;
*:0002) z=zstd ;;
*) z=zlib ;;
esac
z=${HPKG_COMPRESSION:-$z}
NEW=$OUT/$name-$new_ver-$arch.hpkg
rm -f "$NEW"
(cd "$W/x" && "$PKG" create -q -z $z -9 -i "$W/PackageInfo" "$NEW")
# the launcher's three attributes (and rchromium_x86's binary's three, and
# the opener's three) and nothing else
attrs=$("$PKG" list -a "$NEW" | grep -c '^ *<' || true)
[ "$attrs" = $expect ] || { echo "$NEW: $attrs file attributes, $expect expected" >&2; "$PKG" list -a "$NEW" | grep -B1 '^ *<' >&2; exit 1; }
echo "$NEW ($z)"
