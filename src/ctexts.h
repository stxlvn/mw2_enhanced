#pragma once

// UTF-8 console text lookup backed directly by the loaded *.str files.
// The lookup callback is bound by localize_install() after the files are read.
typedef const char *(*ctexts_lookup_t)(const char *name, int russian);
void ctexts_set_lookup(ctexts_lookup_t lookup);
const char *ctexts_get(const char *name, int russian);

// A translated printf format may only keep or omit the built-in conversions; this rejects unsafe argument layouts.
int ctexts_fmt_ok(const char *fmt, const char *want);
