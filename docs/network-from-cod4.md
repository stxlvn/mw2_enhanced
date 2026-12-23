# Network co-op: what was carried over from CoD4 Enhanced (2026-12-22 / 23)

The owner (2026-12-22): "compare what [the CoD4 session] sent; where CoD4's solution is better, use it; where it is not, propose to the CoD4 session what is
better in MW2". CoD4 Enhanced is the owner's other co-op mod; its session listed 14 network features that MW2 Enhanced lacked. This page says what MW2 took,
how each part works here, how it was checked and what was left out. On 2026-12-23 the owner decided the two questions this work had left open: the
checkpoint given to a partner stays, and the dvars the scripts read are compared and named as in CoD4.

Both mods run the level on both PCs in 50 ms lockstep and send only input. MW2 rides on IW4's own Spec Ops co-op code and adds packets of its own beside it
("\xff\xff\xff\xffmw2coop_<name> ..."), all received in `recv_filtered` (`src/net.c`).

## The session's token (`src/net.c`, `tok_*`)

Before: a packet of the mod's was the partner's when it came from the partner's IP address; the port was not looked at, because a router may answer from
another port than the forwarded one (`src/upnp.c`). Anybody behind the same address (the same router, the same VPN address) could send a start, checkpoint,
restart or chat packet into a session.

Now each PC makes a random 64-bit number for its partner and says it in a hello, `mw2coop_sess <mine> <his>`, sent to the address its game talks to (IP and
port). The partner ends every packet of the mod with a mark byte and those 8 bytes. A session packet, a chat line or a voice packet from the partner's IP
without the number, or with another one, is ignored and counted in the log. The rule checks what the *receiver* handed out, so a hello from another port
cannot plant a number: a hello is believed only when it echoes the receiver's own. Until the partner has shown the number once (one round trip after the
join) packets are taken as before, and a partner with an older mod never shows it: he is treated as before and is sent none of the packets added here
(`net_partner_has_token()`).

Check: `tools/forge_test.py <host game dir> <client game dir>` sends forged start, checkpoint, restart, resync, desync and nickname packets into a running
pair from a stranger's address, from the partner's IP without a number and with a made-up number; none may be applied. Mutant `MW2COOP_QA_NOTOKEN=1`: the
forged start and checkpoint are applied.

## The reload after a failed mission is agreed in the game's own command (`src/saves.c`, `src/net.c`)

Before: the host said "load the checkpoint" or "restart the level" in three copies of a packet of the mod's (`mw2coop_retry`), sent blind. If all were
lost, the partner did the other thing and the games were apart.

Now the host's word rides at the end of the game's own reliable `coopRestart` command (the mark `\x1dmw2coop:` and one letter), which the game repeats until
it is answered; `recv_filtered` takes the tail off before the game sees the packet. A partner that never got the packets follows the word. The partner's
checkpoint name (`mw2coop_cp <tag>`) is repeated until the host answers `mw2coop_cpok <tag>`.

Check: `tools/resync_check.py`, on a pair where the games are put apart on purpose (`mw2coop_netqa_desync`) and the partner ignores every retry and resync
packet (`MW2COOP_QA_DROPRETRY=1`). Mutant `MW2COOP_QA_NORIDE=1` (the host leaves the word out).

## A checkpoint that leads to the failure: only within 3 s of the load (`src/saves.c`, `DOOM_AFTER_MS`)

MW2's rule since 2026-11-18: the second failure at the same game time after loading the same checkpoint restarts the level at its start point (Just Like
Old Times: a checkpoint taken a moment before the failure was loaded twelve times in a row). CoD4 Enhanced carried the rule over and found what it
catches by mistake: a timer of the level's that is already running in the checkpoint fails the mission at the same game time on every try as well, and
those tries are the players' own (Mile High Club's hostage timer there). Here: Contingency's timed run to the submarine takes three checkpoints on the
way (`base_autosave_logic`, with 40 to 90 s left), so two late runs from one of them restarted the level.

Now the rule holds only when the failure comes within 3 s of the load. The 3 s are counted from the level time the load brought back (read after
`G_LoadGame`), not from the checkpoint's tag: the tag is the commit's time, a save holds the moment it was begun (6150 against 6200 in the test). The
failure's time is that of the script's request, which after a death comes 1.7 s later than the death.

Checks (network pairs, 2026-12-23): scenario `timercp` commits a checkpoint with a thread in it that fails the mission 6 s later, twice: the checkpoint
must be loaded both times (the host's log: `the mission failed again at the same moment (game time 12100), but 5950 ms after checkpoint ... was loaded: a
timer of the level's, not the checkpoint: it is loaded again`). Mutant `MW2COOP_QA_NODOOMBOUND=1` (the rule before): the level restarts and the scenario
fails. Scenario `doomedcp` (the failure 2 s after the checkpoint, every time) must still restart the level (`1950 ms after checkpoint ... was loaded`).

## A desync report names what differed (`src/netwatch.c`)

Before: the first report gave the level time; what differed was found only by turning the recorder on and playing again.

Now both PCs keep, for the last 320 frames (16 s), exactly the values the game's state hash is made of for each entity it takes (type, number, the value at
+0x90, position, angles), and the seed of the game's random numbers. At a divergence the partner sends digests of the frame and of the frame before; the
host compares with its own, both logs name the entities with each PC's values (`netwatch: differs t <time> ent <n> here (the host|the client): ...`) and
say whether the seed was the same. The frame before tells an entity that just went apart from one that already was.

The seed is also compared on its own, once a second, in every network session whose partner has the token: the partner sends its seed of a frame
(`mw2coop_entseed`), the host compares with what it kept and writes one note per level when they differ (`netwatch: the random numbers' seed differs...`).
It is not part of the divergence decision (see "Measured" below): nothing is reloaded for it.

Check: the same pair as above: entity 0 must be named on both PCs with values 3 apart. Mutant `MW2COOP_QA_NOENTREC=1`.

## The dvars the scripts read: named, and no reload for them alone (`src/netwatch.c`, `nw_dv_*`)

The owner (2026-12-23), on the offer to name the dvar in a desync report as CoD4 Enhanced does: "do it".

The game's state hash takes every dvar a script reads, the name and the value as text: `GetDvar`, `GetDvarInt`, `GetDvarFloat` and `GetDvarVector` all go
through one function in a co-op game (64-bit rva 0x230fc0), which adds both strings. A dvar that holds another value on the two PCs therefore counted as
the games going apart at every read. The report could not name it ("the hash's other additions"), and the checkpoint loaded for it cured nothing, since
the dvar still differed after the load: in a session of 2026-11-25 the mod's own request counter did this 32 times. That counter and the language dvar
were then left out of the hash by name (`nw_private_dvar`); any other dvar that differs between two PCs did the same.

CoD4 Enhanced builds its own state hash and sends, beside it in each frame, a second sum of the scripts' dvar reads; a difference there names the dvar and
never loads anything. MW2's hash and frames are the game's own, so the same split is made on the partner's side only, by arithmetic:

* The hash is a sum: an int adds `v * 0xae7 + 0xae7`, a string the same of the sum of its characters (64-bit rva 0x22dee0, 0x22df10). What one read added
  is the hash after GetDvar's two additions less the hash before them. Each PC keeps that per dvar for each of the last 320 frames (`nw_dv_read`: name,
  the value read last, the number of reads, their sum).
* The partner watches the difference between the host's hash and its own, as before. When it changes at a frame and scripts read dvars in the step before
  it, the partner does not report at once: it sends the host its reads of that step (`mw2coop_dvq`). The host compares them with its own, writes the dvars
  that differ to its log with both PCs' values, and answers with its own values of them and the sum of all its reads (`mw2coop_dva`); the partner writes
  the same lines to its log (`netwatch: dvar read differs t <frame> "<name>": here (the host|the client) "<value>" <n> times, there "<value>" <n> times`).
* When both PCs read the same dvars as often, and the host's sum less the partner's is exactly the amount the difference changed by, nothing but those
  values differed. The games are not apart: no notice, no report, no checkpoint load. The host's value of the dvar is remembered, so the same reads in
  later frames are accounted for without asking again (a dvar a script polls every frame costs one question, not twenty a second).
* Anything else is a divergence as before: an entity differed too, a dvar was read on one PC only or more often (the scripts ran differently), the host
  did not answer within 1.5 s, or more than eight changes waited for an answer at once. Its report now carries the dvar lines as well.

Nothing has to be agreed between the two PCs for this, and nothing in the game changes: the hash, the frames and what the scripts are given stay as they
were; only the partner's verdict on a change is new. A host with an older mod is not asked: the hello of the session token now ends with the mod's level
(`TOK_LEVEL` 2; a mod of 2026-12-22 sends none and reads the two numbers only), and with a lower level every change is a divergence at once, as before.

What it does not do: a dvar that differs and steers a script makes the games go apart for real. That shows in an entity later and is reported then; the
load still cannot cure it, but the log of the frame where the dvar was first read differently now names it.

Check: `tools/qa_pair.sh dvarpoll` (a script reads `mw2coop_qa_poll` every frame for 60 s; the client alone sets it to another value partway) with
`tools/dvar_check.py`: both logs name the dvar for the same frame with both values, one question to the host, no divergence, no load. Mutants:
`MW2COOP_QA_NODVSPLIT=1` (the partner takes every change as a divergence, the rule before) and `MW2COOP_QA_NODVANSWER=1` (the host answers nothing).
With `--apart` the host also changes an entity's value while the dvar differs: that change must be reported and the checkpoint loaded.

## A checkpoint given to a partner who lacks it (`src/saveshare.c`)

Before: a save that goes on from a checkpoint started only with the partner who held the same checkpoint, the one it was played with (owner, 2026-11-17);
anyone else was offered a new game. Giving the file changes that rule; asked whether it stays or goes, the owner kept it (2026-12-23).

Now the host's ready packets are followed by `mw2coop_svoffer <key> <tag> <build>` while the partner's copy is another one or none. The partner's lobby asks
its player ("Get the checkpoint file from <host>?") after the offer has stood for 3 s. After Yes: `mw2coop_svask`, the host's `mw2coop_svinfo` (size, SHA-256),
then pieces of 1000 bytes, up to 40 on their way at a time. A piece counts as lost when one asked for later has come (the host sends them in the order
asked) or when nothing has come for 400 ms, and is then asked for again. Not by its own age: the game takes one packet of the mod's at each poll of its
socket, so a burst of 40 waits in the socket for 40 polls, and the first version, which asked again for every piece older than 400 ms, had 1256 pieces sent
for a file of 188. What arrives is taken only when: this PC is in the host's campaign lobby,
the packets are the session partner's (address and token), the playthrough is the one the lobby names, the build of the mod is the same, the SHA-256 is the
announced one, the file names itself as that playthrough's checkpoint and every kept line is one the mod writes itself (they are run as commands after the
load). The partner's own copy stays as `players\save\mw2coop_<key>.old`. A No, or a failure, is not asked again in that run of the game.

The file is one the game loads, like a save a friend sends by hand: the question says whose it is, and nothing is taken without the Yes.

The official 32-bit game loads no checkpoints in a co-op session, so nothing is offered there.

Check: `tools/qa_pair.sh none @lobby` (the menu's own Start) with the partner's copies moved away, `tools/savegive_check.py`. Variants: 30 % of the pieces
lost (`MW2COOP_QA_SVDROP=30`), a byte changed after the checksum (`MW2COOP_QA_SVBAD=1`: nothing may be taken), the question left open (nothing may be
asked or taken).

## The host on a slow link: its stop limit and the frames a packet carries (`src/lockstep.c`, `host_limits`)

Before, three of the game's own figures made a slow link far worse than it had to be.

1. **The stop limit.** The host's game stopped whenever the partner had not answered 10 of its frames (500 ms), the same on every link
   (`coop_maxFramesClientCanBeBehind`). A link with a round trip of 400 ms has 8 frames on their way all the time, so a little jitter stopped the host
   again and again. CoD4 Enhanced holds its host at 40 frames and lets it go on below 30.
2. **The frames a packet carries.** With each new frame the host sends the oldest unanswered frames, `coop_maxFramesPerPacket` of them at most. The game
   sets that figure at each launch from the link's speed (3 under 77 kbit/s, 20 from 384 kbit/s up), which it measures in the lobby: one PC sends 64 KB
   in half a second, the other answers with what came in its half second, and an answer that comes later than a second after the start is thrown away
   (`0x1400d6590` in the 64-bit game). With a round trip near half a second the answer is late, the speed stays unknown and the game takes 3 frames a
   packet, on just the links that have more than 3 frames on their way. Such a link then carries less than one frame per step whatever the limit, and
   the host stands still about `1 - frames a packet / round trip in frames` of the time.
3. **Where the host goes on.** A host that has stopped goes on below `coop_minFramesClientCanBeBehind`, which the game sets at each launch to the limit
   less the frames a packet carries, 2 at least. With 20 frames a packet that is 2: the host stood until nearly every frame was answered, a whole
   round trip each time.

Now, while this PC hosts a network session:

* the stop limit is 16 frames (800 ms);
* a packet carries all the unanswered frames (the dvar's top, 20), as the game does on every link whose speed it could measure;
* the host goes on 3 frames under the limit, at 13 (the game's own distance when a packet carries 3 frames).

Nothing changes for the partner's PC, and nothing changes in what the two games compute.

Why 16 and not CoD4's 40. The game keeps its last 20 frames in a ring (the dvar's own range ends at 20; the code reads it from there), and a frame that
has left the ring cannot be sent again. The limit is looked at once a drawn frame, in which the host runs as many 50 ms steps as `com_maxFrameTime`
(100 ms) and the rest of the frame before allow: 3 at most. 15 unanswered frames before such a frame and 3 more are 18, under 20. With another
`com_maxFrameTime` the limit is lower, and never under the game's own. The partner's game takes no frame its own ring has no room for and does not
answer it, so the host sends it again: nothing to guard there.

What it costs. The host sends more: about 15 KB a second at a round trip of 650 ms (measured; the partner sends 1 KB a second). The game's channel cuts
a message into packets of 1300 bytes, so no packet is longer than before. Through Steam a packet over 1200 bytes goes as a reliable message
(`src/steamnet.c`, since 2026-12-02); that was so before for a long message, and it is more often so now on a very slow link. Once a minute each PC's
log says what it sends and gets: `lockstep: to the partner 18 packets and 13463 bytes a second, the biggest packet 1276 bytes; from the partner 17
packets and 974 bytes a second`.

What was tried and dropped: the limit alone, with the game's 3 frames a packet. A bigger distance between "stops" and "goes on" (16 and 10 on the link
of 250 ms each way) then made each stop longer, 7.3 s at a time instead of 2.6 s, because the game's resends while it stands come later each time
(`coop_backoffScheme` 1) and 3 frames a packet do not empty the queue.

Once a level the host's log says the values: `lockstep: this PC (the host) stops when the partner is 16 frames behind and goes on below 13 (the game's
own limit: 10; its ring holds 20 frames); 20 frames a packet (the game's own figure for this link: 3); resend scheme 1`.

Check and mutants: a pair over a bad link made by `src/net.c`'s QA (`MW2COOP_QALAG`, `MW2COOP_QAJITTER`, `MW2COOP_QALOSS` on both copies), with
`MW2COOP_QASTAT=1` (the lockstep line every 10 s). `MW2COOP_QA_BEHIND=own` gives the game's own limit (the rule before), `MW2COOP_QA_BEHIND=<stop>,<go on>`
any other; `MW2COOP_QA_PERPACKET=own` or `=<n>` the same for the frames a packet. The figures are in "Measured".

## Small things

* **A name in "Enter an address"** (`src/access.c`): a DDNS or VPN name is looked up on a thread of its own (IPv4), then joined as an address.
* **The host's rows in the partner's lobby** (`src/access.c`, `src/menus.c`): the host's ready packets carry friendly fire, the bleed-out rule and the change
  of looks; the partner's lobby shows them dimmed.
* **The link's figures on both PCs** (`src/net.c` `link_*`, `src/lockstep.c`): a ping every 5 s measures the round trip; once a minute each PC writes its
  lockstep line (waits, the longest, the cushion, the round trip) and sends it into the partner's log (`lockstep: the partner's PC says: ...`). Beside
  it each PC writes the packets and bytes a second it sent its partner and got from him, the game's and the mod's together (`net_traffic`).
* **`mw2coop_steam_status`** (`src/steamnet.c`): the state of the Steam path, written to the log on demand (no names, IDs or addresses).
* **QA**: `MW2COOP_QA_STEAMSTRANGER=1` makes the Steam stand-in's other copy a non-friend (its session must be refused); `tools/qa_pair.sh ... @lobby` drives
  the menu's own lobby (Ready on both, Start on the host).

## Checked (network pairs on one PC, 2026-12-22 / 23)

Every line is a pair of real game copies run by `tools/qa_pair.sh`, one at a time. "Mutant" is the same run with the new rule switched off: it must fail.

| Check | 64-bit | iw4x-sp | official 32-bit |
|---|---|---|---|
| Forged packets (`forge_test.py`, 17 checks) | pass; mutant `MW2COOP_QA_NOTOKEN`: the forged start and checkpoint are applied | pass | pass |
| Reload agreed with every retry packet ignored, entities named (`resync_check.py`) | pass, twice; mutant `MW2COOP_QA_NORIDE` + `MW2COOP_QA_NOENTREC`: fails 8 checks | pass | pass with `--nosaves` (the host restarts the level, the word is "restart") |
| One PC's token made anew in a level (`mw2coop_netqa_tokreset`) | pass: the new pair of numbers held after 266 ms, one packet ignored meanwhile | not run | not run |
| Checkpoint given (`savegive_check.py`, 14 checks) | pass, three times | pass | no checkpoints in co-op there |
| ... with 30 % of the pieces lost | pass | not run | |
| ... with a byte changed after the checksum | pass: refused, nothing put in place, not offered again | pass | |
| ... with the question left open | pass: nothing asked of the host, nothing taken | not run | |
| Join by a name in "Enter an address" | pass (`localhost`) | pass (this PC's name) | pass (this PC's name) |
| The host's rows told to the partner's lobby | pass (log line, and seen in a frame of the lobby) | pass (log line) | pass (log line) |
| Steam stand-in: a friend's session taken, a stranger's refused (`MW2COOP_QA_STEAMSTRANGER`) | pass | not run | not run |
| Launch settings with the first 7 copies lost | not run | pass: taken 3 s after the start, with the token | not run |
| A dvar that differs, read by a script every frame (`dvar_check.py`, 14 checks) | pass, three times: named in both logs for the same frame, one or two questions, no divergence, no load; mutants `MW2COOP_QA_NODVSPLIT` (fails 8 checks: reported and the checkpoint loaded) and `MW2COOP_QA_NODVANSWER` (fails 10) | pass, twice (in one run two questions: the second change came before the first answer) | pass |
| ... and the host changes an entity's value too (`--apart`, then `resync_check.py`) | pass: that change is reported, entity 0 named, the checkpoint loaded, the games agree after it | pass | not run |
| ... the dvar differs for five frames and the host answers nothing | pass: the divergence is reported 1.5 s after the first change, the checkpoint loaded | not run | not run |
| ... the host runs the mod of the commit before (token, no dvar question) | pass: the token is agreed, the partner asks nothing and reports at once, as before | not run | not run |
| The host on a slow link (figures in "Measured") | far less waiting on three links; mutants `MW2COOP_QA_BEHIND=own` and `MW2COOP_QA_PERPACKET=3` wait 32 % and 70 % | the same on two links; mutant `own` waits 35 % | the same on two links; mutant `own` waits 68 % |
| Again with the dvar comparison in | forged packets: pass; reload agreed: pass | reload agreed: pass (in the `--apart` run) | not run |
| Clean link again with the slow-link rule in | forged packets: pass (the last build); checkpoint given: pass (the build before the "goes on" figure) | forged packets: pass (the last build) | reload agreed: pass (the last build); forged packets: pass (the build before the "goes on" figure) |

The first iw4x-sp reload run failed as a test, not as code (see "A console launch that comes before the partner's lobby"); one iw4x-sp run was lost to a
copy that never made its window and was run again. In the launch settings run the order that showed the fault (a launch before the token was agreed) did
not come again: the run shows that later copies carry the token, the fault itself was read in the log of an earlier run.

## Found while testing

* **The launch settings and the token.** The host's settings for a mission (`mw2coop_start`) go with each coopLaunch and are sent again for 7 s by a thread.
  The token was put on once, when the packet was made. A launch within a moment of the join, before the partner had said his number, left every later copy
  without it, and the partner, who by then held this PC's number, ignored them (iw4x-sp pair, 2026-12-23: three of the host's own copies ignored; the first
  ones had come in time). Now each copy gets the token of the moment it is sent. Players start from the lobby, long after the join, so they were not hit.
* **A console launch that comes before the partner's lobby.** On iw4x-sp the partner's lobby opens about a second after its join. A coopLaunch asked for
  before the join starts the level at once, the host has not heard yet that the partner's build loads checkpoints, and the session runs without them
  (`progress: the game's checkpoints off for this session`). Only the QA's console launch does this; the menu's Start waits for the partner's Ready. The
  iw4x-sp reload test waits 24 s before its coopLaunch.
* **A new packet has to be in the list of the mod's packets** (`is_session_packet`, `src/net.c`): the first dvar run sent eight questions and the host
  never saw one, because a packet whose name is not in that list goes on to the game, which drops it. The run then showed the fallback instead: eight
  changes waited, the ninth was reported as a divergence.
* **The frame a change belongs to**: a change of the hash difference seen at frame T comes from the step of the frame before it, as the entity
  comparison already took it. The dvar runs confirm it: the first differing read is in the frame 50 ms before the first change, on all three builds.
* **How many dvars a frame's scripts read**: 7 to 13 reads in the frames of The Pit that the runs compared, 25 in one frame on iw4x-sp (which scripts
  read them was not looked into). So a frame without reads is the exception there, and a change of the difference is asked about before it is reported:
  one round trip later than before on a healthy link. 24 dvars are kept of a frame; a frame with more is not compared (the log says so the first time).
* **The lockstep line was cut short**: with the round trip added it was longer than its buffer, and the last figure was lost. It is worded shorter now
  (215 characters with the longest figures; it must fit one packet of the mod's).

## Left out, and why

1. **Rewind** (a shot or a bump judged against the other player's body where the shooter's PC drew it): CoD4 has it. Here it would need a hook into the
   engine's frame executor on both builds and a measurement of how far the partner's body is from where it is drawn; the players fight AI together, and
   friendly fire at a moving partner is the only case it changes. Not started.
2. **The other PC's port followed mid-session**: not needed here. MW2 takes the partner by IP address plus the token, so a port that changes (a router's
   mapping that times out) changes nothing.
3. **Resends timed by the round trip**: the engine already sends the unanswered frames with each new one; only its resends while the host stands still
   back off (`coop_backoffScheme`, 1 here: each later than the one before). `MW2COOP_QA_BACKOFF=<n>` holds the scheme for a measurement; none was made
   of the schemes themselves. What the slow-link measurement showed about them is in "The host on a slow link".
4. **Input commands merged at high frame rates**: whether this game needs it is unknown. It takes a client at an uncapped frame rate over a slow link and
   a way to see prediction snaps; not measured.
5. **The seed in the divergence decision**: see "Measured".

## Measured (2026-12-23, one PC, two copies of the game)

* **The seed of the random numbers** is the same on both PCs wherever it was compared (once a second, `MW2COOP_QA_SEEDCHECK=1` prints the count): 64 bits,
  Team Player with a failed mission and a checkpoint load, 140 frames alike, 0 different; iw4x-sp, The Pit, 100 alike, 0 different; the official 32-bit
  game, The Pit with a level restart, 100 alike, 0 different. In the iw4x-sp run the two games had been put apart on purpose (one value of player 1) and
  the seed still agreed, as it should. Three short runs are not enough to let the seed start a reload; the note stays in every session's log.
* **A checkpoint of 187 KB** (188 pieces) crossed in 344 ms with no piece sent twice, and in 219 ms with 30 % of the pieces thrown away on arrival
  (274 pieces asked for in all). The first version took 859 ms and had 1256 pieces sent.
* **The host on a slow link** (The Pit, 100 to 120 s measured after the level's start, one run each; the link is made by the mod's own QA on both
  copies: the lag each way, up to so much more at random, so many packets thrown away; "waited" is the share of real time the game stood still for the
  partner). No run's games came apart (the state hash agreed all the way). The three figures are the stop limit, where the host goes on, and the
  frames a packet carries.

  | Link (each way) | Build | Stop, go on, frames a packet | Host waited | Partner waited | Longest wait (host) |
  |---|---|---|---|---|---|
  | 150 ms, +80 ms, 5 % lost (round trip about 420 ms) | 64-bit | 10, 2, 20 (the game's own) | 32.1 % | 29.0 % | 894 ms |
  | | 64-bit | 16, 2, 20 | 1.4 % | 1.2 % | 453 ms |
  | | 64-bit | 16, 13, 3 (mutant `MW2COOP_QA_PERPACKET=3`) | 69.7 % | 71.0 % | 1288 ms |
  | | 64-bit | 16, 13, 20 (now) | 1.2 % | 1.5 % | 453 ms |
  | | official 32-bit | 10, 7, 3 (the game's own: its speed measure came late) | 68.5 % | 69.1 % | 1175 ms |
  | | official 32-bit | 16, 2, 20 | 0.5 % | 0.7 % | 297 ms |
  | | iw4x-sp | 10, 2, 20 (the game's own) | 35.0 % | 31.0 % | 834 ms |
  | | iw4x-sp | 16, 2, 20 | 1.0 % | 1.1 % | 428 ms |
  | | iw4x-sp | 16, 13, 20 (now) | 0.8 % | 1.2 % | 335 ms |
  | 200 ms, +60 ms, 3 % lost (round trip about 500 ms) | 64-bit | 10, 2, 20 (the game's own) | 47.6 % | 44.5 % | 792 ms |
  | | 64-bit | 16, 2, 20 | 1.3 % | 1.4 % | 461 ms |
  | | 64-bit | 16, 13, 20 (now) | 1.1 % | 1.4 % | 469 ms |
  | 250 ms, +120 ms, 8 % lost (round trip about 660 ms) | 64-bit | 10, 7, 3 (the game's own) | 81.2 % | | 2553 ms |
  | | 64-bit | 16, 13, 3 (the limit alone) | 81.9 % | 83.5 % | 5551 ms |
  | | 64-bit | 16, 10, 3 | 84.5 % | | 7281 ms |
  | | 64-bit | 16, 2, 20 | 27.6 % | 25.8 % | 989 ms |
  | | iw4x-sp | 16, 2, 20 | 29.8 % | 27.6 % | 785 ms |
  | | 64-bit | 16, 13, 20 (now) | 5.5 % | 3.8 % | 741 ms |
  | | official 32-bit | 16, 13, 20 (now) | 5.4 % | 2.6 % | 331 ms |

  On the last link the host sent its partner 13 to 16 KB a second (18 packets, the biggest 1310 bytes) and got 1 KB a second.
