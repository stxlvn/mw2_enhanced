# Makes content/looks/catalog.txt, the looks add-on's list of every head and body of the game, from the character research data
# (catalog.json: the game's character scripts, each with its body, its heads and the zones it is in; catalog_models.json: each model's zones and the
# smallest set of zones that has them all). Usage: python -I tools/make_looks_catalog.py <catalog.json> <catalog_models.json> <out catalog.txt>
#
# A line of catalog.txt: kind (head / body), the model, the zone it is built from (the first zone of that smallest set that has it), the English name, the
# Russian name, separated by tabs. The names come from the character scripts that use the model (faction and role words below); a model the game uses for
# several characters takes the first of them.
import json
import re
import sys

FACTIONS = [  # (prefix of the character script name, English, Russian), the longest prefix first
    ('hero_arctic_ghost', 'Ghost (arctic)', 'Гоуст (Арктика)'),
    ('hero_arctic_price', 'Price (arctic)', 'Прайс (Арктика)'),
    ('hero_arctic_soap', 'Soap (arctic)', 'Соуп (Арктика)'),
    ('hero_desert_price', 'Price (desert)', 'Прайс (пустыня)'),
    ('hero_forest_ghost_dmg', 'Ghost (wounded)', 'Гоуст (раненый)'),
    ('hero_forest_ghost', 'Ghost (forest)', 'Гоуст (лес)'),
    ('hero_gulag_price', 'Price (Gulag)', 'Прайс («Гулаг»)'),
    ('hero_nikolai', 'Nikolai', 'Николай'),
    ('hero_seal_soccom_ghost', 'Ghost (SEAL)', 'Гоуст («морской котик»)'),
    ('hero_seal_soccom_soap', 'Soap (SEAL)', 'Соуп («морской котик»)'),
    ('hero_seal_udt_ghost', 'Ghost (SEAL diver)', 'Гоуст (боевой пловец)'),
    ('hero_seal_udt_soap', 'Soap (SEAL diver)', 'Соуп (боевой пловец)'),
    ('hero_us_army_dunn', 'Dunn', 'Данн'),
    ('hero_us_army_foley', 'Foley', 'Фоули'),
    ('hero_zodiac_price', 'Price (boat)', 'Прайс (лодка)'),
    ('vil_faust_assist', "Rojas' assistant", 'Помощник Рохаса'),
    ('vil_faust_beaten', 'Rojas (beaten)', 'Рохас (избитый)'),
    ('vil_faust', 'Rojas', 'Рохас'),
    ('vil_makarov', 'Makarov', 'Макаров'),
    ('vil_shepherd', 'Shepherd', 'Шепард'),
    ('vip_pres', 'The President', 'Президент'),
    ('sp_usmc_ghillie_price', 'Price (ghillie suit)', 'Прайс (маскхалат)'),
    ('sp_pilot_velinda_desert', 'Pilot Velinda (desert)', 'Пилот Велинда (пустыня)'),
    ('sp_pilot_velinda_woodland', 'Pilot Velinda (woodland)', 'Пилот Велинда (лес)'),
    ('sp_pilot_zack_desert', 'Pilot Zack (desert)', 'Пилот Зак (пустыня)'),
    ('sp_pilot_zack_woodland', 'Pilot Zack (woodland)', 'Пилот Зак (лес)'),
    ('sp_juggernaut', 'Juggernaut', 'Джаггернаут'),
    ('airborne', 'US Army Rangers (desert)', 'Рейнджеры армии США (пустыня)'),
    ('us_army', 'US Army Rangers', 'Рейнджеры армии США'),
    ('airport', "Makarov's men (airport)", 'Люди Макарова (аэропорт)'),
    ('arab_civilian', 'Civilians (Middle East)', 'Мирные жители (Ближний Восток)'),
    ('city_civ', 'Civilians (city)', 'Мирные жители (город)'),
    ('civilian_slum', 'Civilians (favela)', 'Жители фавелы'),
    ('civilian_urban', 'Civilians (USA)', 'Мирные жители (США)'),
    ('civilian_worker', 'Workers', 'Рабочие'),
    ('corpse_civ', 'Civilian (dead)', 'Мирный житель (убитый)'),
    ('enemy_drone', 'Gulag drone', 'Манекен («Гулаг»)'),
    ('flightsuit', 'Pilot (black flight suit)', 'Пилот (чёрный лётный костюм)'),
    ('media_udt', 'SEAL diver (cutscene)', 'Боевой пловец (сцена)'),
    ('op_airborne', 'Spec Ops: Ranger', 'Спецоперации: рейнджер'),
    ('op_arctic', 'Spec Ops: arctic', 'Спецоперации: Арктика'),
    ('op_militia', 'Spec Ops: militia', 'Спецоперации: ополченец'),
    ('opf_militia', 'Militia (Brazil)', 'Ополченцы (Бразилия)'),
    ('opforce_arab', 'OpFor (Middle East)', 'Боевики (Ближний Восток)'),
    ('opforce_arctic', 'Russian army (arctic)', 'Российская армия (Арктика)'),
    ('opforce_fsb', 'FSB', 'ФСБ'),
    ('opforce_merc', 'Mercenaries', 'Наёмники'),
    ('sp_opforce', 'Russian army', 'Российская армия'),
    ('sp_usmc', 'US Marines', 'Морская пехота США'),
    ('seal_soccom', 'Navy SEALs', '«Морские котики»'),
    ('seal_udt', 'Navy SEALs (divers)', '«Морские котики» (пловцы)'),
    ('secret_service', 'Secret Service', 'Секретная служба'),
    ('shadow_co', 'Shadow Company', 'Shadow Company'),
    ('submarine_enemy', 'Submarine crew', 'Экипаж подлодки'),
    ('tf_141_arctic', 'Task Force 141 (arctic)', 'Отряд 141 (Арктика)'),
    ('tf_141_desert', 'Task Force 141 (desert)', 'Отряд 141 (пустыня)'),
    ('tf_141_forest', 'Task Force 141 (forest)', 'Отряд 141 (лес)'),
    ('trn_arab', 'Afghan army (training)', 'Афганская армия (учения)'),
]
ROLES = {  # a word of the character script name
    'assault': ('assault', 'штурмовик'), 'lmg': ('machine gunner', 'пулемётчик'), 'smg': ('SMG', 'автоматчик'),
    'shotgun': ('shotgunner', 'с дробовиком'), 'sniper': ('sniper', 'снайпер'), 'riot': ('riot shield', 'со щитом'),
    'casual': ('casual', 'без снаряжения'), 'unarmed': ('unarmed', 'без оружия'), 'sitter': ('seated', 'сидящий'),
    'dmg': ('wounded', 'раненый'), 'welder': ('welder', 'сварщик'), 'hostage': ('hostage', 'заложник'),
    'bomb': ('bomb vest', 'с бомбой'), 'dive': ('diver', 'пловец'), 'eyes': ('goggles', 'в очках'), 'goggles': ('goggles', 'в очках'),
    'female': ('woman', 'женщина'), 'fem': ('woman', 'женщина'), 'male': ('man', 'мужчина'), 'at4': ('AT4', 'с AT4'),
    'force': ('', ''), 'worker': ('', ''), 'james': ('James', 'Джеймс'), 'ryan': ('Ryan', 'Райан'), 'sami': ('Sami', 'Сами'),
    'zach': ('Zach', 'Зак'), 'collins': ('Collins', 'Коллинз'), 'derik': ('Derik', 'Дерик'), 'geoff': ('Geoff', 'Джефф'),
    'arab': ('Middle East', 'Ближний Восток'), 'russian': ('Russian', 'российский'), 'no_gun': ('unarmed', 'без оружия'),
}


# First-person hands (owner, 2026-12-16: "the hands seen in first person"): the view models the levels' loadouts give (maps\_loadout setViewmodel), each
# under its own name, with the zone it is built from. Not the levels' "viewmodel_base_viewhands" (each level has its own model under that one name) nor
# the scenes' viewhands_player_* rigs; the names with a number or _col / _nml at the end are the models' parts and textures.
HANDS = [  # (model, zone, English, Russian)
    ('viewhands_airport', 'airport', 'Airport (undercover)', 'Аэропорт (под прикрытием)'),
    ('viewhands_arctic', 'cliffhanger', 'Task Force 141 (arctic)', 'Отряд 141 (Арктика)'),
    ('viewhands_black_kit', 'so_showers_gulag', 'Black kit (Spec Ops)', 'Чёрная форма (спецоперации)'),
    ('viewhands_marine_sniper', 'boneyard', 'Sniper (ghillie suit)', 'Снайпер (маскхалат)'),
    ('viewhands_sas_woodland', 'estate', 'SAS (woodland)', 'SAS (лес)'),
    ('viewhands_tf141', 'ending', 'Task Force 141', 'Отряд 141'),
    ('viewhands_tf141_favela', 'favela', 'Task Force 141 (favela)', 'Отряд 141 (фавела)'),
    ('viewhands_udt', 'gulag', 'Navy SEALs (divers)', '«Морские котики» (пловцы)'),
    ('viewhands_us_army', 'ending', 'US Army Rangers', 'Рейнджеры армии США'),
    ('viewhands_us_army_dmg', 'dcburning', 'US Army Rangers (wounded)', 'Рейнджеры армии США (раненый)'),
    ('viewhands_usmc', 'favela', 'US Marines', 'Морская пехота США'),
]


def faction(char):
    for prefix, en, ru in FACTIONS:
        if char == prefix or char.startswith(prefix + '_'):
            return prefix, en, ru
    return '', char, char


def role(char, prefix):
    rest = char[len(prefix):].strip('_')
    en, ru = [], []
    for word in rest.split('_'):
        if word in ROLES and ROLES[word][0]:
            if ROLES[word][0] not in en:
                en.append(ROLES[word][0])
                ru.append(ROLES[word][1])
    return ', '.join(en), ', '.join(ru)


def variant(model):
    # the model's own letter or word at its end (body_shadow_co_assault -> '', head_us_army_c -> 'C')
    last = model.rsplit('_', 1)[-1]
    return last.upper() if re.fullmatch(r'[a-z]{1,2}|\d+', last) else ''


def main():
    chars = json.load(open(sys.argv[1], encoding='utf-8'))['chars']
    models = json.load(open(sys.argv[2], encoding='utf-8'))
    order = [z for z, _ in models['cover']]
    lines = []
    for kind, field, key in (('body', 'body', 'bodies'), ('head', 'heads', 'heads')):
        names = {}
        for model in sorted(models[key]):
            if model.startswith('?') or 'dog' in model:  # an alias the research did not resolve; the dog
                continue
            if '_lowres' in model:  # a far crowd's low-poly character (908-1040 triangles in its first LOD; any other body has 3672 or more): left out
                continue
            if '_drone' in model and model.replace('_drone', '') in models[key]:  # a crowd's copy of a model in the list: the same mesh, a cut skeleton
                continue  # (bodies 41-47 bones against 77-87, heads 18 against 30, no face bones; measured 2026-12-15): left out (owner, 2026-12-15)
            zone = next((z for z in order if z in models[key][model]), None)
            if not zone:
                continue
            users = [c for c in chars if model in chars[c][field] and not c.endswith('_drone')] or [c for c in chars if model in chars[c][field]]
            if not any(w in model for w in ('hero', 'vil_', 'pres', 'price', 'ghost', 'soap', 'nikolai', 'makarov', 'shepherd', 'faust')):
                users.sort(key=lambda c: c.startswith(('hero_', 'vil_', 'vip_')))  # a soldier's body that a hero also wears: the soldier's name
            prefix, fen, fru = faction(users[0]) if users else ('', model, model)
            if kind == 'body':
                ren, rru = role(users[0], prefix) if users else ('', '')
                en = fen + (': ' + ren if ren else '')
                ru = fru + (': ' + rru if rru else '')
            else:
                en, ru = fen + ': head', fru + ': голова'
            v = variant(model)
            if v and not prefix.startswith(('hero_', 'vil_', 'vip_')):
                en, ru = en + ' ' + v, ru + ' ' + v
            names.setdefault((en, ru), []).append((model, zone))
        for (en, ru), ms in sorted(names.items(), key=lambda x: x[0][0].lower()):
            for i, (model, zone) in enumerate(ms):
                tail = ' (%d)' % (i + 1) if len(ms) > 1 else ''
                lines.append('\t'.join((kind, model, zone, en + tail, ru + tail)))
    for model, zone, en, ru in sorted(HANDS, key=lambda h: h[2].lower()):
        lines.append('\t'.join(('hands', model, zone, en, ru)))
    with open(sys.argv[3], 'w', encoding='utf-8', newline='\n') as f:
        f.write('# The looks add-on: every head, body and first-person hands of the game. Made by tools/make_looks_catalog.py.\n')
        f.write('# kind<TAB>model<TAB>zone it is built from<TAB>English name<TAB>Russian name\n')
        f.write('\n'.join(lines) + '\n')
    print('%d lines (%d bodies, %d heads, %d hands), zones: %s' % (len(lines), sum(l.startswith('body') for l in lines), sum(l.startswith('head') for l in lines),
          sum(l.startswith('hands') for l in lines),
          ' '.join(sorted({l.split('\t')[2] for l in lines}, key=lambda z: (order.index(z) if z in order else len(order), z)))))


main()
