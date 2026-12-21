#!/bin/sh
# Serialises game runs between agents: tools/qa_lock.sh <command...> takes local/qa.lock (waiting while another run holds it), runs the command, releases.
# Every agent that launches the test copy must go through this: one game copy at a time, or two runs fight over the port, the log and the DLL.
# - A lock is taken over only when the lock itself is older than 20 minutes (a holder that died). The age is the lock folder's, not this caller's wait
#   (counting the wait let a caller that had queued behind several runs take a lock a few seconds old, 2026-11-17).
# - The lock goes only when the command has ended normally: a holder that is killed (a tool's time-out, a stopped task) leaves it, because the game it
#   started may still be running; the trap on INT/TERM used to release it and let the next caller start a second game beside it (2026-11-17).
# - After taking the lock, a game copy still running from the test root (an orphan of a killed holder) is waited for, up to 5 minutes.
# - The next turn is the one who has waited: a caller that finds the lock taken claims local/qa.next, and a caller that comes later takes no free lock
#   while somebody else's claim is there (2026-12-02: a campaign tour of 38 runs took the lock again the moment it let it go, and a run queued behind
#   it would have waited for the whole tour). A claim whose caller is gone, or older than 30 minutes, is dropped.
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
LOCK="$ROOT/qa.lock"
NEXT="$ROOT/qa.next"
mine_next=0
while :; do
	if [ $mine_next = 0 ] && [ -d "$NEXT" ]; then
		claimer=$(cat "$NEXT/holder" 2>/dev/null)
		nborn=$(stat -c %Y "$NEXT" 2>/dev/null || echo 0)
		now=$(date +%s)
		if { [ -n "$claimer" ] && ! kill -0 "$claimer" 2>/dev/null; } || { [ "$nborn" -gt 0 ] && [ $((now - nborn)) -gt 1800 ]; }; then
			echo "qa_lock: the claim on the next turn ($claimer) is gone or stale, dropping it" >&2
			rm -f "$NEXT/holder"
			rmdir "$NEXT" 2>/dev/null
			continue
		fi
		sleep 3
		continue
	fi
	mkdir "$LOCK" 2>/dev/null && break
	born=$(stat -c %Y "$LOCK" 2>/dev/null || echo 0)
	now=$(date +%s)
	if [ "$born" -gt 0 ] && [ $((now - born)) -gt 1200 ]; then
		echo "qa_lock: $LOCK is stale ($(((now - born) / 60)) min old), taking it" >&2
		rm -f "$LOCK/holder"
		rmdir "$LOCK" 2>/dev/null
		continue
	fi
	if [ $mine_next = 0 ] && mkdir "$NEXT" 2>/dev/null; then
		echo $$ > "$NEXT/holder"
		mine_next=1
	fi
	sleep 3
done
if [ $mine_next = 1 ]; then
	rm -f "$NEXT/holder"
	rmdir "$NEXT" 2>/dev/null
fi
echo $$ > "$LOCK/holder" 2>/dev/null
i=0
while tasklist //FI "IMAGENAME eq iw4sp.exe" 2>/dev/null | grep -qi "iw4sp.exe" || tasklist //FI "IMAGENAME eq iw4x-sp*" 2>/dev/null | grep -qi "iw4x-sp"; do # (iw4x-sp*: also a client under a name of its own, iw4x-sp-briefing.exe)
	[ $i -eq 0 ] && echo "qa_lock: a game copy is still running (a previous holder's?): waiting for it" >&2
	i=$((i + 1))
	[ $i -gt 100 ] && { echo "qa_lock: it is still running after 5 minutes, going on" >&2; break; }
	sleep 3
done
"$@"
rc=$?
# released only by its holder: the folder may meanwhile belong to another caller (taken over as stale)
if [ "$(cat "$LOCK/holder" 2>/dev/null)" = "$$" ]; then
	rm -f "$LOCK/holder"
	rmdir "$LOCK" 2>/dev/null
fi
exit $rc
