"""Write the patch of maps/_introscreen.gsc: a level's intro (the mission title on black, the
slam zoom) holds player 1 still and without weapons; in co-op it holds every player (QA buttons,
2026-10-21: player 2 walked and took a pistol while player 1 was held under the title).
Usage: python -I gen_intro_patches.py <extracted gsc root> <mod content/patches/maps dir>"""
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gsc_patch import Patch  # noqa: E402

gsc_root, out_dir = sys.argv[1], sys.argv[2]

CALLS = [
    ('level.player FreezeControls(', 'maps\\_mw2coop::players_freeze_controls('),
    ('level.player DisableWeapons()', 'maps\\_mw2coop::players_disable_weapons()'),
    ('level.player EnableWeapons()', 'maps\\_mw2coop::players_enable_weapons()'),
]

p = Patch(gsc_root, 'common/maps/_introscreen.gsc', out_dir)
p.note('''1. Every intro that holds player 1 still or takes his weapons away does it to every player
   (maps\\_mw2coop::players_freeze_controls, players_disable_weapons, players_enable_weapons;
   player 1 alone outside co-op).''')
names = re.findall(r'^(\w+)\([^)\n]*\)\s*$', p.src, re.M)
done = []
for name in names:
    for old, new in CALLS:
        if old in p.func(name):
            p.subst(name, old, new)
            done.append(name)
assert 'trainer_intro' in done and 'introscreen_delay' in done, done

p.note('''2. In co-op the intro plays on the mission's first start only, not again after a restart at a
   checkpoint or a campaign continued from one (both start the level at a start point): the
   game's own skip for other starts, dev-only code (/# #/), runs (maps\\_mw2coop::intro_skipped).''')
body = p.func('introscreen_delay')
dev = re.search(r'\t/#\n(\tskipIntro = !is_default_start\(\);\n\tif \( GetDebugDvar\( "introscreen" \) == "0" \)\n\t\tskipIntro = true;\n)', body)
assert dev, 'introscreen_delay: no dev-only intro skip'
p.replace(dev.group(0), '\tskipIntro = maps\\_mw2coop::intro_skipped();\n')
end = re.search(r'\t\treturn;\n\t\}\n\t#/\n', p.func('introscreen_delay'))
assert end, 'introscreen_delay: no end of the dev block'
p.replace(end.group(0), '\t\treturn;\n\t}\n')
p.note('''3. The black screen of a mission's title is told to the native split screen (maps\\_mw2coop::intro_black), which shows one picture until it has gone.''')
p.subst('introscreen_generic_fade_in', 'introblack.foreground = true;', 'introblack.foreground = true;\n\tmaps\\_mw2coop::intro_black( true );')
p.subst('introscreen_generic_fade_in', 'wait fade_out_time;', 'wait fade_out_time;\n\tmaps\\_mw2coop::intro_black( false );')
p.subst('introscreen_delay', 'level.introblack.foreground = true;', 'level.introblack.foreground = true;\n\tmaps\\_mw2coop::intro_black( true );')
p.subst('introscreen_delay', 'level.introblack.alpha = 0;', 'level.introblack.alpha = 0;\n\tthread maps\\_mw2coop::intro_black_off_after( 1.5 );')
p.note('''4. The title lines are marked with the sort 1.0078125 instead of 1 (the same order): the native split screen draws a marked element once, over the whole picture, the size it has in
   single player (src/native.c, hudelem_hook).''')
p.subst('_CornerLineThread', 'hudelem.sort = 1;', 'hudelem.sort = 1.0078125;')
p.subst('introscreen_create_line', 'level.introstring[ index ].sort = 1;', 'level.introstring[ index ].sort = 1.0078125;')
p.note('''5. The looks add-on's fitting room opens at the mission's start, and the mission waits for it (owner, 2026-12-15): the title, and the level's intro
   with it, starts once the room has closed (maps\\_mw2coop_looks::intro_wait; at once without the add-on, or when the room does not open). The
   shared title lines and black or white screen wait too, for a level that starts them itself (Contingency).''')
p.replace('the level.start_point gets set.\n\twaittillframeend;\n\twaittillframeend;\n',
          'the level.start_point gets set.\n\twaittillframeend;\n\twaittillframeend;\n\tmaps\\_mw2coop_looks::intro_wait();\n')
# (a level whose intro does not go through introscreen_delay, as Contingency's black screen and title lines from its start function, waits in the
# shared parts: the title lines and the black or white screen; QA 2026-12-15: Contingency's room opened on its black screen)
p.replace('introscreen_feed_lines( lines )\n{\n',
          'introscreen_feed_lines( lines )\n{\n\tmaps\\_mw2coop_looks::intro_wait();\n')
# (a level with no title of its own: main's default notifies the intro's end after four frames, and the level's scripts waiting for it went on before
# the room opened; QA 2026-12-15, Contingency)
p.replace("\tdefault:\n\t\t// Shouldn't do a notify without a wait statement before it, or bad things can happen when loading a save game.\n",
          "\tdefault:\n\t\tmaps\\_mw2coop_looks::intro_wait();\n\t\t// Shouldn't do a notify without a wait statement before it, or bad things can happen when loading a save game.\n")
p.replace('introscreen_generic_fade_in( shader, pause_time, fade_out_time, fade_in_time )\n{\n',
          'introscreen_generic_fade_in( shader, pause_time, fade_out_time, fade_in_time )\n{\n\tmaps\\_mw2coop_looks::intro_wait();\n')
p.write('_introscreen.gsc.patch', '''
mw2coop patch for maps/_introscreen.gsc (Modern Warfare 2, 64-bit Steam build). Generated by
tools/gen_intro_patches.py; do not edit by hand.''')
print('functions:', ' '.join(sorted(set(done))))
