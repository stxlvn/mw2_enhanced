#!/bin/sh
# Tests of the Linux install script (content/release/mw2coop-linux.sh) on made-up Steam libraries: no game, no Proton, no network.
#   sh tools/test_linux_install.sh           (a few seconds; Linux, or Git Bash on Windows)
#   MW2COOP_TEST_NET=1 sh tools/...          also installs the newest release from GitHub into the made-up library
# Whether a real Wine takes the line the script writes is tools/wine_test.sh's part.
set -eu
cd "$(dirname "$0")/.."
SCRIPT=$PWD/content/release/mw2coop-linux.sh
SHELL_UNDER_TEST=${SHELL_UNDER_TEST:-sh}
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
FAILS=0
ok() { if [ "$1" = 0 ]; then echo "PASS: $2"; else echo "FAIL: $2"; FAILS=$((FAILS + 1)); fi; }
check() { what=$1; shift; if "$@"; then ok 0 "$what"; else ok 1 "$what"; fi; }
no() { if "$@"; then return 1; else return 0; fi; }
unset LC_ALL LC_MESSAGES; export LANG=C

exe() { # exe <file> <machine as octal bytes>: a header with just what the script reads
	{ printf 'MZ'; head -c 58 /dev/zero; printf '\100\000\000\000'; printf 'PE\000\000'; printf "$2"; } > "$1"
}
archive() { # archive <version> <folder> <extra script or nothing>
	rm -rf "$2"; mkdir -p "$2/mw2coop/scripts"
	echo "dll $1" > "$2/winmm.dll"; echo "install $1" > "$2/INSTALL.txt"; echo "license" > "$2/LICENSE.txt"
	echo "script $1" > "$2/mw2coop/scripts/a.gsc"; [ -z "$3" ] || echo "only here" > "$2/mw2coop/scripts/$3"
	{
		printf 'mw2coop release %s\r\n' "$1"
		( cd "$2" && find . -type f ! -name release.txt | sed 's/^\.\///' | while read -r f; do printf '%s %s\r\n' "$(sha256sum < "$f" | cut -d ' ' -f 1)" "$(printf %s "$f" | tr / '\\')"; done )
	} > "$2/mw2coop/release.txt"
	( cd "$2" && python3 -I -c 'import os, sys, zipfile
with zipfile.ZipFile(sys.argv[1], "w") as z:
    for d, _, files in os.walk("."):
        for f in files: z.write(os.path.join(d, f))' "$2.zip" 2>/dev/null || python -I -c 'import os, sys, zipfile
with zipfile.ZipFile(sys.argv[1], "w") as z:
    for d, _, files in os.walk("."):
        for f in files: z.write(os.path.join(d, f))' "$(cygpath -m "$2.zip" 2>/dev/null || echo "$2.zip")" )
}
steam() { # steam <home> <root of steam> <library> <machine>: a library with a space in its name, listed in libraryfolders.vdf
	mkdir -p "$1/$2/steamapps" "$3/steamapps/common/Call of Duty Modern Warfare 2"
	printf '"libraryfolders"\n{\n\t"0"\n\t{\n\t\t"path"\t\t"%s"\n\t}\n\t"1"\n\t{\n\t\t"path"\t\t"%s"\n\t}\n}\n' "$1/$2" "$3" > "$1/$2/steamapps/libraryfolders.vdf"
	printf '"AppState"\n{\n\t"appid"\t\t"10180"\n\t"installdir"\t\t"Call of Duty Modern Warfare 2"\n}\n' > "$3/steamapps/appmanifest_10180.acf"
	GAME="$3/steamapps/common/Call of Duty Modern Warfare 2"; PFX="$3/steamapps/compatdata/10180/pfx"
	exe "$GAME/iw4sp.exe" "$4"
}
prefix() { mkdir -p "$PFX"; printf '%s' "$1" > "$PFX/user.reg"; }
run() { home=$1; shift; HOME=$home $SHELL_UNDER_TEST "$SCRIPT" "$@" > "$T/out" 2>&1; }
lines() { grep -c -i '"winmm"="native,builtin"' "$PFX/user.reg" || true; }
in_section() { # the line stands in [Software\\Wine\\DllOverrides]
	awk '/^\[/ { on = index($0, "[Software\\\\Wine\\\\DllOverrides]") == 1 } on && $0 == "\"winmm\"=\"native,builtin\"" { f = 1 } END { exit !f }' "$PFX/user.reg"
}
A64='\144\206' A32='\114\001'
WITH='WINE REGISTRY Version 2
;; All keys relative to \\User\\S-1-5-21-0-0-0-1000

#arch=win64

[Software\\Wine\\DllOverrides] 1700000000
#time=1da1b2c3d4e5f60
"*dotnetfx35.exe"="builtin"
"winmm"="builtin"

[Software\\Wine\\Drivers] 1700000001
#time=1da1b2c3d4e5f61
"Audio"="pulse"
'
WITHOUT='WINE REGISTRY Version 2

[Environment] 1700000000
"TEMP"="C:\\users\\steamuser\\Temp"
'
archive v9.0.0 "$T/new" ""; archive v8.0.0 "$T/old" gone.gsc

echo "== Steam's own package, library on another disk, 64-bit game, a prefix with a DllOverrides section"
H=$T/h1; steam "$H" .local/share/Steam "$T/sd card" "$A64"; prefix "$WITH"
run "$H" --zip "$T/old.zip" || { cat "$T/out"; }
check "the game is found through libraryfolders.vdf" grep -q "The game: $GAME" "$T/out"
check "the files are there" cmp -s "$T/old/winmm.dll" "$GAME/winmm.dll"
check "one winmm line, in the DllOverrides section" test "$(lines)" = 1; check "... in that section" in_section
check "the old value of winmm is gone" no grep -q '"winmm"="builtin"' "$PFX/user.reg"
check "the other lines are as they were" test "$(grep -v winmm "$PFX/user.reg")" = "$(printf '%s' "$WITH" | grep -v winmm)"
check "a copy of user.reg from before is kept" test "$(cat "$PFX/user.reg.before-mw2coop")" = "$(printf '%s' "$WITH")"
echo "mine" > "$GAME/mw2coop/settings.ini"; echo "changed" > "$GAME/mw2coop/scripts/kept.gsc"; cp "$PFX/user.reg" "$T/reg1"
run "$H" --zip "$T/new.zip" || cat "$T/out"
check "an update: the new files" cmp -s "$T/new/winmm.dll" "$GAME/winmm.dll"
check "an update: a file only the old release had is gone" no test -e "$GAME/mw2coop/scripts/gone.gsc"
check "an update: settings.ini and the player's own files stay" test "$(cat "$GAME/mw2coop/settings.ini" "$GAME/mw2coop/scripts/kept.gsc" | tr '\n' ' ')" = "mine changed "
check "a second run changes nothing in user.reg" cmp -s "$T/reg1" "$PFX/user.reg"
run "$H" --uninstall || cat "$T/out"
check "uninstall: winmm.dll and the scripts are gone" no test -e "$GAME/winmm.dll" -o -e "$GAME/mw2coop/scripts/a.gsc"
check "uninstall: settings.ini stays" test -f "$GAME/mw2coop/settings.ini"
check "uninstall: no winmm line is left" test "$(lines)" = 0
check "uninstall: the game's exe stays" test -f "$GAME/iw4sp.exe"

echo "== Flatpak's Steam, 32-bit game, a prefix without the section"
H=$T/h2; steam "$H" .var/app/com.valvesoftware.Steam/.local/share/Steam "$H/.var/app/com.valvesoftware.Steam/.local/share/Steam" "$A32"; prefix "$WITHOUT"
run "$H" --zip "$T/new.zip" || cat "$T/out"
check "installed" test -f "$GAME/mw2coop/release.txt"; check "the section is added with the line" in_section
check "the old lines are as they were" test "$(head -n 4 "$PFX/user.reg")" = "$(printf '%s' "$WITHOUT")"

echo "== no prefix yet, another mod's winmm.dll in the game's folder"
H=$T/h3; steam "$H" .steam/steam "$H/.steam/steam" "$A64"; echo "other mod" > "$GAME/winmm.dll"
run "$H" --zip "$T/new.zip" || cat "$T/out"
check "the launch option is shown" grep -q 'WINEDLLOVERRIDES="winmm=n,b" %command%' "$T/out"
check "the other mod's file is kept" test "$(cat "$GAME/winmm.dll.before-mw2coop")" = "other mod"
prefix "$WITHOUT"; run "$H" --setup || cat "$T/out"
check "--setup after the first start switches it on" in_section
run "$H" --uninstall || cat "$T/out"
check "uninstall gives the other mod's file back" test "$(cat "$GAME/winmm.dll")" = "other mod"
check "... and leaves its override on" in_section

echo "== refusals"
mkdir -p "$T/h4"; check "no game: an error" no run "$T/h4" --zip "$T/new.zip"; check "... that says so" grep -q "was not found" "$T/out"
H=$T/h1; GAME="$T/sd card/steamapps/common/Call of Duty Modern Warfare 2"
rm -rf "$T/bad"; cp -R "$T/new" "$T/bad"; echo "damaged" > "$T/bad/winmm.dll"
( cd "$T/bad" && python3 -I -m zipfile -c "$T/bad.zip" winmm.dll INSTALL.txt LICENSE.txt mw2coop 2>/dev/null || python -I -m zipfile -c "$(cygpath -m "$T/bad.zip")" winmm.dll INSTALL.txt LICENSE.txt mw2coop )
check "a damaged archive: an error" no run "$H" --zip "$T/bad.zip"; check "... and nothing is copied" no test -e "$GAME/winmm.dll"
( LANG=ru_RU.UTF-8; run "$T/h4" --zip "$T/new.zip" || true ); check "a Russian system gets Russian messages" grep -q "не найдена" "$T/out"

if [ "${MW2COOP_TEST_NET:-0}" = 1 ]; then
	echo "== the newest release from GitHub"
	mkdir "$T/limit" "$T/down" # two stand-ins for curl: GitHub's API refuses (60 questions an hour for one address), and no answer at all
	printf '#!/bin/sh\ncase "$*" in *api.github.com*) echo "asked" >> "%s"; exit 22 ;; esac\nexec "%s" "$@"\n' "$T/refused" "$(command -v curl)" > "$T/limit/curl"
	printf '#!/bin/sh\nexit 6\n' > "$T/down/curl"; chmod +x "$T/limit/curl" "$T/down/curl"
	newest() { # newest <name> <machine> <folder put before PATH>
		H=$T/net$1; steam "$H" .local/share/Steam "$H/.local/share/Steam" "$2"; prefix "$WITHOUT"
		( PATH=$3:$PATH; run "$H" ) || { cat "$T/out"; return 1; }
		sed 's/^/   /' "$T/out" | grep -i "downloading\|sha-256\|installed"
		test -f "$GAME/mw2coop/release.txt"
	}
	check "64 bits: installed, SHA-256 checked" newest 64 "$A64" /nowhere
	check "32 bits, the API refuses: installed from the release's page, SHA-256 checked" newest 32 "$A32" "$T/limit"
	check "... and the API was asked first" test -s "$T/refused"
	check "no network: an error" no newest none "$A64" "$T/down"; check "... that says so" grep -q "GitHub does not answer" "$T/out"
fi
if [ "$FAILS" = 0 ]; then echo "RESULT: PASS"; else echo "RESULT: FAIL ($FAILS)"; exit 1; fi
