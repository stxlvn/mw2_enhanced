#!/usr/bin/env python3
"""Fails on GSC the game's compiler does not take, in the mod's scripts and in the new text of its patches.

  python -I tools/check_gsc.py

The game does not say which line failed: a script that does not compile ends the level load and drops the game back to the menu (the log then shows "scrdebug: 0 script
functions mapped" and no level). What is checked: a keyword of the language used as a variable (2026-11-18: `in = ...` in a QA scenario, "script compile error, bad syntax"), a `?` outside strings and comments (GSC has no `a ? b : c`; 2026-11-17 a QA scenario's ternary stopped every co-op
level from loading), and the bracket balance of each file. Run by tools/pr_checks.py.
"""
import glob
import os
import re
import sys

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")


def code_only(text):
    """The text with strings and comments blanked (newlines kept, so line numbers stay)."""
    out, i, n = [], 0, len(text)
    while i < n:
        c = text[i]
        if text.startswith("//", i):
            j = text.find("\n", i)
            j = n if j < 0 else j
            out.append(" " * (j - i))
            i = j
        elif text.startswith("/*", i):
            j = text.find("*/", i + 2)
            j = n if j < 0 else j + 2
            out.append(re.sub(r"[^\n]", " ", text[i:j]))
            i = j
        elif c == '"':
            j = i + 1
            while j < n and text[j] != '"':
                j += 2 if text[j] == chr(92) else 1
            j = min(j + 1, n)
            out.append(re.sub(r"[^\n]", " ", text[i:j]))
            i = j
        else:
            out.append(c)
            i += 1
    return "".join(out)


KEYWORDS = "in if else for foreach while do switch case default break continue return wait waittill waittillframeend waittillmatch notify endon thread childthread true false undefined".split()
KEYWORD_AS_VAR = re.compile(r"(?<![\w.\]])(" + "|".join(KEYWORDS) + r")\s*=(?!=)")  # (an assignment: `thread [[ fn ]]()` is a call)


# functions other IW games have and this one lacks (2026-12-18: VectorCross in a QA scenario, "unknown function")
NOT_IN_GAME = re.compile(r"(?<![\w.])(VectorCross)\s*\(", re.I)


def check_text(name, text, bad, balance=True):
    code = code_only(text)
    for n, line in enumerate(code.split("\n"), 1):
        m = KEYWORD_AS_VAR.search(line)
        if m:
            bad.append("%s:%d: the keyword '%s' used as a variable (bad syntax)" % (name, n, m.group(1)))
        if "?" in line:
            bad.append("%s:%d: '?' outside a string (GSC has no a ? b : c)" % (name, n))
    for m in NOT_IN_GAME.finditer(code):
        bad.append("%s:%d: %s() does not exist in this game (the compiler stops with 'unknown function')" % (name, code.count("\n", 0, m.start()) + 1, m.group(1)))
    if balance:
        # a function defined twice in one file stops the compiler ("function 'x' already defined"; GSC names ignore case):
        # definitions start at column 0, statements are indented
        seen = {}
        for n, line in enumerate(code.split("\n"), 1):
            m = re.match(r"([A-Za-z_]\w*)\s*\([^;]*\)\s*$", line)
            if m:
                key = m.group(1).lower()
                if key in seen:
                    bad.append("%s:%d: function '%s' already defined at line %d" % (name, n, m.group(1), seen[key]))
                else:
                    seen[key] = n
        for o, c in ("()", "[]", "{}"):
            if code.count(o) != code.count(c):
                bad.append("%s: %d '%s' against %d '%s'" % (name, code.count(o), o, code.count(c), c))


def patch_new_texts(text):
    """The new texts of a patch file: what follows each "@@@ to" up to "@@@ end"."""
    return re.findall(r"^@@@ to\r?\n(.*?)^@@@ end", text, re.S | re.M)


REF = re.compile(r"\bmaps\\(\w+)::", re.I)


# The game's maps/_*.gsc scripts that only some levels' zones hold (the 64-bit Steam build's zones, extracted 2026-11-30): a name with "_" in front is not
# always a common script. 2026-11-29: maps\_mw2coop called maps\_mw2coop_boat, whose QA autopilot calls maps\_vehicle_spline_zodiac (Endgame's), and every
# other co-op level stopped with "Could not find script 'maps/_vehicle_spline_zodiac'"; this check let it through because of the "_".
ZONE_ONLY = set("""
_aftermath_player _barrett _blackhawk_minigun _blizzard _breach_explosive_left _breach_hinges_left _bridge_layer _c4 _casual_killer _climb _climb_anim
_credits _dynamic_run_speed _hand_signals _idle _idle_coffee _idle_lean_smoke _idle_phone _idle_sit_load_ak _idle_sleep _idle_smoke _javelin _juggernaut
_minigun _minigun_viewmodel _nightvision _patrol_anims _pmc _potted_plant _rambo _remotemissile _riotshield _sandstorm _slowmo_breach _snowmobile_friendly
_stealth _stealth_accuracy_friendly _stealth_animation_funcs _stealth_anims _stealth_behavior_enemy _stealth_behavior_friendly _stealth_behavior_system
_stealth_color_friendly _stealth_corpse_enemy _stealth_corpse_system _stealth_event_enemy _stealth_shared_utilities _stealth_smartstance_friendly
_stealth_threat_enemy _stealth_utility _stealth_visibility_enemy _stealth_visibility_friendly _stealth_visibility_system _stinger _swat_van_troops
_underwater _vehicle_spline_zodiac _zodiac_ai _zodiac_drive
""".split())


def level_reach(bad):
    """A script compiled on every level must not reach, through the mod's own scripts, a level's script (maps\\<level>::...): on any other level the compiler
    stops with "Could not find script 'maps/<level>'" and the level does not load (2026-11-17: a QA scenario called maps\\_mw2coop_oilrig::, which calls
    maps\\oilrig::, and every co-op level but Oil Rig failed). The roots: the mod's scripts every co-op level loads, and the mod's scripts the patches of the
    game's common scripts (maps/_*.gsc) call."""
    mod = {}
    for path in glob.glob(os.path.join(ROOT, "content", "scripts", "maps", "*.gsc")):
        name = os.path.splitext(os.path.basename(path))[0].lower()
        mod[name] = set(n.lower() for n in REF.findall(code_only(open(path, encoding="utf-8", errors="replace").read())))
    roots = {"_mw2coop", "_mw2coop_qa", "_mw2coop_dbg"} & set(mod)
    for path in glob.glob(os.path.join(ROOT, "content", "patches", "maps", "_*.patch")):
        if os.path.basename(path).split(".")[0].lower() in ZONE_ONLY:
            continue  # (a patch of a script only some levels hold, maps\_climb's: what it calls is compiled on those levels only)
        for piece in patch_new_texts(open(path, encoding="utf-8", errors="replace").read()):
            roots |= set(n.lower() for n in REF.findall(code_only(piece))) & set(mod)
    for root in sorted(roots):
        seen, todo, via = {root}, [root], {root: root}
        while todo:
            f = todo.pop()
            for r in mod.get(f, ()):
                if not r.startswith("_") or (r in ZONE_ONLY and r not in mod):
                    bad.append("content/scripts/maps/%s.gsc is compiled on every level (%s) and calls maps\\%s:: (the level's own script)" % (f, via[f], r))
                elif r in mod and r not in seen:
                    seen.add(r)
                    via[r] = via[f] + " -> " + r
                    todo.append(r)


def qa_stub(bad):
    """A session without a QA scenario gets a stub of maps/_mw2coop_qa.gsc that has only its entry points (src/scripts.c): a call from another script to a
    function the stub lacks is a compile error ("unknown function") on every level of every normal session (2026-11-18: maps\\_mw2coop_qa::bbcheck from
    _mw2coop.gsc, caught by a QA run before it was pushed)."""
    src = open(os.path.join(ROOT, "src", "scripts.c"), encoding="utf-8", errors="replace").read()
    m = re.search(r"static const char stub\[\] = (.*?);\n", src, re.S)
    if not m:
        bad.append("src/scripts.c: the QA stub text was not found")
        return
    text = "".join(re.findall(r'"((?:[^"\\]|\\.)*)"', m.group(1))).replace("\\n", "\n").replace("\\t", "\t")
    have = set(re.findall(r"^(\w+)\s*\(", text, re.M))
    paths = glob.glob(os.path.join(ROOT, "content", "scripts", "**", "*.gsc"), recursive=True) + glob.glob(os.path.join(ROOT, "content", "patches", "**", "*.patch"), recursive=True)
    for path in paths:
        if os.path.basename(path).lower() == "_mw2coop_qa.gsc":
            continue
        code = code_only(open(path, encoding="utf-8", errors="replace").read())
        for fn in sorted(set(re.findall(r"\bmaps\\_mw2coop_qa::(\w+)", code, re.I))):
            if fn not in have:
                bad.append("%s calls maps\\_mw2coop_qa::%s, which the QA stub of src/scripts.c lacks (every level without a QA scenario would fail to compile)"
                           % (os.path.relpath(path, ROOT).replace(os.sep, "/"), fn))


def main():
    bad = []
    level_reach(bad)
    qa_stub(bad)
    for path in sorted(glob.glob(os.path.join(ROOT, "content", "scripts", "**", "*.gsc"), recursive=True)):
        check_text(os.path.relpath(path, ROOT).replace(os.sep, "/"), open(path, encoding="utf-8", errors="replace").read(), bad)
    for path in sorted(glob.glob(os.path.join(ROOT, "content", "patches", "**", "*.patch"), recursive=True)):
        name = os.path.relpath(path, ROOT).replace(os.sep, "/")
        for k, piece in enumerate(patch_new_texts(open(path, encoding="utf-8", errors="replace").read())):
            check_text("%s (new text %d)" % (name, k + 1), piece, bad, balance=False)
    if bad:
        print("GSC the game will not compile:")
        for b in bad:
            print("  " + b)
        return 1
    print("GSC checks passed (no '?' outside strings, brackets balanced)")
    return 0


sys.exit(main())
