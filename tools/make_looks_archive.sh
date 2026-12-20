#!/bin/sh
# Build the separate looks add-on archive of a release (owner, 2026-12-14: the character looks "as a separate add-on like DLSS"; 2026-12-16: "add the new
# add-on's build to the actions"): dist/mw2coop-looks-<version>.zip with mw2coop\looks\catalog.txt, INSTALL-LOOKS.txt and LICENSE.txt;
# its SHA-256 is printed (no .sha256 file beside it: owner, 2026-12-16; GitHub gives each release file's SHA-256, and the in-game updater checks the archive against it, src/update.c).
# Usage: tools/make_looks_archive.sh <version>        e.g. tools/make_looks_archive.sh v1.8.0
# The add-on is data only: its code is in the mod's winmm.dll (src/looks*.c, both builds; not in the iw4x-sp client) and does nothing without mw2coop\looks\catalog.txt. catalog.txt goes
# into the archive byte for byte: a network game's join check compares a fingerprint of mw2coop\looks on both PCs (src/modver.c), so every copy of one
# version must be the same. The nightly workflow makes one for each nightly.
set -e
cd "$(dirname "$0")/.."
VERSION=${1:?version, e.g. v1.8.0}
CAT=content/looks/catalog.txt
# every line: kind (head / body / hands), the model, its zone, the English name, the Russian name (src/looks.c reads it so; tools/make_looks_catalog.py makes it)
python -I - "$CAT" <<'PY'
import sys
lines = open(sys.argv[1], 'rb').read().decode('utf-8').splitlines()
bad = [i + 1 for i, l in enumerate(lines) if l and not l.startswith('#') and (len(l.split('\t')) != 5 or l.split('\t')[0] not in ('head', 'body', 'hands'))]
rows = [l for l in lines if l and not l.startswith('#')]
if bad or len(rows) < 100:
    sys.exit('catalog.txt: %d lines, bad lines %s' % (len(rows), bad[:10]))
print('catalog.txt: %d heads, %d bodies, %d first-person hands' % (sum(l.startswith('head\t') for l in rows), sum(l.startswith('body\t') for l in rows),
                                                              sum(l.startswith('hands\t') for l in rows)))
PY
# no local paths in what is published (the same check as tools/make_release.sh)
if grep -a -q -i -E -e '[a-z]:[\\/]users[\\/]' -e '/home/' $CAT; then
	echo "catalog.txt contains local paths"; exit 1
fi
OUT=dist/mw2coop-looks-$VERSION
rm -rf "$OUT" "$OUT.zip" "$OUT.zip.sha256"
mkdir -p "$OUT/mw2coop/looks"
cp $CAT "$OUT/mw2coop/looks/"
sed "s/{VERSION}/$VERSION/" content/release/looks/INSTALL-LOOKS.txt | sed 's/$/\r/' > "$OUT/INSTALL-LOOKS.txt"
# the add-on is part of the mod: GPL-3.0-or-later, the same LICENSE.txt as the main archive's
sed 's/$/\r/' LICENSE > "$OUT/LICENSE.txt"
( cd dist && python -I -c "
import os, sys, zipfile
root = sys.argv[1]
with zipfile.ZipFile(root + '.zip', 'w', zipfile.ZIP_DEFLATED) as z:
    for d, _, files in os.walk(root):
        for f in sorted(files):
            p = os.path.join(d, f)
            z.write(p, os.path.relpath(p, root))
" "mw2coop-looks-$VERSION" )
echo "mw2coop-looks-$VERSION.zip sha256: $(sha256sum "$OUT.zip" | cut -d' ' -f1)"
