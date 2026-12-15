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
# The package is extracted, each file is written over the old one in place
# (so the old file keeps its attributes: the launcher's icon, type and
# signature) or added, the revision in .PackageInfo is set, and the package
# is created again with the old one's compression (zlib or zstd, bytes 18-19
# of the file; HPKG_COMPRESSION=zlib|zstd overrides it).
# Writes <out-dir>/<name>-<version>-<new-revision>-<arch>.hpkg.
#
# Needs Haiku's `package` tool: $PACKAGE_TOOL or `package` on PATH. On Haiku
# that keeps attributes on BFS. The Linux build of the tool keeps them only
# with the attribute emulation of the Haiku build tree it comes from, so run
# it inside that build container. Check the result with `package list -a`.
#
# That emulation keeps each file's attributes in a directory named after the
# file's inode number (<generated>/attributes/<inode>) and never removes one
# when the file goes. A file that later gets the same inode -- a new launcher
# script, a library extracted here -- silently carries the dead file's
# attributes into the package: an icon, a MIME type, the application
# signature. With HAIKU_ATTRIBUTES_DIR=<generated>/attributes the stale
# directories (inodes no file on that filesystem has any more) are removed
# first. The work directory must be on the same filesystem (TMPDIR).
set -eu

OLD=${1:?old hpkg}; REV=${2:?new revision}; OUT=${3:?out dir}; shift 3
[ $# -gt 0 ] || { echo "nothing to replace" >&2; exit 1; }
PKG=${PACKAGE_TOOL:-package}
case $REV in *[!0-9]*|'') echo "revision must be a number" >&2; exit 1 ;; esac

OLD=$(cd "$(dirname "$OLD")" && pwd)/$(basename "$OLD")
mkdir -p "$OUT"; OUT=$(cd "$OUT" && pwd)

if [ -n "${HAIKU_ATTRIBUTES_DIR:-}" ]; then
	A=$HAIKU_ATTRIBUTES_DIR
	[ -d "$A" ] || { echo "$A: no such directory" >&2; exit 1; }
	live=$(mktemp "${TMPDIR:-/tmp}/live-inodes.XXXXXX")
	find "$(df -P "$A" | awk 'NR == 2 {print $NF}')" -xdev -printf '%i\n' 2>/dev/null |
		sort -u > "$live"
	n=0
	for i in $(ls "$A" | grep -E '^[0-9]+$' | sort -u | comm -23 - "$live"); do
		rm -rf "${A:?}/$i"
		n=$((n + 1))
	done
	rm -f "$live"
	echo "removed $n stale attribute directories from $A" >&2
fi
W=$(mktemp -d "${TMPDIR:-/tmp}/replace-in-hpkg.XXXXXX")
trap 'rm -rf "$W"' EXIT
mkdir "$W/x"
(cd "$W/x" && "$PKG" extract "$OLD")

for m in "$@"; do
	dest=${m%%=*}; src=${m#*=}
	[ -f "$src" ] || { echo "$src: no such file" >&2; exit 1; }
	if [ -e "$W/x/$dest" ]; then
		cat "$src" > "$W/x/$dest"		# same node: attributes stay
	else
		mkdir -p "$(dirname "$W/x/$dest")"
		cp "$src" "$W/x/$dest"
	fi
	chmod 755 "$W/x/$dest"
done

info=$W/x/.PackageInfo
old_ver=$(sed -n 's/^version[[:space:]]*//p' "$info" | head -1)
new_ver=${old_ver%-*}-$REV
sed "s/^\(version[[:space:]]*\)$old_ver/\1$new_ver/" "$info" > "$W/PackageInfo"
grep -q "^version[[:space:]]*$new_ver\$" "$W/PackageInfo" || { echo "could not set the revision" >&2; exit 1; }
rm "$info"

case $(od -An -tx1 -j18 -N2 "$OLD" | tr -d ' \n') in
0002) z=zstd ;;
*) z=zlib ;;
esac
z=${HPKG_COMPRESSION:-$z}
name=$(sed -n 's/^name[[:space:]]*//p' "$W/PackageInfo" | head -1)
arch=$(sed -n 's/^architecture[[:space:]]*//p' "$W/PackageInfo" | head -1)
NEW=$OUT/$name-$new_ver-$arch.hpkg
rm -f "$NEW"
(cd "$W/x" && "$PKG" create -q -z $z -9 -i "$W/PackageInfo" "$NEW")
echo "$NEW ($z)"
