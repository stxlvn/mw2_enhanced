#!/bin/sh
# Modern Warfare 2 Enhanced on Linux and Steam Deck (the game runs in Steam's Proton).
#
#   sh mw2coop-linux.sh                install the mod, or update it, and switch it on in Proton
#   sh mw2coop-linux.sh --setup        only switch it on (the files are already in the game's folder)
#   sh mw2coop-linux.sh --uninstall    take the mod out again (your settings, saves and logs stay)
#
#   --game <folder>   the folder with iw4sp.exe, when the script does not find it
#   --zip <archive>   install this archive instead of the newest release
#   --x86             the 32-bit archive (for the iw4x-sp client)
#
# What it does: finds the game in your Steam libraries, downloads the newest release from GitHub, checks its SHA-256, copies winmm.dll and the mw2coop
# folder next to iw4sp.exe, and writes one line into the game's own Proton prefix (user.reg): "winmm"="native,builtin". Without that line Wine takes its
# own winmm.dll and the mod never starts. The same can be done by hand with the game's launch options in Steam:
#   WINEDLLOVERRIDES="winmm=n,b" %command%
# It needs no root and changes nothing outside the game's folder and its prefix.
set -eu

REPO=stxlvn/mw2_enhanced
APP=10180
OPTION='WINEDLLOVERRIDES="winmm=n,b" %command%'

case "${LC_ALL:-${LC_MESSAGES:-${LANG:-}}}" in ru*) RU=1 ;; *) RU= ;; esac
say() { if [ -n "$RU" ]; then printf '%s\n' "$2"; else printf '%s\n' "$1"; fi; }
die() { say "ERROR: $1" "ОШИБКА: $2" >&2; exit 1; }
have() { command -v "$1" >/dev/null 2>&1; }

MODE=install GAME= ZIP= X86=
while [ $# -gt 0 ]; do
	case "$1" in
	--setup) MODE=setup ;;
	--uninstall) MODE=uninstall ;;
	--x86) X86=1 ;;
	--game) [ $# -ge 2 ] || die "--game needs a folder" "после --game нужна папка"; GAME=${2%/}; shift ;;
	--zip) [ $# -ge 2 ] || die "--zip needs a file" "после --zip нужен файл"; ZIP=$2; shift ;;
	-h | --help) sed -n '2,/^set -eu/p' "$0" | sed '$d; s/^# \{0,1\}//'; exit 0 ;;
	*) die "unknown option $1 (see --help)" "неизвестный ключ $1 (см. --help)" ;;
	esac
	shift
done
for tool in awk sed od sha256sum mktemp; do
	have $tool || die "the program '$tool' is missing: install it and try again" "не хватает программы «$tool»: установите её и повторите"
done

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
trap 'exit 1' HUP INT TERM

# ---- the game

# every Steam library of this user: the package's, Flatpak's and Snap's Steam, and the libraries each of them lists (an SD card, a second disk)
libraries() {
	for root in "$HOME/.steam/steam" "$HOME/.steam/root" "$HOME/.local/share/Steam" "$HOME/.var/app/com.valvesoftware.Steam/.local/share/Steam" \
		"$HOME/.var/app/com.valvesoftware.Steam/data/Steam" "$HOME/snap/steam/common/.local/share/Steam"; do
		[ -d "$root/steamapps" ] || continue
		printf '%s\n' "$root"
		[ -f "$root/steamapps/libraryfolders.vdf" ] || continue
		sed -n 's/^[[:space:]]*"path"[[:space:]]*"\(.*\)"[[:space:]]*$/\1/p' "$root/steamapps/libraryfolders.vdf"
	done
}

PREFIX=
if [ -z "$GAME" ]; then
	libraries > "$TMP/libraries"
	while IFS= read -r lib; do
		manifest=$lib/steamapps/appmanifest_$APP.acf
		[ -f "$manifest" ] || continue
		dir=$(sed -n 's/^[[:space:]]*"installdir"[[:space:]]*"\(.*\)"[[:space:]]*$/\1/p' "$manifest" | head -n 1)
		if [ -n "$dir" ] && [ -f "$lib/steamapps/common/$dir/iw4sp.exe" ]; then
			GAME=$lib/steamapps/common/$dir
			break
		fi
	done < "$TMP/libraries"
	[ -n "$GAME" ] || die "Modern Warfare 2 (2009) was not found in your Steam libraries: install it, or give its folder with --game" \
		"Modern Warfare 2 (2009) не найдена в библиотеках Steam: установите её или укажите папку ключом --game"
fi
[ -f "$GAME/iw4sp.exe" ] || die "there is no iw4sp.exe in $GAME" "в папке $GAME нет iw4sp.exe"
say "The game: $GAME" "Игра: $GAME"
case "$GAME" in */steamapps/common/*) PREFIX=${GAME%/common/*}/compatdata/$APP/pfx ;; esac

# Is a program of this prefix still running? Wine's server keeps the registry in memory and writes user.reg over when it ends, so a line put in meanwhile
# would be lost. Its working folder carries the prefix's device and inode number.
prefix_busy() {
	[ -d "$PREFIX" ] || return 1
	id=$(printf 'server-%x-%x' $(stat -L -c '%d %i' "$PREFIX"))
	for p in /proc/[0-9]*; do
		case "$(readlink "$p/cwd" 2>/dev/null || true)" in */"$id") return 0 ;; esac
	done
	return 1
}
if prefix_busy; then
	say "Waiting for the game to close ..." "Жду, пока игра закроется ..."
	i=0
	while prefix_busy; do # (Proton's own programs go some seconds after the game)
		i=$((i + 1))
		[ $i -le 15 ] || die "the game is still running: quit it and try again" "игра ещё запущена: закройте её и повторите"
		sleep 1
	done
fi

# ---- the line in the prefix's registry

# override set|unset: the prefix's user.reg with or without "winmm"="native,builtin" in [Software\\Wine\\DllOverrides]; every other line stays
override() {
	reg=$PREFIX/user.reg
	LC_ALL=C awk -v mode="$1" -v now="$(date +%s)" '
		function put() { if (mode == "set") print "\"winmm\"=\"native,builtin\""; want = 0 }
		{ low = tolower($0) }
		/^\[/ {
			if (want) put()
			inside = index(low, "[software\\\\wine\\\\dlloverrides]") == 1
			if (inside) seen = want = 1
			print; next
		}
		inside && want && /^#/ { print; next }
		inside && want { put() }
		inside && low ~ /^"\*?winmm(\.dll)?"=/ { next }
		{ print }
		END {
			if (want) put()
			if (!seen && mode == "set") { print ""; print "[Software\\\\Wine\\\\DllOverrides] " now; put() }
		}' "$reg" > "$TMP/user.reg"
	if cmp -s "$reg" "$TMP/user.reg"; then
		return 0
	fi
	[ -f "$reg.before-mw2coop" ] || cp -p "$reg" "$reg.before-mw2coop"
	cat "$TMP/user.reg" > "$reg" # (into the same file: its owner and rights stay)
}

switch_on() {
	if [ -n "$PREFIX" ] && [ -f "$PREFIX/user.reg" ]; then
		override set
		say "Proton: the mod's winmm.dll is switched on for this game." "Proton: winmm.dll мода включена для этой игры."
		say "Start the game from Steam as usual." "Запускайте игру из Steam как обычно."
	else
		say "One step is left. In Steam: the game's Properties > General > Launch Options, put in this line:" \
			"Остался один шаг. В Steam: Свойства игры > Общие > Параметры запуска, вставьте строку:"
		printf '\n    %s\n\n' "$OPTION"
		say "(The game has no Proton prefix yet. Or start it once without the mod, quit, and run this script again with --setup.)" \
			"(У игры ещё нет префикса Proton. Или запустите её один раз без мода, закройте и снова запустите этот скрипт с ключом --setup.)"
	fi
}

# ---- the mod's files

# "<sha256> <path>" for each file of the release that is in the game's folder (mw2coop\release.txt), with / in the paths
manifest() { sed 's/\r$//; s/\\/\//g' "$1" | awk 'length($1) == 64 && $1 !~ /[^0-9a-f]/ { print }'; }
sum() { sha256sum < "$1" | cut -d ' ' -f 1; }
# removes a file the release brought, unless it was changed since
drop() { if [ -f "$GAME/$2" ] && [ "$(sum "$GAME/$2")" = "$1" ]; then rm -f "$GAME/$2"; fi; }

if [ "$MODE" = setup ]; then
	[ -f "$GAME/winmm.dll" ] && [ -d "$GAME/mw2coop" ] || die "the mod is not in the game's folder (winmm.dll and mw2coop)" "мода нет в папке игры (winmm.dll и mw2coop)"
	switch_on
	exit 0
fi

if [ "$MODE" = uninstall ]; then
	[ -f "$GAME/mw2coop/release.txt" ] || die "mw2coop/release.txt is not there: delete winmm.dll and the mw2coop folder by hand" \
		"нет файла mw2coop/release.txt: удалите winmm.dll и папку mw2coop вручную"
	manifest "$GAME/mw2coop/release.txt" > "$TMP/old"
	while read -r hash path; do
		case "/$path/" in */../*) continue ;; esac
		drop "$hash" "$path"
	done < "$TMP/old"
	rm -f "$GAME/mw2coop/release.txt"
	if [ -f "$GAME/winmm.dll" ]; then
		say "winmm.dll is not the release's: it was left in place." "winmm.dll не из релиза: файл оставлен на месте."
	elif [ -f "$GAME/winmm.dll.before-mw2coop" ]; then
		mv "$GAME/winmm.dll.before-mw2coop" "$GAME/winmm.dll"
	elif [ -n "$PREFIX" ] && [ -f "$PREFIX/user.reg" ]; then
		override unset
	fi
	find "$GAME/mw2coop" -depth -type d -empty -exec rmdir {} \; 2>/dev/null || true
	say "The mod is out." "Мод удалён."
	if [ -d "$GAME/mw2coop" ]; then
		say "Your settings, saves and logs are still in $GAME/mw2coop: delete the folder if you do not want them." \
			"Ваши настройки, сохранения и логи остались в $GAME/mw2coop: удалите папку, если они не нужны."
	fi
	exit 0
fi

# the 64-bit or the 32-bit game: the machine type in the exe's header
at=$(od -An -tu4 -j60 -N4 "$GAME/iw4sp.exe" | tr -d ' ')
machine=$(od -An -tx1 -j$((at + 4)) -N2 "$GAME/iw4sp.exe" | tr -d ' ')
case "$machine" in
6486) SUFFIX= ;;
4c01) SUFFIX=-x86 ;;
*) die "iw4sp.exe is not a Windows program this script knows" "iw4sp.exe не похож на программу Windows" ;;
esac
if [ -n "$X86" ]; then SUFFIX=-x86; fi

fetch() { # fetch <address> <file>
	if have curl; then
		curl -fsSL --proto '=https' -A mw2coop-linux -o "$2" "$1"
	elif have wget; then
		wget -q --https-only -U mw2coop-linux -O "$2" "$1"
	else
		die "neither curl nor wget is installed" "не установлены ни curl, ни wget"
	fi
}
# asks GitHub for the newest release: sets tag, name (its archive for this game) and want (the archive's SHA-256)
newest() {
	tag= want=
	if fetch "https://api.github.com/repos/$REPO/releases/latest" "$TMP/release.json" 2>/dev/null; then
		# (the answer comes in one line or in many: one "key":"value" a line first)
		tr ',{}' '\n\n\n' < "$TMP/release.json" | sed 's/^[[:space:]]*//; s/^\("[a-z_]*"\)[[:space:]]*:[[:space:]]*/\1:/' > "$TMP/release.txt"
		tag=$(sed -n 's/^"tag_name":"\([A-Za-z0-9._-]*\)".*/\1/p' "$TMP/release.txt" | head -n 1)
		name=mw2coop-$tag$SUFFIX.zip
		want=$(awk -v name="$name" '
			/^"name":/ { on = $0 == "\"name\":\"" name "\"" }
			on && /^"digest":"sha256:/ { sub(/.*sha256:/, ""); sub(/".*/, ""); print; exit }' "$TMP/release.txt")
	fi
	[ -z "$tag" ] || return 0
	# that service answers 60 times an hour for one address, which many players may share (a provider's, a VPN's): then the release's own page, which has the same
	fetch "https://github.com/$REPO/releases/latest" "$TMP/page" || return 1
	tag=$(tr '"' '\n' < "$TMP/page" | sed -n 's|.*/releases/expanded_assets/\([A-Za-z0-9._-]*\)$|\1|p' | head -n 1)
	[ -n "$tag" ] || return 1
	name=mw2coop-$tag$SUFFIX.zip
	fetch "https://github.com/$REPO/releases/expanded_assets/$tag" "$TMP/page" || return 1
	want=$(tr '"<>' '\n\n\n' < "$TMP/page" | awk -v path="/releases/download/$tag/$name" '
		/\/releases\/download\// { on = substr($0, length($0) - length(path) + 1) == path }
		on && match($0, /sha256:[0-9a-f]+/) { print substr($0, RSTART + 7, RLENGTH - 7); exit }')
}
if [ -z "$ZIP" ]; then
	newest || die "GitHub does not answer: check the network, or give a downloaded archive with --zip" "GitHub не отвечает: проверьте сеть или укажите скачанный архив ключом --zip"
	[ ${#want} -eq 64 ] || die "the release $tag has no archive $name with a checksum" "в релизе $tag нет архива $name с контрольной суммой"
	say "Downloading $name ..." "Скачиваю $name ..."
	ZIP=$TMP/$name
	fetch "https://github.com/$REPO/releases/download/$tag/$name" "$ZIP" || die "the download failed" "скачать не удалось"
	[ "$(sum "$ZIP")" = "$want" ] || die "the archive's SHA-256 is not the one GitHub gives: nothing was installed" \
		"SHA-256 архива не совпадает с указанной на GitHub: ничего не установлено"
	say "SHA-256 is right: $want" "SHA-256 совпадает: $want"
fi
[ -f "$ZIP" ] || die "there is no file $ZIP" "нет файла $ZIP"

mkdir "$TMP/new"
if have unzip; then
	unzip -q "$ZIP" -d "$TMP/new"
elif have python3; then
	python3 -I -m zipfile -e "$ZIP" "$TMP/new"
elif have bsdtar; then
	bsdtar -xf "$ZIP" -C "$TMP/new"
else
	die "unzip is missing: install it and try again" "не хватает unzip: установите и повторите"
fi
[ -f "$TMP/new/winmm.dll" ] && [ -f "$TMP/new/mw2coop/release.txt" ] || die "this is not an archive of the mod" "это не архив мода"
manifest "$TMP/new/mw2coop/release.txt" > "$TMP/list"
while read -r hash path; do
	[ -f "$TMP/new/$path" ] && [ "$(sum "$TMP/new/$path")" = "$hash" ] || die "the archive is damaged: $path" "архив повреждён: $path"
done < "$TMP/list"

# a winmm.dll of another mod is kept; a file only the old release had goes (an old script left in mw2coop\scripts would still be used)
if [ -f "$GAME/winmm.dll" ] && [ ! -d "$GAME/mw2coop" ]; then
	mv "$GAME/winmm.dll" "$GAME/winmm.dll.before-mw2coop"
	say "Another mod's winmm.dll was there: it is now winmm.dll.before-mw2coop." "Там была winmm.dll другого мода: теперь это winmm.dll.before-mw2coop."
fi
if [ -f "$GAME/mw2coop/release.txt" ]; then
	manifest "$GAME/mw2coop/release.txt" > "$TMP/old"
	while read -r hash path; do
		case "/$path/" in */../*) continue ;; esac
		[ -f "$TMP/new/$path" ] || drop "$hash" "$path"
	done < "$TMP/old"
fi
cp -R "$TMP/new/mw2coop" "$GAME/"
for f in INSTALL.txt LICENSE.txt winmm.dll; do
	[ ! -f "$TMP/new/$f" ] || cp "$TMP/new/$f" "$GAME/$f"
done
version=$(sed -n '1s/^mw2coop release \([^[:space:]]*\).*/\1/p' "$GAME/mw2coop/release.txt")
say "Installed: Modern Warfare 2 Enhanced $version" "Установлено: Modern Warfare 2 Enhanced $version"
if [ -n "$X86" ]; then
	say "The iw4x-sp client is started outside Steam's own entry: put this into its launch options:" "Клиент iw4x-sp запускается отдельно: вставьте в его параметры запуска:"
	printf '\n    %s\n\n' "$OPTION"
fi
switch_on
