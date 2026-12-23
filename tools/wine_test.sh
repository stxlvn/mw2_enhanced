#!/bin/bash
# The mod's winmm.dll under a real Wine or Proton, without the game: does it get into a program named iw4sp.exe (tools/wine_stub.c), and does the line that
# content/release/mw2coop-linux.sh writes make the difference? Linux only (.github/workflows/linux.yml runs it); about a minute.
#   tools/wine_test.sh <the stand-in's exe> <archive of the mod> wine
#   tools/wine_test.sh <the stand-in's exe> <archive of the mod> <folder of a Proton>
# NOT checked here: the game itself. It needs a PC with Linux, a graphics card and the game.
set -eu
cd "$(dirname "$0")/.."
STUB=$1 ZIP=$(realpath "$2") RUNNER=$3
T=$(mktemp -d "$HOME/mw2coop-wine.XXXXXX"); trap 'kill $XVFB 2>/dev/null; rm -rf "$T" || true' EXIT # (in the home, as Steam's own library is)
XVFB=
if [ -z "${DISPLAY:-}" ]; then # a screen, as every player has: without one Proton 11 never ends a program that opened a window (the restart helper's rundll32)
	Xvfb :77 -screen 0 1280x720x24 > /dev/null 2>&1 & XVFB=$!
	export DISPLAY=:77
	sleep 1
fi
FAILS=0
check() { what=$1; shift; if "$@"; then echo "PASS: $what"; else echo "FAIL: $what"; FAILS=$((FAILS + 1)); fi; }
no() { if "$@"; then return 1; else return 0; fi; }

DATA=$T/steamapps/compatdata/10180; PFX=$DATA/pfx; GAME="$T/steamapps/common/Call of Duty Modern Warfare 2"
mkdir -p "$DATA" "$GAME"
cp "$STUB" "$GAME/iw4sp.exe"
export WINEDEBUG=${WINEDEBUG:--all}
if [ "$RUNNER" = wine ]; then
	export WINEPREFIX=$PFX
	SERVER=$(command -v wineserver || find /usr/lib /usr/lib64 -name 'wineserver*' -path '*wine*' \( -type f -o -type l \) 2>/dev/null | sort | head -n 1)
	launch() { ( cd "$GAME" && timeout 90 wine "$@" ); }
else
	# as Steam starts it (Proton's steam.exe), without the container: Proton's own script makes the prefix and sets WINEDLLOVERRIDES for its own DLLs.
	# (With UMU_ID it goes through umu.exe, as Lutris and Heroic start games: the last run here)
	mkdir -p "$T/steam"
	export STEAM_COMPAT_DATA_PATH=$DATA STEAM_COMPAT_CLIENT_INSTALL_PATH=$T/steam SteamAppId=10180 SteamGameId=10180 PROTON_LOG=1 PROTON_LOG_DIR=$T
	SERVER=$(ls "$RUNNER"/files/bin/wineserver "$RUNNER"/dist/bin/wineserver 2>/dev/null | head -n 1)
	launch() { ( cd "$GAME" && timeout 90 python3 "$RUNNER/proton" waitforexitandrun "$@" ); }
fi
settle() { WINEPREFIX=$PFX timeout 40 "$SERVER" -w || { echo "(${SECONDS} s: programs of the prefix still run after 40 s)"; ps -eo pid,etimes,args | grep -i '\.exe' | grep -v grep | cut -c1-150; }; } # until the prefix's last program has ended and its registry is written
has() { grep -q -E "$1" "$GAME/$2" 2>/dev/null; }
env_launch() { WINEDLLOVERRIDES="winmm=n,b" UMU_ID=0 launch "$@"; }
slow() { sleep 45; echo "(still not back after 45 s:)"; ps -eo pid,ppid,etimes,stat,args --forest | sed -n '/wine_test/,$p' | cut -c1-200; tail -n 25 "$T/run.txt"; ls -l "$T"/*.log 2>/dev/null; tail -qn 60 "$T"/*.log 2>/dev/null | cut -c1-220; }
stub() { rm -f "$GAME/stub.txt" "$GAME/again.txt"; slow & w=$!; "$1" "$GAME/iw4sp.exe" > "$T/run.txt" 2>&1 < /dev/null || { echo "FAIL: the launch (exit $?)"; FAILS=$((FAILS + 1)); tail -n 20 "$T/run.txt"; }; kill $w 2>/dev/null; echo "(${SECONDS} s: the stand-in is back)"; settle; echo "(${SECONDS} s: the prefix is still)"; }

echo "wineserver: $SERVER"; [ -x "$SERVER" ] || { echo "no wineserver"; exit 1; }
echo "== $(basename "$STUB"), $(basename "$RUNNER"): the mod's files alone, nothing switched on"
python3 -I -m zipfile -e "$ZIP" "$GAME"
stub launch
check "the stand-in ran" has '^helper 1' stub.txt
check "Wine takes its own winmm.dll: the mod is not in (so the switch is needed)" has '^winmm system' stub.txt
check "... and wrote no log" no test -e "$GAME/mw2coop/mw2coop.log"
rm -f "$GAME/winmm.old"

echo "== the install script"
rm -rf "$GAME/mw2coop" "$GAME/winmm.dll"
check "it installs" sh content/release/mw2coop-linux.sh --game "$GAME" --zip "$ZIP"
grep -n -i -A3 '^\[software\\\\wine\\\\dlloverrides\]' "$PFX/user.reg" || true
stub launch
cat "$GAME/stub.txt" 2>/dev/null | sed 's/^/   /' || true
check "the mod's winmm.dll is in the program" has '^winmm mod' stub.txt
check "the clock runs through it" has '^time [1-9]' stub.txt
check "its log names Wine" has 'wine: Wine [0-9].* on Linux' mw2coop/mw2coop.log
check "the real winmm.dll is behind it" has 'proxy: real winmm at' mw2coop/mw2coop.log
home_known() { grep -q -x -F "home $(printf %s "$HOME" | tr / '\\')" "$GAME/stub.txt"; }
check "the player's Linux home is known (it goes out of the reports)" home_known
check "GitHub answers over TLS (the updater's way)" has '^github 200' stub.txt
check "a running winmm.dll can be replaced (the updater does it)" has '^replace 1 1' stub.txt
check "the restart helper starts the program again" has '^winmm mod' again.txt
echo "   log:"; grep -E 'wine:|proxy:|main' "$GAME/mw2coop/mw2coop.log" | cut -c1-200 | head -n 8 | sed 's/^/   /'

echo "== while a program of the prefix runs"
( launch "$GAME/iw4sp.exe" -hold 60000 > /dev/null 2>&1 & ) ; sleep 5
mkdir -p "$T/moved/steamapps/common" "$T/moved/steamapps/compatdata/10180"
ln -s "$GAME" "$T/moved/steamapps/common/game"; ln -s "$PFX" "$T/moved/steamapps/compatdata/10180/pfx"
refuses() { no sh content/release/mw2coop-linux.sh --game "$1" --setup > "$T/$2" 2>&1 && grep -q 'still running' "$T/$2"; } # (it waits 15 s for the game first)
refuses "$GAME" r1 & r1=$!
refuses "$T/moved/steamapps/common/game" r2 & r2=$!
check "the script refuses (Wine would write its registry over)" wait $r1
check "... also when the prefix is reached through a link" wait $r2
timeout 20 env WINEPREFIX="$PFX" "$SERVER" -k || true; settle

echo "== switched off by the script, then on by the launch option"
cp "$GAME/winmm.dll" "$T/winmm.dll"
check "it uninstalls" sh content/release/mw2coop-linux.sh --game "$GAME" --uninstall
cp "$T/winmm.dll" "$GAME/winmm.dll"
stub launch
check "after --uninstall Wine takes its own winmm.dll again" has '^winmm system' stub.txt
stub env_launch
check 'WINEDLLOVERRIDES="winmm=n,b": the mod is in' has '^winmm mod' stub.txt
check "... after the updater's restart too" has '^winmm mod' again.txt
check "... and the Linux home is known" home_known
if [ "$FAILS" = 0 ]; then echo "RESULT: PASS"; else echo "RESULT: FAIL ($FAILS)"; exit 1; fi
