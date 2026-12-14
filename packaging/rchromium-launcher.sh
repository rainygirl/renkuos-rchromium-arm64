#!/bin/sh
# The R Chromium launcher, installed by the arm64 and x86_64 packages as
# apps/RChromium/R Chromium (bin/rchromium and the Deskbar entry link to it).
# update-check.sh goes next to it.
self="$(readlink -f "$0" 2>/dev/null || echo "$0")"
cd "$(dirname "$self")" || exit 1
# An ssh session starts with LIBRARY_PATH unset, which would hide /boot/system/lib.
LIBRARY_PATH="%A/lib:${LIBRARY_PATH:-/boot/home/config/non-packaged/lib:/boot/home/config/lib:/boot/system/non-packaged/lib:/boot/system/lib}"
export LIBRARY_PATH
# Renderers run in their own processes, and Haiku's default of 256
# descriptors is not enough for that.
ulimit -n 8192 2>/dev/null

# Settings: ~/config/settings/rchromium/launcher.conf, "key=value" lines,
# overridden by the environment.
#   update_check=on|off        RCH_UPDATE_CHECK  (default on)
update_check=on
conf="$HOME/config/settings/rchromium/launcher.conf"
if [ -r "$conf" ]; then
	while IFS='= 	' read -r key value; do
		case $key in
		update_check) update_check=$value ;;
		esac
	done < "$conf"
fi
update_check=${RCH_UPDATE_CHECK:-$update_check}

# A newer package in the repository? Checked in the background, at most once
# a day, and silent on any error (see update-check.sh).
case $update_check in
off|0|no|false) ;;
*) [ -r ./update-check.sh ] &&
	(sh ./update-check.sh "$self" </dev/null >/dev/null 2>&1 &) ;;
esac

# The published packages keep the binary in bin/ (so that the team is named
# "R Chromium"); packaging/x86_64/make-hpkg.sh leaves it as content_shell.
bin="./bin/R Chromium"
[ -x "$bin" ] || bin=./content_shell
# There is no video capture backend for Haiku, and any page that lists media
# devices (x.com does) made media::VideoCaptureSystemImpl dereference the
# missing factory and take the browser down. The fake device gives it one.
exec "$bin" --ozone-platform=haiku \
	--disable-gpu --in-process-gpu --disable-gpu-compositing \
	--use-fake-device-for-media-stream "$@"
