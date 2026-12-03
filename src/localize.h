#pragma once

// Runtime bridge for .str references: the files are the only source of translated wording.
void localize_install(void);
// 1 when the game's loc_language dvar is 6 (Russian).
int localize_is_russian(void);
// Recheck an early language fallback while game assets initialize.
int localize_retry_language(void);

// Change a mutable menu alias to another REFERENCE from mw2coop.str.
void localize_select(const char *alias, const char *name);
// Put a run-time Windows-1251 string into a mutable menu alias.
void localize_set_text(const char *alias, const char *text);

// A named .str value in the game's language and Windows-1251, or NULL. Safe from any thread after startup.
const char *localize_mod_text(const char *name);
// A named game or mod string, or NULL. Main-thread only: performs an asset lookup.
const char *localize_text(const char *name);
// Temporarily replace one game's string (NULL restores the value from the game or .str file). Main thread only.
void localize_override(const char *name, const char *text);
