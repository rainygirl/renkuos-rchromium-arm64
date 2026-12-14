#!/bin/sh
# Cross-compile imeprobe for the smoke test's guest, with Docker:
#
#   smoke/imeprobe/build.sh arm64     # container with a Haiku arm64 build tree
#   smoke/imeprobe/build.sh x86_64    # haiku/cross-compiler:x86_64-r1beta4 image
#
#   ARM64_CONTAINER   default haiku-builder
#   ARM64_GENERATED   default /root/renku-arm64-work/generated.arm64
#
# Writes smoke/out/imeprobe/<arch>/imeprobe (ignored by git), which
# smoke/run.sh --ime copies into the guest. Same toolchain setup as the other
# renkuos-apps' tools/cross-build.sh.
set -e

ARCH="$1"
HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="$(dirname "$HERE")/out/imeprobe/$ARCH"
mkdir -p "$OUT"
FLAGS="-Wall -Wno-multichar -O2 -o imeprobe imeprobe.cpp -lbe"

case "$ARCH" in
x86_64)
	( cd "$HERE" && tar --no-xattrs -cf - imeprobe.cpp ) \
		| docker run --rm -i --platform linux/amd64 haiku/cross-compiler:x86_64-r1beta4 \
			sh -c "mkdir -p /work && cd /work && tar xf - && x86_64-unknown-haiku-g++ $FLAGS >&2 && tar cf - imeprobe" \
		| tar xf - -C "$OUT"
	;;
arm64)
	CONTAINER="${ARM64_CONTAINER:-haiku-builder}"
	GEN="${ARM64_GENERATED:-/root/renku-arm64-work/generated.arm64}"
	P="$GEN/objects/haiku/arm64/packaging/packages_build/minimum"
	WORK="/tmp/imeprobe-cross-$$"
	( cd "$HERE" && tar --no-xattrs -cf - imeprobe.cpp ) \
		| docker exec -i "$CONTAINER" sh -c "
			set -e
			mkdir -p $WORK/sysroot/boot/system $WORK/lib && cd $WORK && tar xf -
			ln -sfn $P/hpkg_-haiku_devel.hpkg/contents/develop $WORK/sysroot/boot/system/develop
			SYSLIBS=\$(ls -d $GEN/build_packages/gcc_syslibs-*-arm64/lib | head -1)
			ln -sfn \$SYSLIBS/libstdc++.so.6 $WORK/lib/libstdc++.so
			ln -sfn \$SYSLIBS/libgcc_s.so.1 $WORK/lib/libgcc_s.so
			$GEN/cross-tools-arm64/bin/aarch64-unknown-haiku-g++ --sysroot=$WORK/sysroot \
				-L$P/hpkg_-haiku.hpkg/contents/lib -L$WORK/lib $FLAGS >&2
			tar cf - imeprobe
			rm -rf $WORK" \
		| tar xf - -C "$OUT"
	;;
*)
	echo "usage: $0 arm64|x86_64" >&2
	exit 2
	;;
esac

file "$OUT/imeprobe" 2>/dev/null || ls -l "$OUT/imeprobe"
