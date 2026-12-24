#pragma once
#include <stdint.h>

// QA: log the game's UDP packets by pointing its WSOCK32 sendto/recvfrom IAT slots at wrappers.
void net_install(void);

// Send an out-of-band packet "\xff\xff\xff\xff<text>" to the co-op partner; 0 if none is known yet. (Up to about 250 bytes.)
int net_send_mod(const char *text);
// The same for a packet given whole, "\xff\xff\xff\xff" included, binary or long (up to 1400 bytes): voice.c, report.c.
int net_send_mod_bin(const void *data, int len);

// QA: log the next <packets> co-op packets (the log stops after 150 per run).
void net_log_budget(int packets);

// Send "\xff\xff\xff\xff<text>" to <port> on every IPv4 network's broadcast address; the number
// of packets sent.
// Send "\xff\xff\xff\xff<text>" to one address (port in host order) on the game's socket.
int net_send_mod_to(const uint8_t ip[4], uint16_t port, const char *text);
int net_broadcast_mod(const char *text, uint16_t port);

// 1 once the co-op partner is known (his connect or the host's accept was seen).
int net_partner_known(void);
// The partner's address (port in host order) as the last packets to or from him had it; 0 if none is known.
int net_partner_address(uint8_t ip[4], uint16_t *port);
// 1 once the partner's mod has said the session token's hello: it knows the packets added on 2026-12-22 (an older mod is not sent them)
int net_partner_has_token(void);
int net_partner_level(void);		// what the partner's mod knows: 0 no token, 1 the token's packets, 2 also the dvar reads' question (netwatch.c)
// The link's figures (lockstep.c): the round trip measured in the last 5 s and the longest since the last call (ms; -1: none), and this PC's lockstep
// line sent into the partner's log
void net_link_rtt(int *last, int *most);
void net_link_stat(const char *line);
// QA (netwatch.c mw2coop_netqa_tokreset): this PC's token state as after a start of the game
void net_qa_token_reset(void);
// the host, back in its lobby after a break: its own game is told that the partner of before left the lobby (rejoin, menus.c)
void net_partner_left_lobby(void);
// lockstep.c: the packets and bytes sent to the partner and got from him since the last call (the game's and the mod's), and the biggest packet sent
void net_traffic(int *up_bytes, int *up_packets, int *up_biggest, int *down_bytes, int *down_packets);
