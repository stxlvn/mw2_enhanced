#pragma once
#include <stdint.h>

void menus_install(void);
#ifndef _WIN64
// The iw4x-sp client's own Multiplayer (its CreateProcessA of iw4mp.exe) starts IW4x from the mod's start: DllMain and every
// 100 ms of the wait for the game's window (main32.c); last = 1 once the window is there.
void menus_iw4x_mp_early(int last);
#endif
// Ask one address for its lobby (an address typed in), then join it like a row of the list.
void menus_find_at(const uint8_t ip[4], uint16_t port);
void menus_join_text(const char *name); // access.c: that text in the Join row's place for 4 s
void menus_poll(void); // control thread, every 250 ms: queues the menu work for the main thread

// net.c: a packet from the partner; 1 if it was mw2coop's lobby packet (the game must not see it).
int menus_on_packet(const char *buf, int len);
// 1 when the partner's lobby packets say his build loads the game's checkpoints in co-op (saves.c)
int menus_partner_saves(void);

// net.c: a lobby query ("mw2coop_find") or a host's answer ("mw2coop_here <map>"); 1 if it was
// one (the game must not see it). An answer to send back to the sender is put into reply.
int menus_on_lobby_packet(const char *buf, int len, const uint8_t *from_ip, uint16_t from_port, char *reply,
			  int reply_size, int *reply_len);
// QA: logs a menu item's action scripts
void menus_log_action(const char *menu_name, const char *item_name);
// QA: logs a menu's items with their rects
void menus_log_items(const char *menu_name);
void menus_find_text(const char *needle);
// progress.c: the host's start packet came: the loading screen is the campaign's (specialops 0 until the level is over)
void menus_campaign_loading_begin(void);
// progress.c: the host's start packet came (the client): the network session is noted for going on after a break (rejoin.c)
void menus_rejoin_client_begins(void);
// party.c, steamnet.c: this PC joins a host now (a Steam invite, or by address), at this address or the second one (NULL: none); net.c: a packet from ip came
void menus_join_begins(const uint8_t *ip, const uint8_t *ip2);
void menus_join_packet(const uint8_t *ip);
// net.c: this PC waits in a campaign briefing (the game does not read its socket meanwhile)
int menus_briefing_holds(void);
void menus_log_instances(const char *name, const char *mat);
void menus_log_names(void);
// devices.c: a player of the split screen lobby pressed a button or gave his device back (the lobby texts follow)
void menus_split_changed(void);
// native.c: the split screen lobby is up (its pad reader has the pads)
int menus_split_lobby_on(void);
// the UI state of local client 0 (1 main menu, 2 paused, 3 pregame, 6 loading screen), -1 when unknown
int menus_ui_state(void);
// update.c (main thread): a yes/no popup of menus.menu ("question" with the rows yes and no) made once the UI has its menus; show or hide one of a menu's rows
void menus_yes_no_popup(const char *name);
void menus_show_row(uint8_t *menu, const char *row, int visible);
