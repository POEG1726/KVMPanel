#!/bin/sh

panel=/data/kvmd/apps/current/panel
if [ -x "$panel" ]; then
    exec "$panel" "$@"
fi
exec /usr/bin/kvmpanel-dashboard "$@"
