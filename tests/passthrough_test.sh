#!/bin/bash
# AMR pass-through between two legs (caller = sip_amr_test.py, callee = uas.py via Dial to a local URI)
# usage: passthrough_test.sh "<caller variant> <packet file> <callee variant>" ...
# needs AMR_TEST_HOST/AMR_TEST_USER (see sip_amr_test.py), AMR_TEST_CONTEXT (context of that endpoint)
cd "$(dirname "$0")"
H=${AMR_TEST_HOST:-127.0.0.1}; U=${AMR_TEST_USER:-amrtest}; C=${AMR_TEST_CONTEXT:-default}
asterisk -rx "dialplan add extension 9996,1,Dial(PJSIP/$U/sip:uas@$H:5099,10) into $C" >/dev/null
for t in "$@"; do
  set -- $t
  pkill -f "uas.py 5099" 2>/dev/null; while ss -uln | grep -q ":5099 "; do sleep 0.2; done
  rm -f /tmp/uas.bin
  timeout 25 python3 -I uas.py 5099 $3 /tmp/uas.bin 4 > /tmp/uas.log 2>&1 &
  uas=$!
  sleep 0.5
  printf "A %-6s -> B %-6s: " $1 $3
  timeout 30 python3 -I sip_amr_test.py 9996 $1 $2 60 0 | grep -oE "RTP: [0-9]+ packets" | tr "\n" " "
  wait $uas
  tr "\n" " " < /tmp/uas.log
  ./check_rx $3 /tmp/uas.bin
done
asterisk -rx "dialplan remove extension 9996@$C" >/dev/null
