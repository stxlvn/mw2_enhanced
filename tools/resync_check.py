#!/usr/bin/env python3
# Checks the two logs of a network pair in which the games were put apart on purpose (tools/qa_pair.sh with
# MW2COOP_QA_LATE="!sleep 50000;mw2coop_netqa_desync" and MW2COOP_QA_DROPRETRY=1: the client ignores the host's
# mw2coop_retry / mw2coop_resync packets, as when every copy of them was lost).
#
#   python -I resync_check.py <host mw2coop.log> <client mw2coop.log> [--nosaves]
#
# Expected (exit code 0):
#   - the first report names the entity that differs, on both PCs, with each PC's own value of it (netwatch.c);
#   - the host's word about the reload came with its restart command, and the client did what the host did
#     although it got none of the packets (saves.c, net.c);
#   - after it the two games agree: the hashes are compared again and no further divergence is found.
# --nosaves: a build without the game's checkpoints in a co-op session (the official 32-bit game). The host loads
#   nothing; the run then needs a plain fast_restart of the host's after the divergence
#   (MW2COOP_QA_LATE="!sleep 50000;mw2coop_netqa_desync;!sleep 9000;fast_restart"): the word is "restart".
# The mutants this must catch: MW2COOP_QA_NORIDE=1 (the host leaves the word out) and MW2COOP_QA_NOENTREC=1 (the
# entity values are not kept).
import re
import sys


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    nosaves = '--nosaves' in sys.argv
    if len(args) != 2:
        print(__doc__ or 'usage: resync_check.py <host log> <client log> [--nosaves]')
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

    div = first(client, 'netwatch: the games differ from level time')
    check('the client found the divergence', div >= 0)
    if div < 0:
        return 1
    t = int(re.search(r'level time (\d+)', client[div]).group(1))

    # --- which entity differs
    check('the client sent its entity values of the frame', first(client, "netwatch: this PC's values of", div) >= 0)
    pat = re.compile(r'netwatch: differs t (\d+) ent (\d+) here \(the (host|client)\): type (\d+) value (-?\d+)')
    def named(lines):
        out = {}
        for line in lines:
            m = pat.search(line)
            if m:
                out[(int(m.group(1)), int(m.group(2)))] = int(m.group(5))
        return out
    hn, cn = named(host), named(client)
    both = sorted(set(hn) & set(cn))
    check('the host named the entities that differ, with its values', len(hn) > 0, '%d line(s)' % len(hn))
    check('the client wrote its own values of the same entities', len(both) > 0, '%d in both logs' % len(both))
    ent0 = [k for k in both if k[1] == 0]
    check('entity 0 (player 1, the one the test changed) is among them', len(ent0) > 0)
    if ent0:
        k = ent0[-1]
        check('its value differs by the 3 the test took off on the host', cn[k] - hn[k] == 3, 'frame %d: host %d, client %d' % (k[0], hn[k], cn[k]))
    others = sorted(set(k[1] for k in both if k[1] != 0))
    check('no other entity is named', not others, 'others: %s' % others if others else '')

    # --- the host's word in its restart command
    word = 'restart the level' if nosaves else 'load the checkpoint'
    h_word = first(host, "saves: the host's word goes with its restart command: " + word)
    check("the host's word went with its restart command (%s)" % word, h_word >= 0)
    check("the client ignored the retry / resync packets (the test's switch)", nosaves or first(client, 'packets are ignored here') >= 0)
    c_word = first(client, "saves: the host's word came with its restart command: " + ('restart' if nosaves else 'load'), div)
    check("the client got the word with the restart command", c_word >= 0)
    if not nosaves:
        h_load = first(host, 'saves: fast_restart after a failed mission: the last checkpoint is loaded')
        c_load = first(client, 'saves: fast_restart after a failed mission: the last checkpoint is loaded', div)
        check('the host loaded the checkpoint', h_load >= 0)
        check('the client loaded the checkpoint too', c_load >= 0)
        check('the host had the client\'s checkpoint tag acknowledged', first(client, "saves: the host has this PC's checkpoint") >= 0)
    else:
        check('the host said why no checkpoint is loaded', first(host, 'the checkpoints are off in this session') >= 0)

    # --- together again
    after = c_word if c_word >= 0 else div
    again = first(client, "netwatch: comparing the host's state hash with ours", after)
    check('the hashes are compared again after it', again >= 0)
    later = first(client, 'netwatch: the games differ from level time', (again if again >= 0 else after) + 1)
    check('no divergence after it', again >= 0 and later < 0, client[later][:140] if later >= 0 else '')
    frames = 0
    for line in client[again if again >= 0 else after:]:
        m = re.search(r'netwatch: (\d+) frames compared in the last level', line)
        if m:
            frames = int(m.group(1))
    drop = [l for l in host[h_word if h_word >= 0 else 0:] + client[after:] if 'coopDis' in l and 'net: ' in l]
    check('the session was not dropped after it', not drop, drop[0][:140] if drop else '')
    print('divergence at level time %d; frames compared after the restart (when the level ended in the log): %d' % (t, frames))
    print('RESULT: ' + ('PASS' if not bad else 'FAIL (%d)' % bad))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
