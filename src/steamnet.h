#pragma once
struct sockaddr;

// Game traffic through Steam P2P for Steam joins (steamnet.c): steam_relay=1 always, steam_fallback=1 (the default) when the host's address never answers.
#include <stdint.h>
void steamnet_install(void);
// 1 if <steam_id> is a Steam friend of this PC's user (ISteamFriends::GetFriendRelationship == friend); 0 without Steam.
int steam_friend(uint64_t steam_id);
// An interface of the PC's Steam client by its version name ("SteamFriends013"), through the game's own ISteamClient; NULL before the game has started Steam.
void *steamnet_client_interface(const char *version);
// net.c: 1 if <to> is a Steam peer's virtual address (the packet went through Steam).
int steamnet_send(const char *buf, int len, const struct sockaddr *to);
// net.c: a packet from Steam (its length, <from> = the peer's virtual address), or 0.
int steamnet_receive(char *buf, int len, struct sockaddr *from, int *fromlen);
// net.c: a packet came straight from <from> (the fallback: the watched host answers, so its packets keep going straight).
void steamnet_note_received(const struct sockaddr *from);
// party.c (QA, MW2COOP_FAKESTEAM): mw2coop_join <ip> is watched by the fallback as a Steam invite's join is.
void steamnet_qa_join(const uint8_t ip[4], uint16_t port);
// rejoin.c: the Steam ID behind a peer's virtual address (0 when <ip> is none, or the relay is off), and the virtual address of a Steam ID (0 when the relay is off).
uint64_t steamnet_peer_id(const uint8_t ip[4]);
int steamnet_address_of(uint64_t id, uint8_t ip[4]);
// menus.c, on the main thread: <joining> while a join has not reached the lobby (the longer wait for the host, and what Steam says about the session in the log).
void steamnet_tick(int joining);
// mw2coop_steam_status: Steam's view of this PC's link into the log, without names, Steam IDs or addresses (for a report)
void steamnet_status(void);
