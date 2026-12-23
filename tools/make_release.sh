#!/bin/sh
# Build the release archive: an optimized, stripped winmm.dll, the mod's scripts and patches,
# the fonts (SIL OFL, with their licenses), the firewall helper script and INSTALL.txt, ready to copy into the game folder.
# Usage: tools/make_release.sh <version> [x86]   e.g. tools/make_release.sh v0.2.0-alpha
#   x86:  the experimental archive for the older 32-bit game (build/x86/winmm.dll, INSTALL-x86.txt)
# Output: dist/mw2coop-<version>[-x86].zip; its SHA-256 is printed (no .sha256 file beside it: owner, 2026-12-16; GitHub gives each release file's SHA-256, and the in-game updater checks the archive against it, src/update.c)
set -e
cd "$(dirname "$0")/.."
VERSION=${1:?version, e.g. v0.2.0-alpha}
case "$2" in
'')	MW2COOP_VERSION=$VERSION sh build.sh release
	DLL=build/winmm.dll; NAME=$VERSION; INSTALL=content/release/INSTALL.txt ;;
x86)	MW2COOP_VERSION=$VERSION sh build.sh x86 release
	DLL=build/x86/winmm.dll; NAME=$VERSION-x86; INSTALL=content/release/INSTALL-x86.txt ;;
*)	echo "unknown build $2 (x86)"; exit 1 ;;
esac
# the release DLL must not carry local paths (debug info, pdb names): a Windows profile path, a Linux home or a pdb name. Not the bare word "users": the
# console's dvar descriptions (src/dvar_descriptions_gen.h) say "number of users", and the nightly of 72f44bb stopped on it (2026-11-22)
if grep -a -q -i -E -e '[a-z]:[\\/]users[\\/]' -e '/home/' -e '\.pdb' $DLL; then
	echo "release winmm.dll contains local paths or a pdb name"; exit 1
fi
OUT=dist/mw2coop-$NAME
rm -rf "$OUT" "$OUT.zip" "$OUT.zip.sha256"
mkdir -p "$OUT/mw2coop"
cp $DLL "$OUT/winmm.dll"
cp -r content/scripts content/patches content/fonts "$OUT/mw2coop/"
# (no settings.ini in the archive: the mod makes it at the first start of the game, and an update never overwrites the player's)
cp content/release/mw2coop-firewall.ps1 "$OUT/mw2coop/"
cp content/release/mw2coop-linux.sh "$OUT/mw2coop/" # (the Linux install script: in mw2coop\, since the updaters of 1.6.0 and later take no other file at the top)
mkdir -p "$OUT/mw2coop/localizedstrings"
cp content/release/localizedstrings/*.str "$OUT/mw2coop/localizedstrings/"
cp content/release/missions.csv "$OUT/mw2coop/"
cp content/release/menus.menu "$OUT/mw2coop/"
cp content/release/logo-enhanced.tga "$OUT/mw2coop/"
cp content/release/about-icons.tga "$OUT/mw2coop/"
case "$2" in x86) cp content/release/addresses-x86.txt "$OUT/mw2coop/" ;; *) cp content/release/addresses-x64.txt "$OUT/mw2coop/" ;; esac
# SDL3 for the pads that are not Xbox pads (src/pads.c): the official release's DLL, checked by SHA-256 (tools/sdl3.sh), with its zlib license
case "$2" in x86) SA=x86 ;; *) SA=x64 ;; esac
SDL=$(sh tools/sdl3.sh $SA)
cp "$SDL" "$OUT/mw2coop/SDL3.dll"
cp "$(dirname "$SDL")/LICENSE.txt" "$OUT/mw2coop/SDL3-LICENSE.txt"
sed "s/{VERSION}/$VERSION/" $INSTALL | sed 's/$/\r/' > "$OUT/INSTALL.txt"
sed 's/$/\r/' LICENSE > "$OUT/LICENSE.txt"
# GPL-3.0-or-later after v1.7.5: its notice with the section 7 permission, and the MIT notice of the code up to v1.7.5, inside mw2coop\ (the in-game updater of
# 1.6.0 to 1.7.5 takes only its known files at the top of an archive, src/updcore.c upd_safe_path)
sed 's/$/\r/' NOTICE > "$OUT/mw2coop/NOTICE.txt"
sed 's/$/\r/' LICENSE-MIT > "$OUT/mw2coop/LICENSE-MIT.txt"
# the manifest the in-game updater reads (src/update.c): the release, then "<sha256> <path>" for every file of the archive; the next update moves out a file
# this release had and the next one has not (when the player did not change it)
python -I -c "
import hashlib, os, sys
root, version = sys.argv[1], sys.argv[2]
lines = ['mw2coop release ' + version]
for d, _, files in os.walk(root):
    for f in sorted(files):
        p = os.path.join(d, f)
        rel = os.path.relpath(p, root).replace(os.sep, chr(92))
        if rel != 'mw2coop' + chr(92) + 'release.txt':
            lines.append(hashlib.sha256(open(p, 'rb').read()).hexdigest() + ' ' + rel)
open(os.path.join(root, 'mw2coop', 'release.txt'), 'w', newline='').write(''.join(l + chr(13) + chr(10) for l in lines))
" "$OUT" "$VERSION"
( cd dist && python -I -c "
import os, sys, zipfile
root = sys.argv[1]
with zipfile.ZipFile(root + '.zip', 'w', zipfile.ZIP_DEFLATED) as z:
    for d, _, files in os.walk(root):
        for f in sorted(files):
            p = os.path.join(d, f)
            z.write(p, os.path.relpath(p, root))
" "mw2coop-$NAME" )
echo "mw2coop-$NAME.zip sha256: $(sha256sum "$OUT.zip" | cut -d' ' -f1)"
echo "winmm.dll sha256: $(sha256sum $DLL | cut -d' ' -f1)"
