#pragma once

// The game's own saves in a co-op session (saves.c): its checkpoints as in single player, and a failed mission loads the last one on both machines.
void saves_install(void);
// 1 when this build loads the game's checkpoints in a co-op session (the lobby tells the host the partner's: menus_partner_saves)
int saves_supported(void);
// The session broke off with this reason (rejoin.c, a coopDis sent or received): a load error of the snapshot being loaded makes it refused (progress.c)
void saves_on_drop(const char *reason);
// A co-op checkpoint was committed with this tag (a network client tells the host)
void saves_note_checkpoint(const char *tag);
// net.c: "mw2coop_cp" / "mw2coop_retry" from the partner; 1 if it was one
int saves_on_packet(const char *buf, int len);
// net.c: the failed mission's word rides in the game's restart command. The host: the word for an outgoing coopRestart of that sequence number ('L' load the
// checkpoint, 'R' restart the level, 0 none); the client: the word that came with it
char saves_restart_word(void);
void saves_host_word(char word);
// control.c, each poll: the client's checkpoint tag again until the host has answered it
void saves_poll(void);
// control.c: the scripts asked for the restart after a failed mission at this game time (maps\_mw2coop::mission_failed, "restart @<time>")
void saves_note_restart_request(int game_time);
// The host, after the client found the two games apart from level time <diverged_at> on (netwatch.c): both PCs load the last checkpoint they hold in common, if
// it is older than that. 1 started, 0 one is on its way, below 0 not possible (<why> says why).
int saves_resync(int diverged_at, char *why, int why_size);
// saveshare.c: this PC's checkpoint file of the playthrough <key> read whole into out (its length; 0: none, or longer than most); the host's copy put in its
// place (the one this PC had stays as mw2coop_<key>.old; 1 written); 1 if every kept line is one the mod writes itself (they run as commands after a load)
int saves_snapshot_read(const char *key, uint8_t *out, int most);
int saves_snapshot_put(const char *key, const uint8_t *data, int len);
int saves_kept_ok(const char *text);
