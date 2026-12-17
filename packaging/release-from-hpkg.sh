#!/bin/bash
#
# Makes a GitHub release from the published packages, so that the release
# and the package repository hold the same build.
#
# Usage:
#   packaging/release-from-hpkg.sh [--dry-run] [--notes FILE] [--title TEXT]
#       [--repo-url URL] [--out DIR] TAG rchromium-<ver>-<rev>-<arch>.hpkg...
#
# For each hpkg (arm64 and/or x86_64):
#   1. if --repo-url is given, checks that the package served at
#      <URL>/<arch>/packages/<file> is the same file (sha256);
#   2. extracts it and lays apps/RChromium out as install.py expects
#      (content_shell is the binary, no launcher, no bin/ directory);
#   3. packs rchromium-<arch>.tar.gz with packaging/make-release-tarball.sh
#      (arm64) or packaging/x86_64/make-release-tarball.sh (x86_64).
# Then creates release TAG with the tarballs, their .sha256 files and the
# hpkgs (or replaces those assets if TAG exists). install.py downloads
# releases/latest/download/rchromium-arm64.tar.gz, so one release carries
# every architecture.
#
# Extracting needs Haiku's `package` tool: $PACKAGE_TOOL if set, `package` on
# PATH, or the host build of it inside the docker container $PACKAGE_DOCKER
# (path $PACKAGE_DOCKER_TOOL). --dry-run builds everything and prints the
# gh command without running it; --out DIR keeps the tarballs there.
set -euo pipefail

HERE=$(cd "$(dirname "$0")/.." && pwd)
DRY=0; NOTES=; TITLE=; REPO_URL=; OUT=
while [ $# -gt 0 ]; do
	case "$1" in
	--dry-run) DRY=1; shift ;;
	--notes) NOTES=$2; shift 2 ;;
	--title) TITLE=$2; shift 2 ;;
	--repo-url) REPO_URL=${2%/}; shift 2 ;;
	--out) OUT=$2; shift 2 ;;
	-h|--help) sed -n '2,30p' "$0"; exit 0 ;;
	*) break ;;
	esac
done
TAG=${1:?tag (e.g. v154.0.8036.0-33)}; shift
[ $# -gt 0 ] || { echo "no hpkg given" >&2; exit 1; }

W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT

extract() {	# hpkg dest-dir
	if [ -n "${PACKAGE_TOOL:-}" ] || command -v package >/dev/null 2>&1; then
		(cd "$2" && "${PACKAGE_TOOL:-package}" extract "$1")
	else
		local c=${PACKAGE_DOCKER:?set PACKAGE_TOOL, put package on PATH, or set PACKAGE_DOCKER and PACKAGE_DOCKER_TOOL}
		local t=${PACKAGE_DOCKER_TOOL:?path of the package tool inside $c}
		local d=/tmp/release-from-hpkg.$$
		docker exec "$c" rm -rf "$d"
		docker exec "$c" mkdir -p "$d/x"
		docker cp "$1" "$c:$d/p.hpkg" >/dev/null
		# The Linux build of `package` files the attributes of what it
		# extracts in its build tree's attribute emulation, by inode number,
		# where they outlive the files and turn up on whatever file gets the
		# inode next (in packages made there later). So it runs with a copy
		# of its libraries whose emulation uses an empty directory of this
		# run (the path in libroot_build.so swapped for one as long).
		docker exec -i "$c" sh -s "$(dirname "$t")/../../../../lib" "$d" <<'EOS'
set -e
mkdir "$2/lib" && cp "$1"/*.so "$2/lib/"
old=$(grep -ao '/[[:alnum:]/._-]*/attributes' "$2/lib/libroot_build.so" | head -1)
new="$2/a"; while [ ${#new} -lt ${#old} ]; do new="${new}a"; done
[ -n "$old" ] && [ ${#new} -eq ${#old} ] || { echo "cannot redirect $old" >&2; exit 1; }
OLD=$old NEW=$new perl -0777 -pi -e 's/\Q$ENV{OLD}\E\0/$ENV{NEW}\0/' "$2/lib/libroot_build.so"
grep -q "$new" "$2/lib/libroot_build.so" && mkdir "$new"
EOS
		docker exec "$c" sh -c "cd $d/x && LD_LIBRARY_PATH=$d/lib $t extract ../p.hpkg"
		docker cp "$c:$d/x/." "$2/" >/dev/null
		docker exec "$c" rm -rf "$d"
	fi
}

ASSETS=()
for hpkg in "$@"; do
	hpkg=$(cd "$(dirname "$hpkg")" && pwd)/$(basename "$hpkg")
	f=$(basename "$hpkg")
	case "$f" in
	rchromium-*-arm64.hpkg) arch=arm64; mk="$HERE/packaging/make-release-tarball.sh" ;;
	rchromium-*-x86_64.hpkg) arch=x86_64; mk="$HERE/packaging/x86_64/make-release-tarball.sh" ;;
	*) echo "$f: expected rchromium-<ver>-<rev>-arm64|x86_64.hpkg" >&2; exit 1 ;;
	esac
	sum=$(shasum -a 256 "$hpkg" | cut -d' ' -f1)
	if [ -n "$REPO_URL" ]; then
		pub=$(curl -sfL "$REPO_URL/$arch/packages/$f" | shasum -a 256 | cut -d' ' -f1)
		[ "$pub" = "$sum" ] || { echo "$f: not the file served at $REPO_URL/$arch/packages/" >&2; exit 1; }
		echo "$f: same as the published package"
	fi

	x="$W/$arch"; mkdir -p "$x"
	extract "$hpkg" "$x"
	R="$x/apps/RChromium"
	[ -f "$R/bin/R Chromium" ] || { echo "$f: no apps/RChromium/bin/R Chromium" >&2; exit 1; }
	rm -f "$R/content_shell"
	mv "$R/bin/R Chromium" "$R/content_shell"
	rm -rf "$R/bin" "$R/R Chromium" "$R/rchromium.hvif"
	chmod 755 "$R/content_shell"
	sh "$mk" "$R" "$W/out" >/dev/null
	ASSETS+=("$W/out/rchromium-$arch.tar.gz" "$W/out/rchromium-$arch.tar.gz.sha256" "$hpkg")
	echo "$f -> rchromium-$arch.tar.gz ($(wc -c < "$W/out/rchromium-$arch.tar.gz" | tr -d ' ') bytes)"
done

if [ -n "$OUT" ]; then mkdir -p "$OUT"; cp "$W"/out/* "$OUT"/; fi

if gh release view "$TAG" >/dev/null 2>&1; then
	cmd=(gh release upload "$TAG" --clobber "${ASSETS[@]}")
else
	cmd=(gh release create "$TAG" --target main)
	[ -n "$TITLE" ] && cmd+=(--title "$TITLE")
	if [ -n "$NOTES" ]; then cmd+=(--notes-file "$NOTES"); else cmd+=(--generate-notes); fi
	cmd+=("${ASSETS[@]}")
fi
if [ "$DRY" = 1 ]; then
	printf 'dry run: '; printf '%q ' "${cmd[@]}"; echo
	exit 0
fi
"${cmd[@]}"
gh release view "$TAG" --json assets -q '.assets[] | "\(.name) \(.size)"'
