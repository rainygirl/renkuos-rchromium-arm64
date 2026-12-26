#!/bin/sh
# The R Chromium launcher, installed by the arm64 and x86_64 packages as
# apps/RChromium/R Chromium (bin/rchromium and the Deskbar entry link to it).
# update-check.sh, memory-watch.sh and clean-profile.sh go next to it.
#
#   rchromium [Chromium switches] [URL or file...]
#   rchromium --clean-profile [profile dir]   empty the profile's caches
#   rchromium --default-browser [on|off|status|ask]
#                                  R Chromium as the default web browser
#                                  (default-browser.sh; never on by itself)
self="$(readlink -f "$0" 2>/dev/null || echo "$0")"
# A file named relative to where this was started: made absolute before the
# cd below, for the browser and for a running one alike.
start_dir=$PWD
for a in "$@"; do
	shift
	case $a in
	-*|/*|*:*) ;;
	*) [ -e "$start_dir/$a" ] && a=$start_dir/$a ;;
	esac
	set -- "$@" "$a"
done
cd "$(dirname "$self")" || exit 1
# An ssh session starts with LIBRARY_PATH unset, which would hide /boot/system/lib.
LIBRARY_PATH="%A/lib:${LIBRARY_PATH:-/boot/home/config/non-packaged/lib:/boot/home/config/lib:/boot/system/non-packaged/lib:/boot/system/lib}"
export LIBRARY_PATH
# Renderers run in their own processes, and Haiku's default of 256
# descriptors is not enough for that.
ulimit -n 8192 2>/dev/null

# Settings: ~/config/settings/rchromium/launcher.conf, "key=value" lines,
# overridden by the environment.
#   update_check=on|off        RCH_UPDATE_CHECK       (default on)
#   memory_warning=on|off      RCH_MEMORY_WARNING     (default on)
#   memory_warning_mb=<MB>     RCH_MEMORY_WARNING_MB  (default 256)
#   memory_pressure=<moderate>,<critical>|off
#                              RCH_MEMORY_PRESSURE    (default 25,12: percent
#                              of RAM free below which Chromium frees memory)
#   discard_after_min=<min>|off
#                              RCH_DISCARD_AFTER_MIN  (default 5)
#   disk_cache_mb=auto|off|<MB>
#                              RCH_DISK_CACHE_MB      (default auto)
update_check=on
memory_warning=on
memory_warning_mb=256
memory_pressure=25,12
discard_after_min=5
disk_cache_mb=auto
conf="$HOME/config/settings/rchromium/launcher.conf"
if [ -r "$conf" ]; then
	while IFS='= 	' read -r key value _; do
		case $key in
		update_check) update_check=$value ;;
		memory_warning) memory_warning=$value ;;
		memory_warning_mb) memory_warning_mb=$value ;;
		memory_pressure) memory_pressure=$value ;;
		discard_after_min) discard_after_min=$value ;;
		disk_cache_mb) disk_cache_mb=$value ;;
		esac
	done < "$conf"
fi
update_check=${RCH_UPDATE_CHECK:-$update_check}
memory_warning=${RCH_MEMORY_WARNING:-$memory_warning}
memory_warning_mb=${RCH_MEMORY_WARNING_MB:-$memory_warning_mb}
memory_pressure=${RCH_MEMORY_PRESSURE:-$memory_pressure}
discard_after_min=${RCH_DISCARD_AFTER_MIN:-$discard_after_min}
disk_cache_mb=${RCH_DISK_CACHE_MB:-$disk_cache_mb}

# The profile: --user-data-dir, or content_shell's default.
profile=$HOME/config/settings/content_shell
for a in "$@"; do
	case $a in --user-data-dir=?*) profile=${a#--user-data-dir=} ;; esac
done

# rchromium --clean-profile [dir]: delete the profile's caches, only while
# R Chromium is not running, and say how much that freed (clean-profile.sh).
if [ "$1" = --clean-profile ]; then
	[ $# -le 2 ] || { echo "usage: rchromium --clean-profile [profile dir]" >&2; exit 1; }
	exec sh ./clean-profile.sh "${2:-$profile}"
fi

# rchromium --default-browser [on|off|status|ask]: make R Chromium the
# preferred application of web links and HTML files, or give them back
# (default-browser.sh; the browser's menu has "Default browser..." for it).
if [ "$1" = --default-browser ]; then
	[ $# -le 2 ] || { echo "usage: rchromium --default-browser [on|off|status|ask]" >&2; exit 2; }
	exec sh ./default-browser.sh "${2:-ask}"
fi

# Links and files from other applications. As the default browser R Chromium
# is started with each link anyone opens; when this profile's browser runs
# already, the addresses and files go to it instead, each in a new window,
# and nothing else starts. Its team is this launcher's (the exec at the end),
# written down in the profile below. It answers the message; an older browser
# that does not is left alone and a new one starts, as before.
team_file=$profile/RChromium.team
# running_browser TEAM: that team is a registered R Chromium browser
running_browser() {
	roster 2>/dev/null | {
		while read -r id rest; do
			[ "$id" = "$1" ] || continue
			case $rest in
			*"(application/x-vnd.Chromium-Ozone)") exit 0 ;;
			esac
		done
		exit 1
	}
}
# forward TEAM ARG...: hand the ARGs that are not switches to the browser as
# B_ARGV_RECEIVED, the message Haiku sends an application it is to open
# something with; 0 if it answered that it opened them
forward() {
	t=$1; shift
	n=1
	for a in "$@"; do
		shift
		case $a in -*) continue ;; esac
		n=$((n + 1))
		set -- "$@" and "argv=\"$a\""
	done
	[ $n -gt 1 ] || return 1
	case $(hey "$t" _ARG with "argc=int32($n)" and "argv=\"$self\"" "$@" \
		and "cwd=\"$start_dir\"" 2>/dev/null) in
	*rchromium:opened*) return 0 ;;
	esac
	return 1
}
for a in "$@"; do
	case $a in -*) continue ;; esac
	[ -r "$team_file" ] && read -r team < "$team_file" &&
		case $team in ''|*[!0-9]*) false ;; esac || break
	# Started a moment ago: give it time to come up (up to 20 s), as long as
	# that team lives.
	i=0
	while ! running_browser "$team" && kill -0 "$team" 2>/dev/null &&
		[ $i -lt 40 ]; do
		sleep 0.5; i=$((i + 1))
	done
	running_browser "$team" && forward "$team" "$@" && exit 0
	break
done

# Started by the roster with something to open (`open`, a link in another
# application, R oca), this team was registered as an application before it
# ran, and owns the looper port the roster made for it. The exec below
# deletes that port, and the browser's BApplication would take the dead port
# over and get no message at all, links from other applications included
# (Haiku's libbe; the RenkuOS arm64 image carries a fix, the x86 ones do
# not). So start again as a team of our own, which no one registered, and
# leave this one.
if [ -z "$RCH_RELAUNCHED" ] && listport $$ 2>/dev/null | grep -q rAppLooperPort; then
	RCH_RELAUNCHED=1 "$self" "$@" </dev/null &
	exit 0
fi
unset RCH_RELAUNCHED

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
# A notification when free memory falls below memory_warning_mb, from a
# watcher that follows this process -- the browser, after the exec below --
# and ends with it (see memory-watch.sh). Chromium itself tells nobody when it
# frees memory, so this is the warning the user sees.
case $memory_warning in
off|0|no|false) ;;
*) [ -r ./memory-watch.sh ] &&
	(sh ./memory-watch.sh $$ "$memory_warning_mb" "$self" \
		</dev/null >/dev/null 2>&1 &) ;;
esac

# Disk use. The HTTP cache and the code cache are each capped at
# disk_cache_mb: auto is 64 MB when the profile's volume has less than 4 GB
# free and 256 MB otherwise (Chromium alone would take up to 320 MB for the
# HTTP cache). Caches that have grown past twice the cap -- under an older
# build that ignored it, or a larger cap before -- are emptied before the
# browser starts.
case $disk_cache_mb in
off|0|no|false) disk_cache_mb= ;;
''|*[!0-9]*)
	d=$profile
	while [ ! -d "$d" ] && [ "$d" != / ]; do d=$(dirname "$d"); done
	free=$(stat -f -c '%a %S' "$d" 2>/dev/null)
	case $free in
	*[0-9]' '[0-9]*) free=$((${free% *} * ${free#* } / 1048576)) ;;
	*) free=0 ;;
	esac
	[ "$free" -lt 4096 ] && disk_cache_mb=64 || disk_cache_mb=256
	;;
esac
if [ -n "$disk_cache_mb" ]; then
	# --disk-cache-size is an int of bytes.
	[ "$disk_cache_mb" -gt 2047 ] && disk_cache_mb=2047
	[ -r ./clean-profile.sh ] &&
		sh ./clean-profile.sh --if-over $((disk_cache_mb * 2)) "$profile" \
			</dev/null >/dev/null 2>&1
	set -- --disk-cache-size=$((disk_cache_mb * 1048576)) "$@"
fi

# Memory pressure: Chromium frees caches below the first share of free RAM
# and, below the second, unloads the window not used for the longest that
# has been in the background for discard_after_min minutes (README.md,
# "Low memory").
case $memory_pressure in
off|0|no|false) set -- --rch-memory-pressure=off "$@" ;;
*) set -- --rch-memory-pressure="$memory_pressure" "$@" ;;
esac
case $discard_after_min in
off|no|false) set -- --rch-discard=off "$@" ;;
*) set -- --rch-discard="$discard_after_min" "$@" ;;
esac

# This launcher's team becomes the browser's (see team_file above), unless
# another browser of this profile runs already (started with switches only):
# links keep going to that one.
team=
[ -r "$team_file" ] && read -r team < "$team_file"
case $team in
''|*[!0-9]*) team= ;;
esac
if [ -z "$team" ] || ! running_browser "$team"; then
	mkdir -p "$profile" 2>/dev/null && echo $$ > "$team_file" 2>/dev/null
fi

# There is no video capture backend for Haiku, and any page that lists media
# devices (x.com does) made media::VideoCaptureSystemImpl dereference the
# missing factory and take the browser down. The fake device gives it one.
exec "$bin" --ozone-platform=haiku \
	--disable-gpu --in-process-gpu --disable-gpu-compositing \
	--use-fake-device-for-media-stream "$@"
