#!/usr/bin/env python3
# Checks a network pair in which the host's lobby continues a save from a checkpoint the partner's PC does not hold
# (tools/qa_pair.sh none @lobby, the partner's copy of the checkpoint moved away before the run, MW2COOP_QA_SVYES=1:
# the partner's question is answered Yes at once). src/saveshare.c.
#
#   python -I savegive_check.py <host mw2coop.log> <client mw2coop.log> <host game dir> <client game dir> [--bad|--no]
#
# Expected (exit code 0):
#   - the partner's lobby learns which checkpoint the host continues, asks its player and gets the host's file;
#   - the SHA-256 of the partner's file is the host's, and the copy the partner had (if any) stays beside it;
#   - the host's Start goes on from the checkpoint on both PCs, and the two games agree after the load.
# --bad: the host sent a byte changed after the checksum was taken (MW2COOP_QA_SVBAD=1): nothing may be taken, the
#   partner's file must not be the host's, and the host's Start must not load the checkpoint.
# --no:  the question was not answered (no MW2COOP_QA_SVYES): it must have been asked, and nothing may be asked of
#   the host or taken.
import hashlib
import os
import re
import sys


def sha(path):
    try:
        with open(path, 'rb') as f:
            return hashlib.sha256(f.read()).hexdigest()
    except OSError:
        return ''


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    bad_mode, no_mode = '--bad' in sys.argv, '--no' in sys.argv
    if len(args) != 4:
        print('usage: savegive_check.py <host log> <client log> <host game dir> <client game dir> [--bad|--no]')
        return 2
    host = open(args[0], encoding='utf-8', errors='replace').read().splitlines()
    client = open(args[1], encoding='utf-8', errors='replace').read().splitlines()
    bad = 0

    def check(what, ok, more=''):
        nonlocal bad
        print(('PASS' if ok else 'FAIL') + ': ' + what + ((' (' + more + ')') if more else ''))
        bad += not ok

    def first(lines, text, start=0):
        for i in range(start, len(lines)):
            if text in lines[i]:
                return i
        return -1

    check("the host's lobby continues a save", first(host, 'menus: campaign lobby, continuing at') >= 0)
    learnt = first(client, "saveshare: the host's lobby continues the checkpoint")
    check("the partner's lobby learnt which checkpoint the host continues", learnt >= 0)
    if learnt < 0:
        print('RESULT: FAIL')
        return 1
    m = re.search(r'continues the checkpoint (\w+) of (\w+), which this PC does not hold', client[learnt])
    tag, key = m.group(1), m.group(2)
    check('it is of the same build of the mod', 'another build' not in client[learnt])
    asked = first(client, 'saveshare: asking the player whether to get the host\'s checkpoint', learnt)
    check('the partner\'s player was asked', asked >= 0)
    hfile = os.path.join(args[2], 'players', 'save', 'mw2coop_%s.svg' % key)
    cfile = os.path.join(args[3], 'players', 'save', 'mw2coop_%s.svg' % key)
    hs, cs = sha(hfile), sha(cfile)
    taken = first(client, "is this PC's now")
    gave = first(host, 'saveshare: the partner asked for this lobby\'s checkpoint')
    loads_h = first(host, 'saves: the session goes on from the checkpoint ' + tag)
    loads_c = first(client, 'saves: the session goes on from the checkpoint ' + tag)
    if no_mode:
        check('nothing was asked of the host', gave < 0 and first(client, 'asking the host for its checkpoint') < 0)
        check('nothing was taken', taken < 0 and cs != hs, 'the partner\'s file: %s' % (cs[:16] or 'none'))
        check("the host's Start did not load the checkpoint", loads_h < 0 and loads_c < 0)
        check("the host was told why", first(host, "does not hold this playthrough's checkpoint") >= 0)
    elif bad_mode:
        check('the host gave its file', gave >= 0)
        refused = first(client, 'was not taken: the SHA-256 of what arrived is not the one the host announced')
        check('the partner refused what arrived: the SHA-256 is not the announced one', refused >= 0)
        check('nothing was put in place', taken < 0 and cs != hs, 'the partner\'s file: %s' % (cs[:16] or 'none'))
        check('the host heard that it was not taken', first(host, 'saveshare: the partner did not take the checkpoint') >= 0)
        check("the host's Start did not load the checkpoint", loads_h < 0 and loads_c < 0)
        check('it is not offered again in this run', len([l for l in client if 'saveshare: asking the player' in l]) == 1)
    else:
        info = first(client, 'saveshare: the host gives its checkpoint', asked)
        check('the host gave its file', gave >= 0 and info >= 0, client[info][client[info].find('saveshare'):][:110] if info >= 0 else '')
        check('the partner took it, SHA-256 checked', taken >= 0, client[taken][client[taken].find('saveshare'):][:150] if taken >= 0 else '')
        check('the host heard that it was taken', first(host, 'saveshare: the partner has taken the checkpoint') >= 0)
        check("the partner's file is the host's, byte for byte", bool(hs) and hs == cs, 'SHA-256 %s' % hs[:16])
        start = first(host, "menus: Start: the partner holds this playthrough's checkpoint %s:%s" % (key, tag))
        check("the host's Start found the partner holding the checkpoint", start >= 0)
        check('both PCs go on from the checkpoint', loads_h >= 0 and loads_c >= 0)
        again = first(client, "netwatch: comparing the host's state hash with ours", loads_c if loads_c >= 0 else 0)
        check('the hashes are compared after the load', again >= 0)
        later = first(client, 'netwatch: the games differ from level time', again if again >= 0 else 0)
        check('the two games agree after it', again >= 0 and later < 0, client[later][:140] if later >= 0 else '')
        drop = [l for l in host + client if 'coopDis' in l and 'net: ' in l]
        check('the session was not dropped', not drop, drop[0][:140] if drop else '')
        crash = [l for l in host + client if 'CRASH' in l]
        check('no crash', not crash, crash[0][:140] if crash else '')
    print('checkpoint %s of %s; host file %s, partner file %s' % (tag, key, hs[:16] or 'none', cs[:16] or 'none'))
    print('RESULT: ' + ('PASS' if not bad else 'FAIL (%d)' % bad))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
