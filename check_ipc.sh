#!/usr/bin/env bash
# Shows whether any IPC object owned by this user is still alive.
ME=$(id -un)
left=$(ipcs -q -m -s 2>/dev/null | awk -v u="$ME" '$3 == u')
if [ -z "$left" ]; then
    echo "ipcs: clean (no IPC objects left for $ME)"
    exit 0
fi
echo "ipcs: IPC objects still alive for $ME:"
echo "$left"
echo "remove them with: ipcrm -q <id> / ipcrm -m <id> / ipcrm -s <id>"
exit 1
