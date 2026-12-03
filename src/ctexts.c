// Small UTF-8 lookup facade and printf-format safety check for console strings.
// All actual wording is loaded from content/release/localizedstrings/*.str by localize.c.
#include <string.h>

#include "ctexts.h"

static ctexts_lookup_t lookup_text;

void ctexts_set_lookup(ctexts_lookup_t lookup)
{
	lookup_text = lookup;
}

const char *ctexts_get(const char *name, int russian)
{
	const char *text = lookup_text && name ? lookup_text(name, russian) : NULL;
	return text ? text : (name ? name : "");
}

// The conversions of a printf format, one letter each ('?' for one this code does not accept), at most size - 1.
static void conversions(const char *f, char *out, int size)
{
	int n = 0;
	for (; f && *f && n < size - 1; f++) {
		if (*f != '%')
			continue;
		if (f[1] == '%') {
			f++;
			continue;
		}
		f++;
		while (*f && strchr("-+ #0123456789.", *f))
			f++;
		int sized = 0;
		while (*f == 'l' || *f == 'h' || *f == 'L' || *f == 'z' || *f == 'j' || *f == 't' || *f == 'I')
			f++, sized = 1;
		out[n++] = (*f && !sized && strchr("sdiuxXcfg", *f)) ? (*f == 'i' ? 'd' : *f) : '?';
		if (!*f)
			break;
	}
	out[n] = 0;
}

int ctexts_fmt_ok(const char *fmt, const char *want)
{
	char have[24];
	conversions(fmt, have, sizeof(have));
	return !strchr(have, '?') && strncmp(have, want, strlen(have)) == 0 && strlen(have) <= strlen(want);
}
