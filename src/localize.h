#pragma once

// Answers DB_FindXAssetHeader for the mod's own localized strings (&"MW2COOP_..." in scripts).
void localize_install(void);
// 1 when the game's loc_language dvar is 6 (Russian).
int localize_is_russian(void);
// Recheck a cached non-Russian result from the asset-lookup path while localization loads.
int localize_retry_language(void);

// Show the text of string <name> (MW2COOP_...) wherever the menus show <alias>.
void localize_select(const char *alias, const char *name);

// Show <text> (Windows-1251) wherever the menus show <alias>.
void localize_set_text(const char *alias, const char *text);

// The mod's own string <name> (MW2COOP_...) in the game's language, Windows-1251, or NULL. Any thread.
const char *localize_mod_text(const char *name);

// The game's own localized string <name> (no '@'), or NULL. Main thread only: it is an asset lookup.
const char *localize_text(const char *name);

// Another text for one of the game's own strings while it is shown (NULL puts the game's text back). Main thread only.
void localize_override(const char *name, const char *text);
