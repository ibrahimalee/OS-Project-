#!/usr/bin/env bash
# Runs 5 basic tests against the server. Usage: ./test.sh [port]
PORT=${1:-8080}
URL="http://localhost:$PORT"
PASS=0
FAIL=0

check() {  # check <name> <expected> <actual>
    if [ "$2" == "$3" ]; then echo "PASS  $1"; PASS=$((PASS+1))
    else echo "FAIL  $1 (expected $2, got $3)"; FAIL=$((FAIL+1)); fi
}

make -s || exit 1
./server "$PORT" --workers 8 > server.log 2>&1 &
PID=$!
sleep 0.5

# 1. Existing file
check "GET / returns 200" 200 "$(curl -s -o /dev/null -w '%{http_code}' "$URL/")"

# 2. Missing file
check "GET /nope.html returns 404" 404 "$(curl -s -o /dev/null -w '%{http_code}' "$URL/nope.html")"

# 3. Path traversal (--path-as-is stops curl from normalising the ..)
check "GET /../server.cpp returns 403" 403 \
    "$(curl -s --path-as-is -o /dev/null -w '%{http_code}' "$URL/../server.cpp")"

# 4. Load test: ab if installed, otherwise 1000 curls, 100 at a time
if command -v ab > /dev/null; then
    FAILED=$(ab -q -n 10000 -c 100 "$URL/" 2>/dev/null | awk '/Failed requests/ {print $3}')
else
    FAILED=$(seq 1000 | xargs -P 100 -I{} curl -s -o /dev/null -w '%{http_code}\n' "$URL/" \
             | grep -vc '^200$')
fi
check "load test has 0 failed requests" 0 "${FAILED:-missing}"

# 5. Clean shutdown on SIGINT
kill -INT "$PID"
wait "$PID"
check "SIGINT shuts down with exit code 0" 0 "$?"

echo "----"
cat server.log
echo "----"
echo "$PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
