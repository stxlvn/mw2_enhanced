#!/bin/sh
# test copies never change the router: no UPnP forward (src/upnp.c); export MW2COOP_NOUPNP= (empty) to test UPnP itself, with the owner's yes
export MW2COOP_NOUPNP=${MW2COOP_NOUPNP-1}
# Run one QA scenario with two game copies on this PC: host (mw2-64) + client (mw2-64-b).
# Usage: tools/qa_pair.sh <scenario> [start point] [seconds in level] [map]
#   start point "@continue": the host runs mw2coop_continue (mission and start point from its
#   progress.txt) and the client gets no start point, as in a real session.
# Needs two test copies of the game (see README), Steam running and logged in. run_test.ps1 kills
# any iw4sp.exe outside the test root within 200 ms, so your real install is never run.
#   MW2COOP_TEST_ROOT  test root, POSIX path (default /d/coop-test)
#   MW2COOP_QA_WATCH   extra dvars or memory (@rva:size, *rva+off:size) to log on change
#   MW2COOP_QA_CMDS    extra commands.txt lines for both copies, separated by ";" (e.g. "!trace 342c88")
#   MW2COOP_QA_LATE    extra host lines run right after coopLaunch, ";"-separated (start with a !sleep)
#   MW2COOP_QA_LATE_CLIENT  the same for the client, run right after its join (64-bit and 32-bit pairs; start with a !sleep)
#   MW2COOP_GOD        host's mw2coop_god (default: unset = 1, god mode on; "restart" forces 0).
#                      Set on the host only: the client gets it from the host's launch packet.
#   MW2COOP_HOST_CMDS  extra host lines run in the lobby right before coopLaunch, ";"-separated
#                      (e.g. what the difficulty popup runs, to pick a difficulty on the host only)
#   MW2COOP_QA_MIXED   1: run even when the two copies' scripts, patches or DLL differ (refused by default)
SCEN=${1:?scenario}; START=${2:-}; LEVEL_S=${3:-60}; MAP=${4:-trainer}
GOD=${MW2COOP_GOD:-1}
[ "$SCEN" = "restart" ] && GOD=0
ROOT=${MW2COOP_TEST_ROOT:-/d/coop-test}
BITS=${MW2COOP_BITS:-64}
# a mixed pair (MW2COOP_BITS_HOST=64 MW2COOP_BITS_CLIENT=32 or the other way round) checks the 64<->32 cross play
HB=${MW2COOP_BITS_HOST:-$BITS}; CB=${MW2COOP_BITS_CLIENT:-$BITS}
A=$ROOT/mw2-$HB; B=$ROOT/mw2-$CB-b
# MW2COOP_IW4X=1: two copies of the iw4x-sp client (mw2-iw4x, mw2-iw4x-b), the 32-bit paths below
if [ "$MW2COOP_IW4X" = 1 ]; then BITS=32; HB=32; CB=32; A=$ROOT/mw2-iw4x; B=$ROOT/mw2-iw4x-b; fi
# MW2COOP_DIR_A / MW2COOP_DIR_B: any two copies (a folder with iw4x-sp.exe starts the iw4x client); with HB/CB the bits of each, e.g.
# iw4x host and official 32-bit client: MW2COOP_DIR_A=$ROOT/mw2-iw4x MW2COOP_DIR_B=$ROOT/mw2-32-b MW2COOP_BITS=32
[ -n "$MW2COOP_DIR_A" ] && A=$MW2COOP_DIR_A
[ -n "$MW2COOP_DIR_B" ] && B=$MW2COOP_DIR_B
# a [native] section in a copy'"'"'s settings.ini (left by run32.sh / run32lobby.sh) starts a split screen session in that copy: the pair would not be a pair
for d in "$A" "$B"; do
	if awk '/^\[/{s=tolower($0)} s=="[native]" && tolower($0) ~ /^players[ ]*=[ ]*[2-4]/{f=1} END{exit !f}' "$d/mw2coop/settings.ini" 2>/dev/null; then
		echo "REFUSED: $d/mw2coop/settings.ini has [native] players=2: that copy starts a split screen session, and a pair with it crashes at the level start (found 2026-11-10). Copy content/release/settings.ini over it first."
		exit 1
	fi
done
# both copies must run the same mod: a copy whose scripts or patches come from an older deploy (only winmm.dll swapped in by hand) makes the pair diverge
# from the first frame, which looks like a sync bug (2026-12-02: mw2-32-b kept older scripts, and every 32-bit pair "diverged" until deploy.sh ran on both).
# The DLL and its address file are compared when both sides have the same bits. MW2COOP_QA_MIXED=1 runs a pair with different mod content on purpose.
if [ "$MW2COOP_QA_MIXED" != 1 ]; then
	same="mw2coop/scripts mw2coop/patches mw2coop/missions.csv"
	if [ "$HB" = "$CB" ]; then
		case "$HB" in 32) same="$same winmm.dll mw2coop/addresses-x86.txt" ;; *) same="$same winmm.dll mw2coop/addresses-x64.txt" ;; esac
	fi
	bad=""
	for p in $same; do
		[ -e "$A/$p" ] || [ -e "$B/$p" ] || continue
		if [ -d "$A/$p" ] || [ -d "$B/$p" ]; then
			d=$(diff -rq "$A/$p" "$B/$p" 2>&1 | sed -e "s|$A/|host's |g" -e "s|$B/|client's |g" | head -5)
		elif cmp -s "$A/$p" "$B/$p"; then
			d=""
		else
			d="$p is not the same file in both copies"
		fi
		[ -n "$d" ] && bad="$bad
$d"
	done
	if [ -n "$bad" ]; then
		echo "REFUSED: $(basename "$A") and $(basename "$B") run different mod content, and such a pair diverges from the first frame:$bad"
		echo "Run deploy.sh for both copies (MW2COOP_BITS=32 for the 32-bit ones), or set MW2COOP_QA_MIXED=1 to test different versions on purpose."
		exit 1
	fi
fi
HERE=$(cd "$(dirname "$0")" && pwd -W)
# a copy left from an earlier run (a crashed one keeps its window) holds the ports, the log and winmm.dll
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$HERE/close_test_copies.ps1" -Root "$(cygpath -w "$ROOT")" | tr -d '\r'
HERE=$(cd "$(dirname "$0")" && pwd -W)
HOST_START="$START"; LAUNCH="set coop_mapName $MAP"
if [ "$START" = "@continue" ]; then HOST_START=""; START=""; LAUNCH="mw2coop_continue"; fi
# start point "@lobby": the menu's own path instead of the console's coopLaunch. The host's campaign lobby continues its newest save (mw2coop_online), the
# client joins it, both press Ready and the host presses Start (menus.c start_launch: the checkpoint both hold, or the question about a new game).
# "@lobbynew": the same with a new game of <map> (mw2coop_online <map>): the session makes a save of its own, with its checkpoints.
# MW2COOP_QA_LOBBY_WAIT: ms the host stays in the lobby before its Ready (default 36000; the client presses Ready 12 s after its join).
# MW2COOP_QA_LOBBY_CLIENT: lines the client runs in the lobby, 8 s after its join (";"-separated, e.g. "!shot lobby").
GO="coopLaunch"
if [ "$START" = "@lobby" ] || [ "$START" = "@lobbynew" ]; then
	LAUNCH="mw2coop_online"; [ "$START" = "@lobbynew" ] && LAUNCH="mw2coop_online $MAP"
	HOST_START=""; START=""
	LW=${MW2COOP_QA_LOBBY_WAIT:-36000}
	GO="!sleep $LW
mw2coop_ready
!sleep 1500
mw2coop_start
!sleep 10000
mw2coop_briefskip"
	LC=${MW2COOP_QA_LOBBY_CLIENT:-}
	MW2COOP_QA_LATE_CLIENT="!sleep 8000${LC:+;$LC};!sleep 4000;mw2coop_ready;!sleep 36000;mw2coop_briefskip${MW2COOP_QA_LATE_CLIENT:+;$MW2COOP_QA_LATE_CLIENT}"
fi
COMMON="!watch coop mapname sv_running specialops mw2coop_qa start mw2coop_god ${MW2COOP_QA_WATCH:-}
set mw2coop_qa $SCEN
set mw2coop_qa_phase \"\"
$(printf '%s' "${MW2COOP_QA_CMDS:-}" | tr ';' '
')"
LONG=$(( (LEVEL_S + 30) * 1000 ))
CLATE="$(printf '%s' "${MW2COOP_QA_LATE_CLIENT:-}" | tr ';' '
')"
LATE="$(printf '%s' "${MW2COOP_QA_LATE:-}" | tr ';' '
')"
HOSTCMDS="$(printf '%s' "${MW2COOP_HOST_CMDS:-}" | tr ';' '
')"
# the start point is set again in the lobby, right before coopLaunch: the first `set start` at the top of the file ran about 40 s before and the game's menu set-up had put its own "0"
# back (Oil Rig, 2026-11-11: the level began at the SDV ride instead of start "rig" and the breach scenario could not stand anyone at the doors)
if [ -n "$HOST_START" ]; then HOSTCMDS="set start \"$HOST_START\"
$HOSTCMDS"; fi
if [ "$HB" != "$CB" ]; then
	# mixed pair: the slower timings of the 64-bit game for both, the 32-bit prelude on the 32-bit side, the PC's own address
	OWN_IP=$(powershell.exe -NoProfile -Command "(Get-NetIPAddress -AddressFamily IPv4 | Where-Object { \$_.IPAddress -notlike '169.*' -and \$_.IPAddress -ne '127.0.0.1' } | Select-Object -First 1).IPAddress" | tr -d '')
	PRE_H=""; PRE_C=""
	[ "$HB" = 32 ] && PRE_H='set arcademode 0
set solo_play 0'
	[ "$CB" = 32 ] && PRE_C='set arcademode 0
set solo_play 0'
	printf '# host
%s
%s
set start "%s"
set mw2coop_god "%s"
!sleep 35000
%s
listen
!sleep 2000
%s
%s
%s
!sleep %d
' "$COMMON" "$PRE_H" "$HOST_START" "$GOD" "$LAUNCH" "$HOSTCMDS" "$GO" "$LATE" $LONG > $A/mw2coop/commands.txt
	printf '# client
%s
%s
set start "%s"
!sleep 20000
!xuid_add 1
!sleep 19000
mw2coop_join %s
!sleep %d
' "$COMMON" "$PRE_C" "$START" "$OWN_IP" $LONG > $B/mw2coop/commands.txt
elif [ "$BITS" = 32 ]; then
	# the 32-bit game: loads faster, needs the sign-in command before listening, and its join takes the PC's own address
	# (a loopback address makes the host ignore the client's heartbeat, see party.c)
	PRE='set arcademode 0
set solo_play 0'
	OWN_IP=$(powershell.exe -NoProfile -Command "(Get-NetIPAddress -AddressFamily IPv4 | Where-Object { \$_.IPAddress -notlike '169.*' -and \$_.IPAddress -ne '127.0.0.1' } | Select-Object -First 1).IPAddress" | tr -d '\r')
	printf '# host\n%s\n%s\nset start "%s"\nset mw2coop_god "%s"\n!sleep 8000\n%s\nlisten\n!sleep 2000\n%s\n%s\n%s\n!sleep %d\n' "$COMMON" "$PRE" "$HOST_START" "$GOD" "$LAUNCH" "$HOSTCMDS" "$GO" "$LATE" $LONG > $A/mw2coop/commands.txt
	printf '# client (QA: shifted XUID, join by address without a Steam lobby)\n%s\n%s\nset start "%s"\n!sleep 14000\n!xuid_add 1\n!sleep 6000\nmw2coop_join %s\n%s\n!sleep %d\n' "$COMMON" "$PRE" "$START" "$OWN_IP" "$CLATE" $LONG > $B/mw2coop/commands.txt
else
printf '# host\n%s\nset start "%s"\nset mw2coop_god "%s"\n!sleep 35000\n%s\nlisten\n!sleep 2000\n%s\n%s\n%s\n!sleep %d\n' "$COMMON" "$HOST_START" "$GOD" "$LAUNCH" "$HOSTCMDS" "$GO" "$LATE" $LONG > $A/mw2coop/commands.txt
printf '# client (QA: shifted XUID, join by address without a Steam lobby)\n%s\nset start "%s"\n!sleep 20000\n!xuid_add 1\n!sleep 19000\nmw2coop_join %s\n%s\n!sleep %d\n' "$COMMON" "$START" "${MW2COOP_JOIN_IP:-127.0.0.1}" "$CLATE" $LONG > $B/mw2coop/commands.txt
fi
rm -f $A/mw2coop/mw2coop.log $B/mw2coop/mw2coop.log
# A hang watchdog: when both logs stand still for 25 s (the games run in lockstep, so a hung copy stops the other too), ask
# both copies for the stacks of their threads (crash.c: the file mw2coop\dumpstacks) and keep them with the logs in
# $ROOT/hang-reports/<time>/. The run goes on and ends by its timeout as before. A copy that has not made its game window
# 120 s after its start is reported as a STARTUP HANG with its stacks, and the copies are closed (the tour then tries again).
(
	sleep 20
	while sleep 5; do
		for side in "$A" "$B"; do
			if grep -aq "no game window after 120 s" "$side/mw2coop/mw2coop.log" 2>/dev/null; then
				rm -f "$side/mw2coop/stacks.txt"; : > "$side/mw2coop/dumpstacks"
				sleep 3
				dir="$ROOT/hang-reports/$(date +%Y%m%d-%H%M%S)-start"
				mkdir -p "$dir"
				cp "$side/mw2coop/stacks.txt" "$dir/stuck-stacks.txt" 2>/dev/null
				cp "$A/mw2coop/mw2coop.log" "$dir/host.log"; cp "$B/mw2coop/mw2coop.log" "$dir/client.log"
				rm -f "$side/mw2coop/dumpstacks"
				echo "STARTUP HANG: $(basename "$side") never made its game window; stacks and logs in $dir"
				powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$HERE/close_test_copies.ps1" -Root "$(cygpath -w "$ROOT")" > /dev/null 2>&1
				exit 0
			fi
		done
		now=$(date +%s); [ -n "$WD_DEBUG" ] && echo "$(date +%T) wd a=$(( now - $(stat -c %Y "$A/mw2coop/mw2coop.log" 2>/dev/null || echo 0) )) b=$(( now - $(stat -c %Y "$B/mw2coop/mw2coop.log" 2>/dev/null || echo 0) ))" >> /tmp/wd.txt
		la=$(stat -c %Y "$A/mw2coop/mw2coop.log" 2>/dev/null || echo 0)
		lb=$(stat -c %Y "$B/mw2coop/mw2coop.log" 2>/dev/null || echo 0)
		# (not once the scenario is done on both: the copies are idle then, and closed by run_test.ps1)
		if [ "$hang_told" != 1 ] && [ "$la" -gt 0 ] && [ "$lb" -gt 0 ] && [ $((now - la)) -gt 25 ] && [ $((now - lb)) -gt 25 ] &&
			! { grep -aqE "qa: [0-9]+: ([a-z0-9_]+: )?done" "$A/mw2coop/mw2coop.log" && grep -aqE "qa: [0-9]+: ([a-z0-9_]+: )?done" "$B/mw2coop/mw2coop.log"; }; then
			rm -f "$A/mw2coop/stacks.txt" "$B/mw2coop/stacks.txt"
			: > "$A/mw2coop/dumpstacks"; : > "$B/mw2coop/dumpstacks"
			sleep 6
			dir="$ROOT/hang-reports/$(date +%Y%m%d-%H%M%S)"
			mkdir -p "$dir"
			cp "$A/mw2coop/stacks.txt" "$dir/host-stacks.txt" 2>/dev/null; cp "$B/mw2coop/stacks.txt" "$dir/client-stacks.txt" 2>/dev/null
			cp "$A/mw2coop/mw2coop.log" "$dir/host.log"; cp "$B/mw2coop/mw2coop.log" "$dir/client.log"
			echo "HANG: both copies stopped writing their logs; stacks and logs in $dir"
			hang_told=1   # once; the watch goes on, for a copy that never makes its window (STARTUP HANG above)
		fi
	done
) &
WATCHDOG=$!
TOTAL=$(( 50 + LEVEL_S ))
[ -n "$LW" ] && TOTAL=$(( TOTAL + LW / 1000 )) # (the lobby's wait comes before the level)
# MW2COOP_GAME_ARGS: extra arguments for both games (the Briefing mod: MW2COOP_EXE=iw4x-sp-briefing.exe MW2COOP_GAME_ARGS="+set fs_game mods/Briefing")
GAME_ARGS=(); [ -n "$MW2COOP_GAME_ARGS" ] && GAME_ARGS=(-GameArgs "$MW2COOP_GAME_ARGS")
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$HERE/run_test.ps1" -Tag "qa-$SCEN" -Timeout $TOTAL "${GAME_ARGS[@]}" -TestRoot "$(cygpath -w "$ROOT")" -Dirs "$(cygpath -w "$A"),$(cygpath -w "$B")" -DoneLogs "$(cygpath -w "$A/mw2coop/mw2coop.log"),$(cygpath -w "$B/mw2coop/mw2coop.log")" | grep -E "killing|exited|untouched|TOUCHED|WRONG|closing"
kill $WATCHDOG 2>/dev/null
for side in A B; do
	eval d=\$$side
	echo "=== $side ($( [ $side = A ] && echo host || echo client ))"
	grep -a -E "script:|qa:|progress:|scripts: .*(patches|mw2coop)|FAIL|watch: (mapname|coop|start)" $d/mw2coop/mw2coop.log | sed 's/^\([0-9:.]*\) \[[ 0-9]*\] /\1 /'
done
