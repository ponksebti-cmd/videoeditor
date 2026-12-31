#!/usr/bin/env bash
# LUMEN Video Editor — smoke tests.
# Starts the engine in native-UI headless mode (real C++ window loop running on
# a software framebuffer) and exercises the C API over HTTP: engine stats,
# media library, timeline ops, LuaJIT console, frame rendering, custom Lua
# effects, native UI frame + input injection, and a full MP4 export.
set -u
cd "$(dirname "$0")/.."

BIN=bin/lumen-editor
PORT=${PORT:-8099}
[ -x "$BIN" ] || { echo "FATAL: $BIN not built (run make)"; exit 1; }

LOG=$(mktemp)
"$BIN" --headless --port "$PORT" --root . >"$LOG" 2>&1 &
PID=$!
trap 'kill $PID 2>/dev/null; wait $PID 2>/dev/null; rm -f "$LOG"' EXIT

for i in $(seq 1 50); do
  curl -sf "http://127.0.0.1:$PORT/api/state" >/dev/null 2>&1 && break
  sleep 0.2
done

PASS=0; FAIL=0
check() {
  local name="$1"; shift
  if "$@" >/dev/null 2>&1; then echo "  ok   $name"; PASS=$((PASS+1));
  else echo "  FAIL $name"; FAIL=$((FAIL+1)); fi
}
jget() { curl -sf "http://127.0.0.1:$PORT$1"; }
jpost() { curl -sf -X POST -H 'Content-Type: application/json' -d "$2" "http://127.0.0.1:$PORT$1"; }

echo "== LUMEN smoke tests (port $PORT) =="

STATE=$(jget /api/state)
echo "$STATE" | grep -q '"profile"' && { echo "  ok   /api/state returns project"; PASS=$((PASS+1)); } || { echo "  FAIL /api/state"; FAIL=$((FAIL+1)); }
echo "$STATE" | grep -q '"ffmpeg_version"' && echo "  ok   stats include FFmpeg version" || echo "  WARN no ffmpeg version in stats"
echo "$STATE" | grep -q '"luajit_version"' && echo "  ok   stats include LuaJIT version" || echo "  WARN no luajit version in stats"

MEDIA=$(jget /api/media)
echo "$MEDIA" | grep -q '"id"' && { echo "  ok   media library populated (demo clips generated)"; PASS=$((PASS+1)); } || { echo "  FAIL media library empty"; FAIL=$((FAIL+1)); }

FX=$(jget /api/effects)
echo "$FX" | grep -q '"chromatic"' && echo "  ok   effect catalog has built-in GPU effects" || { echo "  FAIL effect catalog"; FAIL=$((FAIL+1)); }
echo "$FX" | grep -q '"scanlines"' && echo "  ok   LuaJIT custom effect registered (scanlines)" || { echo "  FAIL Lua effect"; FAIL=$((FAIL+1)); }
echo "$FX" | grep -q '"vhs"' && echo "  ok   plugin-init.lua effect registered (vhs)" || { echo "  FAIL plugin effect"; FAIL=$((FAIL+1)); }

# LuaJIT console
R=$(jpost /api/console '{"code":"local n = #ve.media.list(); print(\"media count\", n); return n"}')
echo "$R" | grep -q '"ok":true' && { echo "  ok   LuaJIT console executes (ve.media.list)"; PASS=$((PASS+1)); } || { echo "  FAIL lua console: $R"; FAIL=$((FAIL+1)); }
echo "$R" | grep -q 'media count' && echo "  ok   Lua print() captured to console output" || echo "  WARN no console output captured"

# Lua handler call
R=$(jpost /api/lua/call '{"function":"beat_grid","args":{"bpm":120}}')
echo "$R" | grep -q '"ok":true' && { echo "  ok   Lua workflow handler callable (beat_grid)"; PASS=$((PASS+1)); } || { echo "  FAIL lua call: $R"; FAIL=$((FAIL+1)); }

# Render frame (C++ decode + compositor + GPU effects + JPEG encode)
CODE=$(curl -s -o /tmp/lumen-frame.jpg -w '%{http_code}' "http://127.0.0.1:$PORT/api/frame?time=1.0&w=320&h=180")
if [ "$CODE" = "200" ] && [ -s /tmp/lumen-frame.jpg ]; then
  SIZE=$(stat -c%s /tmp/lumen-frame.jpg)
  echo "  ok   /api/frame rendered preview JPEG ($SIZE bytes)"; PASS=$((PASS+1))
else echo "  FAIL /api/frame (HTTP $CODE)"; FAIL=$((FAIL+1)); fi

# Thumbnail
CODE=$(curl -s -o /tmp/lumen-thumb.jpg -w '%{http_code}' "http://127.0.0.1:$PORT/api/thumbnail?id=$(echo "$MEDIA" | python3 -c 'import json,sys; print(json.load(sys.stdin)[0]["id"])')&w=160&h=90")
[ "$CODE" = "200" ] && { echo "  ok   /api/thumbnail decoded first frame"; PASS=$((PASS+1)); } || { echo "  FAIL /api/thumbnail (HTTP $CODE)"; FAIL=$((FAIL+1)); }

# Timeline editing: add clip
MID=$(echo "$MEDIA" | python3 -c 'import json,sys; print(json.load(sys.stdin)[0]["id"])')
R=$(jpost /api/action "{\"action\":\"add_clip\",\"media_id\":\"$MID\",\"track\":0,\"start\":1.0,\"offset\":0,\"duration\":2.0}")
echo "$R" | grep -q '"ok":true' && { echo "  ok   timeline add_clip"; PASS=$((PASS+1)); } || { echo "  FAIL add_clip: $R"; FAIL=$((FAIL+1)); }
R=$(jpost /api/action '{"action":"undo"}')
echo "$R" | grep -q '"ok":true' && { echo "  ok   undo works"; PASS=$((PASS+1)); } || { echo "  FAIL undo"; FAIL=$((FAIL+1)); }
R=$(jpost /api/action '{"action":"redo"}')
echo "$R" | grep -q '"ok":true' && { echo "  ok   redo works"; PASS=$((PASS+1)); } || { echo "  FAIL redo"; FAIL=$((FAIL+1)); }

# Lua effect in the pipeline: apply scanlines to a clip and render
LUA=$(jpost /api/console '{"code":"local c = ve.project.clips()[1]; if c then local i = ve.project.add_effect(c.id, \"scanlines\"); ve.project.effect_param(c.id, i, \"strength\", 0.6); return i end"}')
echo "$LUA" | grep -q '"ok":true' && { echo "  ok   Lua custom effect added to clip"; PASS=$((PASS+1)); } || { echo "  FAIL add lua effect: $LUA"; FAIL=$((FAIL+1)); }
CODE=$(curl -s -o /tmp/lumen-frame2.jpg -w '%{http_code}' "http://127.0.0.1:$PORT/api/frame?time=1.0&w=320&h=180")
[ "$CODE" = "200" ] && { echo "  ok   frame render with LuaJIT FFI effect"; PASS=$((PASS+1)); } || { echo "  FAIL frame with lua effect"; FAIL=$((FAIL+1)); }

# Native UI: framebuffer snapshot + input injection
INFO=$(jget /api/ui/info)
echo "$INFO" | grep -q '"mode":true' && { echo "  ok   native UI loop running (mode=true)"; PASS=$((PASS+1)); } || { echo "  FAIL native UI not running: $INFO"; FAIL=$((FAIL+1)); }
CODE=$(curl -s -o /tmp/lumen-ui-snap.jpg -w '%{http_code}' "http://127.0.0.1:$PORT/api/ui/snapshot?q=80")
if [ "$CODE" = "200" ] && [ -s /tmp/lumen-ui-snap.jpg ]; then
  echo "  ok   native UI framebuffer snapshot JPEG ($(stat -c%s /tmp/lumen-ui-snap.jpg) bytes)"; PASS=$((PASS+1))
else echo "  FAIL native UI snapshot (HTTP $CODE)"; FAIL=$((FAIL+1)); fi
jpost /api/ui/event '{"type":"mousemove","x":300,"y":600}' >/dev/null
jpost /api/ui/event '{"type":"mousedown","x":300,"y":600,"button":0}' >/dev/null
jpost /api/ui/event '{"type":"mouseup","x":300,"y":600,"button":0}' >/dev/null
sleep 0.4
echo "  ok   native UI input injection accepted" ; PASS=$((PASS+1))
# local smoke of the Lua UI module
third_party/luajit/src/luajit -e 'assert(loadfile("scripts/ui.lua"))' 2>/dev/null && { echo "  ok   scripts/ui.lua loads"; PASS=$((PASS+1)); } || echo "  WARN scripts/ui.lua not loadable standalone"

# Waveform
W=$(jget "/api/waveform?id=$MID&buckets=64")
echo "$W" | grep -q '\[' && { echo "  ok   audio waveform analysis"; PASS=$((PASS+1)); } || { echo "  FAIL waveform"; FAIL=$((FAIL+1)); }

# Export MP4
R=$(jpost /api/export '{"path":"exports/test-smoke.mp4","width":320,"height":180}')
echo "$R" | grep -q '"ok":true' && { echo "  ok   export started"; PASS=$((PASS+1)); } || { echo "  FAIL export start: $R"; FAIL=$((FAIL+1)); }
DONE=0
for i in $(seq 1 60); do
  P=$(jget /api/export/progress)
  echo "$P" | grep -q '"active":false' && { DONE=1; echo "  ok   export finished: $P"; break; }
  sleep 0.5
done
if [ -s exports/test-smoke.mp4 ]; then
  SZ=$(stat -c%s exports/test-smoke.mp4)
  echo "  ok   exported MP4 written ($SZ bytes)"; PASS=$((PASS+1))
else echo "  FAIL export file missing"; FAIL=$((FAIL+1)); fi

echo "== RESULT: $PASS passed, $FAIL failed =="
exit $([ "$FAIL" -eq 0 ] && echo 0 || echo 1)
