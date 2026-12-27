#!/usr/bin/env bash
# ============================================================
#  MeetUp — дымовая проверка HTTP API.
#
#  Поднимает собранный сервер на свободных портах с пустой базой и
#  проходит главный сценарий аккаунта: конфиг, регистрация, сессия по
#  куке, личная комната, выход. Потом — что файл настроек от прошлой версии
#  дополняется, не теряя написанного. Ничего не мокается — это тот же
#  бинарь, что уезжает в docker, и та же SQLite.
#
#  Запуск (после сборки сервера):
#      cmake -S Server -B Server/build -DCMAKE_BUILD_TYPE=Release
#      cmake --build Server/build
#      ./Server/tools/smoke.sh
#
#  Путь к бинарю можно задать снаружи: SERVER=... ./Server/tools/smoke.sh
#  Нужны: curl, jq.
# ============================================================
set -u

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SERVER="${SERVER:-$ROOT/build/MeetUpServer}"
HTTP_PORT="${HTTP_PORT:-18080}"
WS_PORT="${WS_PORT:-19000}"
BASE="http://127.0.0.1:$HTTP_PORT"

[ -x "$SERVER" ] || { echo "не найден: $SERVER — соберите сервер или укажите SERVER=" >&2; exit 1; }

WORK="$(mktemp -d)"
JAR="$WORK/cookies"
PASS=0
FAIL=0
ok()  { echo "  [ok]   $1"; PASS=$((PASS + 1)); }
bad() { echo "  [ПРОВАЛ] $1"; FAIL=$((FAIL + 1)); }

"$SERVER" --http-port "$HTTP_PORT" --ws-port "$WS_PORT" \
          --web-root "$ROOT/web" --data-dir "$WORK/data" > "$WORK/server.log" 2>&1 &
PID=$!
PID2=
trap 'kill $PID $PID2 2>/dev/null; rm -rf "$WORK"' EXIT

up=0
for _ in $(seq 50); do
    curl -s -o /dev/null "$BASE/api/config" && { up=1; break; }
    sleep 0.1
done
if [ "$up" -ne 1 ]; then
    echo "сервер не ответил за 5 секунд" >&2
    tail -40 "$WORK/server.log" >&2
    exit 1
fi

# req МЕТОД ПУТЬ [ТЕЛО] — код ответа кладёт в $CODE, тело в $body.
req() {
    local args=(-s -b "$JAR" -c "$JAR" -o "$WORK/body" -w '%{http_code}' -X "$1" "$BASE$2")
    [ $# -ge 3 ] && args+=(-H 'Content-Type: application/json' --data "$3")
    CODE="$(curl "${args[@]}")"
    body="$(cat "$WORK/body" 2>/dev/null)"
    rm -f "$WORK/body"
}

echo "=== Сервер поднялся ==="
req GET /api/config
[ "$CODE" = 200 ] && echo "$body" | jq -e . >/dev/null \
    && ok "GET /api/config отвечает JSON" || bad "GET /api/config: $CODE $body"
req GET /
[ "$CODE" = 200 ] || [ "${CODE:0:1}" = 3 ] \
    && ok "веб-клиент раздаётся ($CODE)" || bad "GET /: $CODE"

echo "=== Аккаунт ==="
req GET /api/me
[ "$CODE" = 401 ] && ok "без сессии /api/me — 401" || bad "без сессии /api/me: $CODE"

req POST /api/auth/register '{"login":"smoke","password":"correct horse battery","display_name":"Смоук"}'
[ "$CODE" = 200 ] && [ "$(echo "$body" | jq -r .user.login)" = smoke ] \
    && ok "регистрация" || bad "регистрация: $CODE $body"

req POST /api/auth/register '{"login":"smoke","password":"correct horse battery","display_name":"Дубль"}'
[ "$CODE" = 409 ] && ok "повторный логин — 409" || bad "повторный логин: $CODE $body"

req GET /api/me
[ "$CODE" = 200 ] && [ "$(echo "$body" | jq -r .user.display_name)" = "Смоук" ] \
    && ok "сессия по куке, кириллица в имени цела" || bad "/api/me после регистрации: $CODE $body"

echo "=== Личные комнаты ==="
req GET /api/me/rooms
[ "$CODE" = 200 ] && echo "$body" | jq -e '.rooms | type == "array"' >/dev/null \
    && ok "список комнат" || bad "список комнат: $CODE $body"

echo "=== Выход ==="
req POST /api/auth/logout
[ "$CODE" = 200 ] && ok "выход" || bad "выход: $CODE"
req GET /api/me
[ "$CODE" = 401 ] && ok "после выхода сессии нет" || bad "после выхода /api/me: $CODE"

req POST /api/auth/login '{"login":"smoke","password":"неправильный"}'
[ "$CODE" = 401 ] && ok "чужой пароль — 401" || bad "чужой пароль: $CODE $body"

req POST /api/auth/login '{"login":"smoke","password":"correct horse battery"}'
[ "$CODE" = 200 ] && ok "вход снова" || bad "вход: $CODE $body"

echo "=== Настройки от прошлой версии ==="
OLD="$WORK/old"
mkdir -p "$OLD"
printf '[server]\nname = Дача, второй этаж\n\n[chat]\nhistory_size = 77\n# моя заметка\n' > "$OLD/meetup.conf"
cp "$OLD/meetup.conf" "$WORK/was.conf"
# old_run — поднять сервер на этой папке, забрать /api/config, погасить.
old_run() {
    "$SERVER" --http-port $((HTTP_PORT + 1)) --ws-port $((WS_PORT + 1)) \
              --web-root "$ROOT/web" --data-dir "$OLD" > "$WORK/old.log" 2>&1 &
    PID2=$!
    body=
    for _ in $(seq 50); do
        body="$(curl -s "http://127.0.0.1:$((HTTP_PORT + 1))/api/config")" && break
        sleep 0.1
    done
    kill $PID2 2>/dev/null; wait $PID2 2>/dev/null; PID2=
}
old_run
CONF="$OLD/meetup.conf"
tr -d '\r' < "$CONF" | grep -q '^#text_max = ' && grep -q '^\[media\]' "$CONF" \
    && ok "новые ключи дописаны" || bad "новые ключи не дописаны"
[ "$(grep -cE '^(name = Дача, второй этаж|history_size = 77|# моя заметка)$' "$CONF")" = 3 ] \
    && [ "$(grep -cE '^[a-z_]+ *=' "$CONF")" = 2 ] \
    && [ "$(echo "$body" | jq -r .name)" = "Дача, второй этаж" ] \
    && ok "значения и заметки человека целы" || bad "файл человека изменён: $body"
cmp -s "$CONF.bak" "$WORK/was.conf" && ok "прежний файл — в .bak" || bad "копия не та"
cp "$CONF" "$WORK/first.conf"
old_run
cmp -s "$CONF" "$WORK/first.conf" && ok "второй запуск файл не трогает" || bad "второй запуск правит файл снова"

echo
echo "прошло: $PASS, провалено: $FAIL"
if [ "$FAIL" -ne 0 ]; then
    echo "--- журнал сервера ---"
    tail -40 "$WORK/server.log"
    [ -f "$WORK/old.log" ] && tail -20 "$WORK/old.log"
    exit 1
fi
