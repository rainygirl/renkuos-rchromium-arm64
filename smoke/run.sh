#!/bin/bash
#
# Smoke test for an R Chromium release: boot a throwaway copy of a RenkuOS /
# Haiku disk image in QEMU, install rchromium the way a user does, open a few
# pages and check over the DevTools protocol that each one actually drew.
#
#   smoke/run.sh BASE-IMAGE [options]
#
#   --arch arm64|x86_64   guest architecture (default arm64)
#   --hpkg FILE           install this rchromium-*.hpkg instead of the
#                         repository's
#   --repo-url BASE       repository host for install.sh (its --url)
#   --url URL             page to open; repeat for several (default:
#                         example.com, www.google.com, news.naver.com)
#   --user NAME           guest login (default baron on arm64, user on x86_64)
#   --key FILE            ssh key the guest trusts (default ~/.ssh/renku_guest)
#   --mem MB / --smp N    VM size (default 4096 / 2)
#   --page-timeout S      seconds a page gets to finish loading (default 90)
#   --keep                leave the overlay in the output directory
#   --ime                 also check the input method's location reply (the
#                         Hanja list under the text) with imeprobe
#   --imeprobe FILE       imeprobe binary for the guest (default
#                         smoke/out/imeprobe/ARCH/imeprobe, built with
#                         smoke/imeprobe/build.sh if missing)
#   --cookies             also check chrome.cookies with smoke/cookieext
#   --no-pages            skip the page checks (with --ime / --cookies)
#
# The base image is never written: the VM runs on a qcow2 overlay created in
# smoke/out/<timestamp>/ and deleted at the end. Results, screenshots and logs
# stay in that directory. Exit status 0 only if every page passed.
#
# See smoke/README.md for what the guest must provide (sshd and an authorized
# key) and what each check means.
set -uo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(dirname "$HERE")"

ARCH=arm64
HPKG=
REPO_URL=
URLS=()
GUSER=
KEY="${SMOKE_SSH_KEY:-$HOME/.ssh/renku_guest}"
MEM=4096
SMP=2
PAGE_TIMEOUT=90
KEEP=0
BASE=
IME=0
IMEPROBE=
COOKIES=0
PAGES=1

die() { echo "smoke: $*" >&2; exit 2; }

while [ $# -gt 0 ]; do
	case "$1" in
		--arch) ARCH="$2"; shift 2 ;;
		--hpkg) HPKG="$2"; shift 2 ;;
		--repo-url) REPO_URL="$2"; shift 2 ;;
		--url) URLS+=("$2"); shift 2 ;;
		--user) GUSER="$2"; shift 2 ;;
		--key) KEY="$2"; shift 2 ;;
		--mem) MEM="$2"; shift 2 ;;
		--smp) SMP="$2"; shift 2 ;;
		--page-timeout) PAGE_TIMEOUT="$2"; shift 2 ;;
		--keep) KEEP=1; shift ;;
		--ime) IME=1; shift ;;
		--imeprobe) IMEPROBE="$2"; IME=1; shift 2 ;;
		--cookies) COOKIES=1; shift ;;
		--no-pages) PAGES=0; shift ;;
		-h|--help) sed -n '2,/^set -uo/p' "$0" | sed '$d; s/^# \{0,1\}//'; exit 0 ;;
		-*) die "unknown option $1 (try --help)" ;;
		*) [ -z "$BASE" ] || die "one base image only"; BASE="$1"; shift ;;
	esac
done

[ -n "$BASE" ] || die "usage: smoke/run.sh BASE-IMAGE [--arch arm64|x86_64] [--hpkg FILE] (see --help)"
[ -f "$BASE" ] || die "no such image: $BASE"
[ -f "$KEY" ] || die "no ssh key at $KEY (set --key or SMOKE_SSH_KEY)"
[ -z "$HPKG" ] || [ -f "$HPKG" ] || die "no such hpkg: $HPKG"
[ ${#URLS[@]} -gt 0 ] || URLS=(https://example.com https://www.google.com https://news.naver.com)
[ "$PAGES" = 1 ] || URLS=()
[ ${#URLS[@]} -gt 0 ] || [ "$IME" = 1 ] || [ "$COOKIES" = 1 ] || die "--no-pages leaves nothing to check"
[ -z "$IMEPROBE" ] || [ -f "$IMEPROBE" ] || die "no such imeprobe: $IMEPROBE"
case "$ARCH" in
	arm64) QEMU=qemu-system-aarch64; : "${GUSER:=baron}"; BOOT_TIMEOUT=300 ;;
	x86_64) QEMU=qemu-system-x86_64; : "${GUSER:=user}"; BOOT_TIMEOUT=1200 ;;
	*) die "--arch must be arm64 or x86_64" ;;
esac
PATH="/opt/homebrew/bin:/usr/local/bin:$PATH"
if [ "$IME" = 1 ] && [ -z "$IMEPROBE" ]; then
	IMEPROBE="$HERE/out/imeprobe/$ARCH/imeprobe"
	if [ ! -f "$IMEPROBE" ]; then
		echo "smoke: building imeprobe for $ARCH (smoke/imeprobe/build.sh)"
		"$HERE/imeprobe/build.sh" "$ARCH" >/dev/null || IMEPROBE=
		# Without a cross build, compile it in the guest if it has a compiler.
		[ -f "$IMEPROBE" ] || IMEPROBE=guest
	fi
fi
command -v "$QEMU" >/dev/null || die "$QEMU not found (brew install qemu)"
command -v qemu-img >/dev/null || die "qemu-img not found"
command -v python3 >/dev/null || die "python3 not found"
BASE="$(cd "$(dirname "$BASE")" && pwd)/$(basename "$BASE")"

# --- never touch an image a running VM has open ------------------------------
# Covers the base and, for a qcow2 base, everything under it.
while IFS= read -r f; do
	[ -n "$f" ] || continue
	if [ -n "$(lsof -t -- "$f" 2>/dev/null)" ]; then
		die "$f is open by a running process ($(lsof -t -- "$f" | tr '\n' ' ')); refusing to use it"
	fi
done < <(qemu-img info --backing-chain --output=json -- "$BASE" 2>/dev/null \
	| python3 -c 'import json,sys
d=json.load(sys.stdin); d=d if isinstance(d,list) else [d]
for i in d: print(i["filename"])')
BASE_FMT="$(qemu-img info --output=json -- "$BASE" | python3 -c 'import json,sys; print(json.load(sys.stdin)["format"])')" \
	|| die "qemu-img cannot read $BASE"

STAMP="$(date +%Y%m%d-%H%M%S)"
OUT="$HERE/out/$STAMP"
mkdir -p "$OUT" || die "cannot create $OUT"
LOG="$OUT/run.log"
exec > >(tee -a "$LOG") 2>&1

free_port() { python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1])'; }
SSH_PORT="$(free_port)"
DEV_PORT="$(free_port)"
while [ "$DEV_PORT" = "$SSH_PORT" ]; do DEV_PORT="$(free_port)"; done
OVERLAY="$OUT/overlay.qcow2"
SCRATCH="$OUT/scratch.qcow2"
QMP_SOCK="${TMPDIR:-/tmp}"; QMP_SOCK="${QMP_SOCK%/}/rch-smoke-$$.qmp"
PIDFILE="$OUT/qemu.pid"
QEMU_PID=
TUNNEL_PID=

log() { printf '[%s] %s\n' "$(date +%H:%M:%S)" "$*"; }

SSH_OPTS=(-i "$KEY" -o IdentitiesOnly=yes -o BatchMode=yes -o StrictHostKeyChecking=no
	-o UserKnownHostsFile=/dev/null -o LogLevel=ERROR -o ConnectTimeout=10
	-o ServerAliveInterval=15 -p "$SSH_PORT")
g() { ssh "${SSH_OPTS[@]}" "$GUSER@127.0.0.1" "$@"; }

qemu_alive() { [ -n "$QEMU_PID" ] && kill -0 "$QEMU_PID" 2>/dev/null; }

cleanup() {
	set +e
	[ -n "$TUNNEL_PID" ] && kill "$TUNNEL_PID" 2>/dev/null
	if qemu_alive; then
		log "shutting the VM down"
		g 'shutdown' >/dev/null 2>&1 </dev/null &
		for _ in $(seq 1 30); do qemu_alive || break; sleep 2; done
		if qemu_alive; then
			log "no PSCI power-off; quitting QEMU over QMP"
			python3 "$HERE/qmp.py" "$QMP_SOCK" quit >/dev/null 2>&1
			sleep 3
		fi
		qemu_alive && kill "$QEMU_PID"
	fi
	rm -f "$QMP_SOCK"
	if [ "$KEEP" = 1 ]; then
		log "overlay kept: $OVERLAY"
	else
		rm -f "$OVERLAY"
	fi
	rm -f "$SCRATCH"
}
trap cleanup EXIT
trap 'exit 130' INT TERM

log "base:    $BASE ($BASE_FMT, read-only through $OVERLAY)"
log "arch:    $ARCH  mem: ${MEM} MB  smp: $SMP"
log "ports:   ssh 127.0.0.1:$SSH_PORT  devtools 127.0.0.1:$DEV_PORT"
log "output:  $OUT"

qemu-img create -q -f qcow2 -F "$BASE_FMT" -b "$BASE" "$OVERLAY" 8G || die "could not create the overlay"
if [ -n "$HPKG" ]; then
	qemu-img create -q -f qcow2 "$SCRATCH" 1G || die "could not create the scratch disk"
fi

# --- boot -----------------------------------------------------------------------
NET="user,id=n0,hostfwd=tcp:127.0.0.1:$SSH_PORT-:22"
if [ "$ARCH" = arm64 ]; then
	FW=
	for c in /opt/homebrew/share/qemu/edk2-aarch64-code.fd /usr/local/share/qemu/edk2-aarch64-code.fd; do
		[ -f "$c" ] && { FW="$c"; break; }
	done
	[ -n "$FW" ] || die "no edk2-aarch64-code.fd (brew install qemu)"
	ACCEL=(-accel tcg -cpu max)
	"$QEMU" -accel help 2>/dev/null | grep -q hvf && [ "$(uname -m)" = arm64 ] && ACCEL=(-accel hvf -cpu host)
	# Disks over USB (edk2 has no SATA driver), keyboard and tablet on the
	# same xhci as the one disk; PL031 gives the guest the time, and PSCI
	# lets `shutdown` end QEMU. See renku-arm64's run-qemu-renku-arm64.sh.
	QARGS=(-M virt "${ACCEL[@]}" -smp "$SMP" -m "$MEM" -bios "$FW"
		-device qemu-xhci,id=usb
		-drive file="$OVERLAY",if=none,id=drv0,format=qcow2
		-device usb-storage,bus=usb.0,drive=drv0
		-device usb-kbd,bus=usb.0 -device usb-tablet,bus=usb.0
		-netdev "$NET" -device virtio-net-pci,netdev=n0
		-device virtio-gpu-pci,xres=1280,yres=800)
	# The scratch disk for --hpkg goes on a second xhci: more than three
	# devices on one controller and the guest stops addressing them.
	[ -n "$HPKG" ] && QARGS+=(-device qemu-xhci,id=usb2
		-drive file="$SCRATCH",if=none,id=drv1,format=qcow2
		-device usb-storage,bus=usb2.0,drive=drv1)
else
	# Not run yet: no x86_64 base image has been tried with this script.
	ACCEL=(-accel tcg -cpu max)
	[ "$(uname -m)" = x86_64 ] && [ "$(uname -s)" = Darwin ] && ACCEL=(-accel hvf -cpu host)
	[ -e /dev/kvm ] && ACCEL=(-accel kvm -cpu host)
	QARGS=(-M q35 "${ACCEL[@]}" -smp "$SMP" -m "$MEM" -rtc base=utc
		-drive file="$OVERLAY",if=none,id=drv0,format=qcow2
		-device ahci,id=ahci -device ide-hd,drive=drv0,bus=ahci.0
		-netdev "$NET" -device e1000,netdev=n0
		-device qemu-xhci,id=usb -device usb-tablet,bus=usb.0
		-vga std)
	[ -n "$HPKG" ] && QARGS+=(-drive file="$SCRATCH",if=none,id=drv1,format=qcow2
		-device ide-hd,drive=drv1,bus=ahci.1)
fi
rm -f "$QMP_SOCK"
"$QEMU" "${QARGS[@]}" -display none -qmp unix:"$QMP_SOCK",server,nowait \
	-serial file:"$OUT/serial.log" -daemonize -pidfile "$PIDFILE" \
	|| die "QEMU did not start"
QEMU_PID="$(cat "$PIDFILE")"
log "QEMU pid $QEMU_PID"

wait_ssh() {
	local budget="$1" t0
	t0=$(date +%s)
	while [ $(( $(date +%s) - t0 )) -lt "$budget" ]; do
		qemu_alive || { log "QEMU exited during boot (see serial.log)"; return 1; }
		if g true </dev/null 2>/dev/null; then
			log "ssh up after $(( $(date +%s) - t0 ))s"
			return 0
		fi
		sleep 3
	done
	log "no ssh after ${budget}s"
	return 1
}

fix_clock() {
	local y
	y="$(g 'date -u +%Y' </dev/null)"
	if [ -z "$y" ] || [ "$y" -lt 2020 ]; then
		log "guest clock says ${y:-?}; setting it from the host"
		g "date -u $(date -u +%m%d%H%M%Y.%S)" </dev/null >/dev/null
	fi
	log "guest clock: $(g 'date -u' </dev/null)"
}

reboot_guest() {
	log "rebooting the guest ($1)"
	g 'shutdown -r' </dev/null >/dev/null 2>&1
	sleep 10
	wait_ssh "$BOOT_TIMEOUT" && fix_clock
}

# Free bytes on /boot, from coreutils stat (the guest has no awk).
guest_free() { g 'stat -f -c "%a %S" /boot' </dev/null | { read -r a s; echo $(( a * s )); }; }

wait_ssh "$BOOT_TIMEOUT" || exit 1
fix_clock
g 'uname -a' </dev/null | sed 's/^/guest:   /'
g 'mkdir -p /boot/home/smoke' </dev/null

# --- make room ------------------------------------------------------------------
# The renku-arm64 ISOs carry a 300 MB /boot and R Chromium's package alone is
# ~150 MB. Only the overlay is changed, but every step is logged because it is
# a difference from the user's machine.
MB=$((1024 * 1024))
if [ -n "$HPKG" ]; then
	NEED=$(( $(stat -f %z "$HPKG") + 30 * MB ))
else
	NEED=$(( ${SMOKE_NEED_MB:-190} * MB ))
fi
FREE="$(guest_free)"
log "/boot free: $(( FREE / MB )) MB, need about $(( NEED / MB )) MB"
if [ "$FREE" -lt "$NEED" ]; then
	g 'rm -rf /boot/system/packages/administrative/state_* /boot/home/config/packages/administrative/state_*' </dev/null
	FREE="$(guest_free)"
fi
if [ "$FREE" -lt "$NEED" ]; then
	log "making room: uninstalling ${SMOKE_SACRIFICE:-webpositive haikuwebkit} (overlay only)"
	g "pkgman uninstall -y ${SMOKE_SACRIFICE:-webpositive haikuwebkit}" </dev/null 2>&1 | tail -n 12 | sed 's/^/  pkgman: /'
	g 'rm -rf /boot/system/packages/administrative/state_*' </dev/null
	FREE="$(guest_free)"
	log "/boot free: $(( FREE / MB )) MB"
fi
if [ "$FREE" -lt "$NEED" ] && [ "$(g 'stat -c %s /boot/system/var/swap 2>/dev/null || echo 0' </dev/null)" -gt 0 ]; then
	log "making room: swap file off (overlay only)"
	g 'mkdir -p ~/config/settings/kernel/drivers && echo "vm off" > ~/config/settings/kernel/drivers/virtual_memory' </dev/null
	reboot_guest "to drop the swap file" || exit 1
	g 'rm -f /boot/system/var/swap' </dev/null
	FREE="$(guest_free)"
	log "/boot free: $(( FREE / MB )) MB"
fi
[ "$FREE" -ge "$NEED" ] || { log "FAIL: still only $(( FREE / MB )) MB free on /boot"; exit 1; }

# --- install --------------------------------------------------------------------
haiku_pkgs() { g 'ls /boot/system/packages' </dev/null | grep '^haiku-'; }
HAIKU_BEFORE="$(haiku_pkgs)"
g 'cat > /boot/home/smoke/install.sh' < "$REPO/install.sh"
INSTALL_ARGS=""
[ -n "$REPO_URL" ] && INSTALL_ARGS="--url $REPO_URL"
if [ -n "$HPKG" ]; then
	# pkgman copies a local package into /boot/system/packages, and two
	# copies do not fit on a 300 MB /boot, so the file waits on the scratch
	# disk (BFS-formatted here) and only pkgman's copy lands on /boot.
	BOOT_RAW="$(g 'df /boot' </dev/null | sed -n 's/^ *Device: *\(.*\)\/[^/]*$/\1\/raw/p' | tr -d ' ')"
	SCRATCH_DEV=
	for d in $(g 'for f in /dev/disk/*/*/raw /dev/disk/*/*/*/raw; do [ -e "$f" ] && echo "$f"; done' </dev/null); do
		[ "$d" = "$BOOT_RAW" ] || SCRATCH_DEV="$d"
	done
	[ -n "$SCRATCH_DEV" ] || { log "FAIL: the scratch disk did not show up in the guest"; exit 1; }
	log "formatting the scratch disk $SCRATCH_DEV and copying $(basename "$HPKG") onto it"
	g "mkfs -q -t bfs $SCRATCH_DEV smoke && mkdir -p /boot/home/smoke/data && mount -t bfs $SCRATCH_DEV /boot/home/smoke/data" </dev/null \
		|| { log "FAIL: could not format and mount the scratch disk"; exit 1; }
	g "cat > '/boot/home/smoke/data/$(basename "$HPKG")'" < "$HPKG" || exit 1
	log "installing with install.sh --hpkg"
	g "sh /boot/home/smoke/install.sh --hpkg '/boot/home/smoke/data/$(basename "$HPKG")'" </dev/null 2>&1 | tee "$OUT/install.log"
else
	log "installing from the repository with install.sh $INSTALL_ARGS"
	g "sh /boot/home/smoke/install.sh $INSTALL_ARGS" </dev/null 2>&1 | tee "$OUT/install.log"
fi
if ! g 'command -v rchromium' </dev/null >/dev/null; then
	log "FAIL: rchromium is not installed (see install.log)"
	exit 1
fi
PKG="$(g 'ls /boot/system/packages /boot/home/config/packages' </dev/null | grep '^rchromium-' | tr '\n' ' ')"
log "installed: $PKG"
if [ "$(haiku_pkgs)" != "$HAIKU_BEFORE" ]; then
	log "the haiku system package changed: $(haiku_pkgs | tr '\n' ' ')"
	reboot_guest "to boot the new haiku package, as install.sh tells the user" || exit 1
fi

# --- pages ----------------------------------------------------------------------
ssh "${SSH_OPTS[@]}" -o ExitOnForwardFailure=yes -N -L "$DEV_PORT:127.0.0.1:9222" "$GUSER@127.0.0.1" &
TUNNEL_PID=$!

# Process table rows are "command ... Id Threads Gid Uid".
chromium_pids() { g ps </dev/null | grep 'R Chromium' | awk '{print $(NF-3)}'; }
renderer_count() { g ps </dev/null | grep -c -- '--type=renderer'; }

# SMOKE_HOLD=1: pause with the browser still running, to look around in the
# guest, until $OUT/release exists.
hold() {
	[ -n "${SMOKE_HOLD:-}" ] || return 0
	log "  holding: ssh -p $SSH_PORT -i $KEY $GUSER@127.0.0.1; touch $OUT/release to go on"
	while [ ! -e "$OUT/release" ]; do sleep 2; done
}

# Stop the browser BPID, keep its log NAME, remove its profile PROF.
stop_browser() {
	local left
	g "kill $1" </dev/null 2>/dev/null
	for _ in $(seq 1 10); do [ -z "$(chromium_pids)" ] && break; sleep 1; done
	left="$(chromium_pids | tr '\n' ' ')"
	[ -z "${left// }" ] || g "kill -9 $left" </dev/null 2>/dev/null
	g "cat /boot/home/smoke/$2.log" </dev/null > "$OUT/$2.guest.log" 2>/dev/null
	g "rm -rf $3" </dev/null
}

# Start rchromium with a fresh profile PROF, logging to NAME.log; the rest
# of the arguments go to the browser. Prints the browser's pid (its team).
start_browser() {
	local prof="$1" name="$2"
	shift 2
	g "rm -rf $prof; cd /boot/home/smoke && { rchromium --remote-debugging-port=9222 --user-data-dir=$prof --disk-cache-size=20000000 $* > $name.log 2>&1 </dev/null & echo \$!; }" </dev/null
}

RESULTS="$OUT/results.txt"
: > "$RESULTS"
FAILS=0
n=0
for url in ${URLS[@]+"${URLS[@]}"}; do
	n=$((n + 1))
	name="$(printf '%02d' "$n")-$(echo "$url" | sed -E 's#^[a-z]+://##; s#[^A-Za-z0-9.]+#_#g; s#_+$##')"
	log "page $n: $url"
	prof="/boot/home/smoke/profile-$n"
	bpid="$(start_browser "$prof" "$name" "'$url'")"
	log "  browser pid $bpid"
	json="$(python3 "$HERE/cdp.py" "$DEV_PORT" "$url" "$OUT/$name.png" --timeout "$PAGE_TIMEOUT")"
	echo "$json" > "$OUT/$name.json"
	sleep 2
	renderers="$(renderer_count)"
	alive=0
	chromium_pids | grep -qx "$bpid" && alive=1
	python3 "$HERE/qmp.py" "$QMP_SOCK" screendump "$OUT/$name-screen.png" 2>/dev/null \
		|| log "  (no QMP screendump)"
	verdict=PASS
	why="$(echo "$json" | python3 -c 'import json,sys; d=json.load(sys.stdin); print(d.get("error") or "")')"
	[ "$alive" = 1 ] || { verdict=FAIL; why="${why:+$why; }browser process gone"; }
	[ "$renderers" -ge 1 ] || { verdict=FAIL; why="${why:+$why; }no renderer process alive"; }
	[ -z "$why" ] || verdict=FAIL
	summary="$(echo "$json" | python3 -c 'import json,sys; d=json.load(sys.stdin); print("title=%r text=%s chars" % (d.get("title"), d.get("textLength")))')"
	line="$verdict  $url  ($summary, renderers=$renderers${why:+; $why})"
	echo "$line" >> "$RESULTS"
	log "  $line"
	[ "$verdict" = PASS ] || FAILS=$((FAILS + 1))
	# Stop this browser before the next page: renderers go with it.
	stop_browser "$bpid" "$name" "$prof"
done

# --- chrome.cookies -------------------------------------------------------------
# smoke/cookieext calls chrome.cookies at startup and opens done.html with the
# results in its URL; checks.py reads them from the DevTools target list.
CHECKS=${#URLS[@]}
if [ "$COOKIES" = 1 ]; then
	CHECKS=$((CHECKS + 1))
	log "cookies: chrome.cookies through smoke/cookieext"
	g 'rm -rf /boot/home/smoke/cookieext && mkdir -p /boot/home/smoke/cookieext' </dev/null
	for f in manifest.json bg.js done.html; do
		g "cat > /boot/home/smoke/cookieext/$f" < "$HERE/cookieext/$f"
	done
	bpid="$(start_browser /boot/home/smoke/profile-cookies cookies \
		--load-extension=/boot/home/smoke/cookieext about:blank)"
	log "  browser pid $bpid"
	python3 "$HERE/checks.py" cookies "$DEV_PORT" --timeout "$PAGE_TIMEOUT" > "$OUT/cookies.txt"
	rc=$?
	sed 's/^/  /' "$OUT/cookies.txt"
	if [ "$rc" = 0 ]; then
		line="PASS  chrome.cookies  (get/getAll/set/remove/getAllCookieStores/onChanged as in Chrome)"
	else
		line="FAIL  chrome.cookies  ($(grep '^FAIL' "$OUT/cookies.txt" | sed 's/^FAIL  //' | paste -sd ';' -))"
		FAILS=$((FAILS + 1))
	fi
	echo "$line" >> "$RESULTS"
	log "  $line"
	stop_browser "$bpid" cookies /boot/home/smoke/profile-cookies
fi

# --- input method location reply --------------------------------------------------
# imeprobe plays a Korean input method at the focused textarea of smoke/ime.html
# and prints where the browser says the composition is (where the Hanja list
# opens); checks.py compares that with the window and the textarea.
if [ "$IME" = 1 ]; then
	CHECKS=$((CHECKS + 1))
	log "ime: input method location reply through imeprobe"
	g 'cat > /boot/home/smoke/ime.html' < "$HERE/ime.html"
	why=
	if [ "$IMEPROBE" = guest ]; then
		log "  no cross-built imeprobe; compiling it in the guest"
		g 'cat > /boot/home/smoke/imeprobe.cpp' < "$HERE/imeprobe/imeprobe.cpp"
		g 'cd /boot/home/smoke && g++ -O2 -o imeprobe imeprobe.cpp -lbe' </dev/null 2>&1 | tail -n 20 | sed 's/^/  g++: /'
	else
		log "  imeprobe: $IMEPROBE"
		g 'cat > /boot/home/smoke/imeprobe && chmod +x /boot/home/smoke/imeprobe' < "$IMEPROBE"
	fi
	g 'test -x /boot/home/smoke/imeprobe' </dev/null || why="no imeprobe in the guest (smoke/imeprobe/build.sh failed and the guest has no g++)"
	if [ -z "$why" ]; then
		bpid="$(start_browser /boot/home/smoke/profile-ime ime file:///boot/home/smoke/ime.html)"
		log "  browser pid $bpid"
		python3 "$HERE/checks.py" ime-page "$DEV_PORT" --timeout "$PAGE_TIMEOUT" > "$OUT/ime-page.json"
		sed 's/^/  page: /' "$OUT/ime-page.json"
		sleep 2
		g "/boot/home/smoke/imeprobe $bpid" </dev/null > "$OUT/imeprobe.txt" 2>&1
		sed 's/^/  imeprobe: /' "$OUT/imeprobe.txt"
		python3 "$HERE/checks.py" ime-verdict "$OUT/ime-page.json" "$OUT/imeprobe.txt" "$DEV_PORT" > "$OUT/ime.txt"
		rc=$?
		sed 's/^/  /' "$OUT/ime.txt"
		python3 "$HERE/qmp.py" "$QMP_SOCK" screendump "$OUT/ime-screen.png" 2>/dev/null || true
		if [ "$rc" = 0 ]; then
			why=
			line="PASS  input method location reply  ($(grep 'inside the window' "$OUT/ime.txt" | sed 's/.*(\(.*\))$/\1/'))"
		else
			why="$(grep '^FAIL' "$OUT/ime.txt" | sed 's/^FAIL  //' | paste -sd ';' -)"
			[ -n "$why" ] || why="checks.py ime-verdict failed (see ime.txt)"
		fi
		hold
		stop_browser "$bpid" ime /boot/home/smoke/profile-ime
	fi
	if [ -n "$why" ]; then
		line="FAIL  input method location reply  ($why)"
		FAILS=$((FAILS + 1))
	fi
	echo "$line" >> "$RESULTS"
	log "  $line"
fi

g 'cat /boot/system/var/log/syslog' </dev/null > "$OUT/syslog.txt" 2>/dev/null

echo
echo "== R Chromium smoke test, $ARCH, $PKG"
cat "$RESULTS"
echo "== output: $OUT"
if [ "$FAILS" -gt 0 ]; then
	echo "== FAIL ($FAILS of $CHECKS checks)"
	exit 1
fi
echo "== PASS ($CHECKS checks)"
exit 0
