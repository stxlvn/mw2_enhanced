#pragma once
#include <stdint.h>

// Lobby access (access.c): open / password / Steam friends only, the text popup, and the
// host's check of each coopConnect.
void access_install(void);
// Menu tick (main thread): campaign_lobby = this PC is in a lobby holding a campaign mission.
void access_tick(int campaign_lobby, int host, int spec_split); // spec_split: a split screen lobby holding a Special Ops op (its two difficulty rows)
// The host's answer to a lobby query: 0 = do not answer (Steam friends only), 'p' = password, '-' = open.
char access_lobby_flag(void);
// Join a lobby found on the network (asks for the password first if it is locked).
void access_join(const uint8_t ip[4], uint16_t port, int locked);
// Start in the host's lobby: 0 (and the password popup opens) in password mode without one.
int access_can_start(void);
// rejoin.c: the partner of a network session that broke off (his Steam ID / XUID) is let in whatever the access mode; 0 forgets him.
void access_rejoin_partner(uint64_t xuid);
// net.c: 1 if the packet is ours or a refused coopConnect (the game must not see it); a reply to
// send back to the sender is put into reply.
int access_on_packet(const char *buf, int len, const uint8_t ip[4], uint16_t port, char *reply, int reply_size,
		     int *reply_len);
// The host's rows of the campaign lobby in its ready packet (menus.c): the text the host adds (" ff=1 bled=0 looks=2", "" in another lobby), and what the
// partner's PC read from it (-1: not told), shown dimmed in its lobby
void access_rows_text(char *out, int size);
void access_host_rows(int ff, int bled, int looks);
