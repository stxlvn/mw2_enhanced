#pragma once

// The mod's version and a fingerprint of its content, for the host's check of a join (modver.c, access.c, net.c).
// The build's version: MW2COOP_VERSION (a release's or a nightly's tag; "dev" for a local build). QA: MW2COOP_QA_VERSION=<version> or
// <folder>:<version>[,...] (the copies in those folders).
const char *modver_version(void);
// 16 hex digits of the SHA-256 of mw2coop\scripts, mw2coop\patches and mw2coop\missions.csv; "none" when none of them is there. QA: MW2COOP_QA_CONTENT.
// Made once (the first call reads the files: a few ms); modver_start makes it on a thread of its own at the start.
const char *modver_content(void);
void modver_start(void);
// The joining PC's note to the host, "\xff\xff\xff\xffmw2coop_modver 1 <version> <content>"; its length (0 if it does not fit).
int modver_packet(char *out, int size);
// 1 when a partner with this version and content runs the same mod as this PC: the same content, and the same version unless one of them is "dev".
int modver_same(const char *version, const char *content);
