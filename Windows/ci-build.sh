#!/usr/bin/env bash
rc=0
bash "$(dirname "$0")/build-driver.sh" "$1" "$2" > "build-$2.log" 2>&1 || rc=$?
cat "build-$2.log"
if [ "$rc" -ne 0 ]; then
  python3 - "build-$2.log" "$2" <<'PYEOF'
import re
import sys

lines = open(sys.argv[1], errors="replace").read().splitlines()
bad = [l for l in lines if re.search(r"error|not found|undefined|cannot|fatal", l, re.I)]
for i, c in enumerate([bad[:25], lines[-25:]]):
    msg = "\n".join(c)[:3500]
    msg = msg.replace("%", "%25").replace("\r", "").replace("\n", "%0A")
    print("::error title=%s build log part %d::%s" % (sys.argv[2], i, msg))
PYEOF
fi
exit $rc
