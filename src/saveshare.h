#pragma once

// A checkpoint sent to a partner who lacks it (saveshare.c): the partner's lobby asks its player, then takes the host's copy, SHA-256 checked.
void saveshare_install(void);
// net.c: a "mw2coop_sv..." packet of this session's partner; 1 if it was one
int saveshare_on_packet(const char *buf, int len);

// The host's lobby (menus.c): the partner's copy of the checkpoint this lobby continues is another one or none: told with each ready packet
void saveshare_host_offer(const char *key, const char *tag);
// 1: the partner asked for a checkpoint; saveshare_host_answer then names the one this lobby continues now ("" for none)
int saveshare_host_asked(void);
void saveshare_host_answer(const char *key, const char *tag);

enum { SAVESHARE_NOTHING, SAVESHARE_ASK_PLAYER, SAVESHARE_TAKEN, SAVESHARE_TAKING, SAVESHARE_GIVING, SAVESHARE_FAILED };
// The partner's lobby tick (the game's main thread). lobby_key: the playthrough the host's ready packets name. SAVESHARE_ASK_PLAYER: open the question now;
// SAVESHARE_TAKEN: the checkpoint is this PC's now (say so to the host with a ready packet).
int saveshare_partner_tick(int in_lobby, const char *lobby_key);
// the question's answer
void saveshare_player_answer(int yes);
// for the lobby's Start row: SAVESHARE_TAKING, SAVESHARE_GIVING, SAVESHARE_FAILED (for a few seconds) or SAVESHARE_NOTHING
int saveshare_status(void);
