#!/usr/bin/env bash
# Browser mode: starts the server and opens the dashboard in its own window.
# Closing the server (Ctrl+C or killing this script) stops everything cleanly.
cd "$(dirname "$0")"
PORT=8080
./server "$PORT" --workers 8 &
PID=$!
trap 'kill -INT $PID 2>/dev/null; wait $PID' EXIT INT TERM
sleep 0.4
if command -v firefox >/dev/null; then
    firefox --new-window "http://localhost:$PORT/"
else
    xdg-open "http://localhost:$PORT/"
fi
wait $PID
