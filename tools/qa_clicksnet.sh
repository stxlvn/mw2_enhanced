#!/bin/sh
# QA: short clicks of player 2 over a bad link. Usage: tools/qa_lock.sh tools/qa_clicksnet.sh [lan|bad_wifi|far|hell] [map] [start]
# The client clicks its fire button 40 times, half a second apart (a click: the button down and up in one frame), while the link between the copies is as bad as the
# profile says (the hub's tools/chaos/profiles.json; src/net.c emulates it). Pass: "clicksnet: shots 40" in both logs. MW2COOP_QA_LOSECLICKS=1: the clicks of a wait
# are lost, as before src/lockstep.c (the test must then fail on far).
case "${1:-hell}" in
	lan) ;;
	bad_wifi) export MW2COOP_QALAG=35 MW2COOP_QAJITTER=25 MW2COOP_QALOSS=20 MW2COOP_QABURST=10,250,600 ;;
	far) export MW2COOP_QALAG=80 MW2COOP_QAJITTER=50 MW2COOP_QALOSS=30 ;; # far away and lossy: a round trip of 160..360 ms
	hell) export MW2COOP_QALAG=200 MW2COOP_QAJITTER=150 MW2COOP_QALOSS=80 ;; # (without the profile's bursts: counted in packets, they break the session in a minute)
	*) echo "unknown profile $1"; exit 1 ;;
esac
export MW2COOP_QASTAT=1
L="!sleep ${CLICKS_AT:-50000}"
i=0
while [ $i -lt 40 ]; do
	L="$L;mw2coop_bind +attack;mw2coop_bind -attack;!sleep 500"
	i=$((i + 1))
done
export MW2COOP_QA_LATE_CLIENT="$L"
exec sh "$(dirname "$0")/qa_pair.sh" clicksnet "${3:-}" ${LEVEL_S:-110} "${2:-trainer}"
