"""QA for the session's token (net.c, tok_*): while a QA pair is in a level, somebody else sends each PC the mod's
session packets and the test reads both logs to see whether any of them was acted on.

Three senders:
  - a stranger: another address than the partner's (the PC's LAN address when the pair talks over 127.0.0.1, and
    the other way round): ignored since 2026-10 (from_partner)
  - the partner's IP, another port, no token: taken as the partner's before the token; must be ignored
  - the partner's IP, another port, a made-up token: must be ignored

Usage: python -I forge_test.py <host game dir> <client game dir> [--mutant]
  --mutant  the pair runs with MW2COOP_QA_NOTOKEN=1 (the rule before the token): the packets without a token must
            be acted on, which shows that this test can fail
Needs a pair running (tools/qa_pair.sh) with both PCs in a level. The addresses come from the two logs
("net: co-op partner a.b.c.d:port"). Exit code 0 = PASS."""
import os
import re
import socket
import sys
import time

args = [a for a in sys.argv[1:] if not a.startswith('--')]
mutant = '--mutant' in sys.argv
if len(args) != 2:
    sys.exit(__doc__)
host_dir, client_dir = args
MARK = b'\x1e'


def log_lines(game_dir):
    with open(os.path.join(game_dir, 'mw2coop', 'mw2coop.log'), encoding='latin-1') as f:
        return f.read().splitlines()


def partner_of(game_dir):
    """the partner's address as this PC's game knows it"""
    found = None
    for line in log_lines(game_dir):
        m = re.search(r'net: co-op partner (\d+\.\d+\.\d+\.\d+):(\d+)', line)
        if m:
            found = (m.group(1), int(m.group(2)))
    return found


def own_lan_ip():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(('192.0.2.1', 9))  # (no packet is sent: the address of the route is all that is asked for)
        return s.getsockname()[0]
    except OSError:
        return None
    finally:
        s.close()


def send(source_ip, to, payload):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind((source_ip, 0))
    s.sendto(b'\xff\xff\xff\xff' + payload, to)
    s.close()


client_at = partner_of(host_dir)  # where the host's game sends: the client's game socket
host_at = partner_of(client_dir)
if not client_at or not host_at:
    sys.exit('FAIL: no "net: co-op partner" line in one of the logs (is the pair in a level?)')
print('host at %s:%d, client at %s:%d' % (host_at + client_at))
lan = own_lan_ip()
fails = []


def check(name, ok):
    print(('PASS  ' if ok else 'FAIL  ') + name)
    if not ok:
        fails.append(name)


before_h, before_c = len(log_lines(host_dir)), len(log_lines(client_dir))
handshake_h = any("the partner holds this session's token" in l for l in log_lines(host_dir))
handshake_c = any("the partner holds this session's token" in l for l in log_lines(client_dir))

# 1. a stranger (an address the pair does not talk over)
stranger = lan if host_at[0].startswith('127.') else '127.0.0.1'
if stranger:
    send(stranger, (stranger, client_at[1]), b'mw2coop_start start=stranger1')
    send(stranger, (stranger, host_at[1]), b'mw2coop_cp stranger_tag')
# 2. the partner's IP, no token (to the client as the host, to the host as the client)
send(host_at[0], client_at, b'mw2coop_start start=forged1')
send(host_at[0], client_at, b'mw2coop_cp forged_tag_c')
send(client_at[0], host_at, b'mw2coop_cp forged_tag_h')
if not mutant:  # (acted on, these would change the run: a notice, a restart decision, a checkpoint load, a chat line)
    send(host_at[0], client_at, b'mw2coop_nw useless')
    send(host_at[0], client_at, b'mw2coop_retry restart')
    send(host_at[0], client_at, b'mw2coop_resync forged_resync')
    send(host_at[0], client_at, b'mw2coop_briefdone')
    send(host_at[0], client_at, b'mw2coop_t forged chat line')
    send(client_at[0], host_at, b'mw2coop_desync 1000 1 5')
    send(client_at[0], host_at, b'mw2coop_nick Forged')
    # 3. the partner's IP, a made-up token
    send(host_at[0], client_at, b'mw2coop_start start=forged2' + MARK + os.urandom(8))
    send(client_at[0], host_at, b'mw2coop_cp forged_tag_h2' + MARK + os.urandom(8))
time.sleep(2.5)
new_h, new_c = log_lines(host_dir)[before_h:], log_lines(client_dir)[before_c:]


def has(lines, text):
    """a line that says the game acted on it (the log also lists every packet read, acted on or not: those lines do not count)"""
    return any(text in l for l in lines if ' net: recv ' not in l and ' net: dropped ' not in l)


if stranger:
    check('a stranger\'s start packet is not applied on the client', not has(new_c, "progress: host start 'stranger1'"))
    check('a stranger\'s checkpoint packet is not applied on the host', not has(new_h, 'stranger_tag'))
    check('the stranger\'s packets reached both games', any('stranger1' in l for l in new_c) and any('stranger_tag' in l for l in new_h))
if mutant:
    check('MUTANT (no token rule): the forged start packet IS applied on the client', has(new_c, "progress: host start 'forged1'"))
    check('MUTANT (no token rule): the forged checkpoint packet IS applied on the host', has(new_h, "the partner's checkpoint forged_tag_h"))
else:
    check('the host has heard the client hold the token', handshake_h)
    check('the client has heard the host hold the token', handshake_c)
    check('no token: the start packet is not applied on the client', not has(new_c, "progress: host start 'forged1'"))
    check('no token: the checkpoint packet is not applied on the client', not has(new_c, 'forged_tag_c'))
    check('no token: the checkpoint packet is not applied on the host', not has(new_h, 'forged_tag_h'))
    check('no token: the resync packet is not applied on the client', not has(new_c, 'forged_resync'))
    check('no token: the client says so in its log', has(new_c, "without this session's token"))
    check('no token: the host says so in its log', has(new_h, "without this session's token"))
    check('the forged packets reached both games', any('forged_resync' in l for l in new_c) and any('forged_tag_h2' in l for l in new_h))
    check('a made-up token: the start packet is not applied on the client', not has(new_c, "progress: host start 'forged2'"))
    check('a made-up token: the client says so in its log', has(new_c, "with another session's token"))
    check('a made-up token: the host says so in its log', has(new_h, "with another session's token"))
    check('the client did not restart or load on the forged word', not has(new_c, 'saves: the host loads') and not has(new_c, 'saves: the host restarts'))
    check('the host did not take a forged desync report', not has(new_h, 'netwatch: the partner') or not has(new_h, 'level time 1000'))
for l in new_c:
    if 'net: a packet of the mod' in l or 'not the partner' in l:
        print('  client log: ' + l[-150:])
for l in new_h:
    if 'net: a packet of the mod' in l or 'not the partner' in l:
        print('  host log: ' + l[-150:])
print('FAIL' if fails else 'PASS')
sys.exit(1 if fails else 0)
