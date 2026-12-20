#!/bin/sh
# Wait until <logfile> contains <text> (grep -F), at most <seconds>. Exit 1 on timeout: stop the chain, send no buttons.
i=0; while [ "$i" -lt "$3" ]; do grep -qaF "$2" "$1" 2>/dev/null && exit 0; sleep 1; i=$((i+1)); done
echo "nx_wait_log: '$2' did not appear in $1 within $3 s" >&2; exit 1
