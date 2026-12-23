#!/usr/bin/env python3
# Checks the two logs of a network pair in which a script read, every frame, a dvar that held another value on
# the client (tools/qa_pair.sh with the scenario dvarpoll and
# MW2COOP_QA_LATE_CLIENT="!sleep 45000;set mw2coop_qa_poll other"; src/netwatch.c, "the scripts' dvar reads").
#
#   python -I dvar_check.py <host mw2coop.log> <client mw2coop.log> [--apart]
#
# Expected (exit code 0):
#   - the scenario ran on both PCs and only the client's reads gave another value;
#   - both logs name the dvar for the same frame, each with both PCs' values;
#   - the client took the change of the hash difference as the dvar reads alone, and the reads of the frames
#     after it without asking the host again;
#   - no divergence was reported and no checkpoint was loaded for it.
# --apart: the host also changed a value of an entity partway (MW2COOP_QA_LATE="!sleep 60000;mw2coop_netqa_desync").
#   The dvar reads do not account for that change: it must be reported as a divergence (tools/resync_check.py
#   checks the report and the reload that follows; this checks that the dvar was named and accepted before it).
# The mutants this must catch: MW2COOP_QA_NODVSPLIT=1 (the client takes every change as a divergence, the rule
# before) and MW2COOP_QA_NODVANSWER=1 (the host answers nothing: the client reports the divergence after 1.5 s).
import re
import sys

DVAR = 'mw2coop_qa_poll'


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    apart = '--apart' in sys.argv
    if len(args) != 2:
        print('usage: dvar_check.py <host log> <client log> [--apart]')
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

    # --- the scenario
    done = re.compile(r'dvarpoll: done at game time (\d+): (\d+) of 1200 reads gave another value')
    def other(lines):
        for line in lines:
            m = done.search(line)
            if m:
                return int(m.group(2))
        return None
    ho, co = other(host), other(client)
    check('the scenario ran to its end on both PCs', ho is not None and co is not None)
    if not apart:  # (with --apart the checkpoint load starts the scenario again, and its script sets the dvar on both PCs)
        check("only the client's reads gave another value", ho == 0 and (co or 0) > 0, 'host %s, client %s' % (ho, co))

    # --- both logs name the dvar, each with both PCs' values, for the same frame
    pat = re.compile(r'netwatch: dvar read differs t (\d+) "%s": here \(the (host|client)\) "([^"]*)" (\d+) times, there "([^"]*)" (\d+) times' % DVAR)
    def named(lines):
        out = {}
        for i, line in enumerate(lines):
            m = pat.search(line)
            if m:
                out.setdefault(int(m.group(1)), (m.group(3), int(m.group(4)), m.group(5), int(m.group(6)), i))
        return out
    hn, cn = named(host), named(client)
    both = sorted(set(hn) & set(cn))
    check('the host named the dvar', len(hn) > 0, '%d frame(s)' % len(hn))
    check('the client named the dvar for the same frame', len(both) > 0, 'frames %s' % both[:4])
    if both:
        t = both[0]
        h, c = hn[t], cn[t]
        check("the host's line holds both values", h[0] == 'same' and h[2] == 'other' and h[1] == h[3] > 0, 'here "%s" %d times, there "%s" %d times' % h[:4])
        check("the client's line holds both values", c[0] == 'other' and c[2] == 'same' and c[1] == c[3] > 0, 'here "%s" %d times, there "%s" %d times' % c[:4])
    other_names = [l for l in host + client if 'netwatch: dvar read differs t ' in l and ('"%s"' % DVAR) not in l]
    check('no other dvar is named', not other_names, other_names[0][-120:] if other_names else '')

    # --- the client's verdict
    alone = first(client, "is the scripts' dvar reads alone")
    check('the client took the change as the dvar reads alone', alone >= 0)
    memo = first(client, 'account for it exactly: not a divergence')
    check("the reads of the frames after it were accounted for without asking again", memo >= 0)
    asked = sum('the host is asked what its scripts read there' in l for l in client)
    check('the host was asked a few times at most', 0 < asked <= 4, '%d question(s)' % asked)

    # --- no divergence, no load (or, with --apart, only the one the test made)
    div = first(client, 'netwatch: the games differ from level time')
    told = first(host, "netwatch: the partner's PC says the games differ")
    load = first(host, 'saves: the games differ from level time')
    if not apart:
        check('the client reported no divergence', div < 0, client[div][:150] if div >= 0 else '')
        check('the host was told of none', told < 0, host[told][:150] if told >= 0 else '')
        check('no checkpoint was loaded for it', load < 0 and first(client, 'saves: the host loads the last common checkpoint') < 0)
        late = first(client, 'did not say within')
        check("the host's answer came in time", late < 0, client[late][:150] if late >= 0 else '')
    else:
        check('the dvar was named and accepted before the divergence', 0 <= alone < div, 'lines %d and %d' % (alone, div))
        why = first(client, "the scripts' dvar reads do not account for the change of the hash difference")
        check('the change the test made was not taken as dvar reads', why >= 0 and 'something else differed too' in client[why], client[why][-130:] if why >= 0 else '')
        check('it was reported as a divergence', div > why >= 0 and told >= 0)
    print('RESULT: ' + ('PASS' if not bad else 'FAIL (%d)' % bad))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
