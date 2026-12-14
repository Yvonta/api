#!/usr/bin/env bash
# Yvonta API rooktest: register -> login -> isloggedin -> balance
# -> useridissue -> userresolve, in één keer.
#
# Gebruik:
#   ./yvonta-api-smoketest.sh [basis-url]
# Standaard basis-url: http://localhost:8080
# Het script vraagt om je Api-Token (wordt niet getoond en nergens bewaard).
# Elke run registreert een nieuwe testgebruiker met een uniek e-mailadres,
# dus je kunt hem zo vaak draaien als je wilt.
set -u

BASE="${1:-http://localhost:8080}"
URL="$BASE/appapi/v2"
COOKIES="$(mktemp)"
trap 'rm -f "$COOKIES"' EXIT

command -v curl >/dev/null || { echo "curl ontbreekt"; exit 1; }
command -v python3 >/dev/null || { echo "python3 ontbreekt (nodig om JSON te lezen)"; exit 1; }

read -rsp "Api-Token: " TOKEN
echo
[ -n "$TOKEN" ] || { echo "Geen token ingevoerd."; exit 1; }

EMAIL="rooktest-$(date +%s)-$$@example.com"
PASSWORD="rooktest-geheim-123"

# call <id> <method> <params-json> [extra curl-args...]
# Print het antwoord en zet CODE en DATA (als JSON) voor de aanroeper.
call() {
    local id="$1" method="$2" params="$3"; shift 3
    local body="{\"jsonrpc\":\"2.0\",\"id\":$id,\"method\":\"$method\",\"params\":$params}"
    local response
    response="$(curl -s "$@" -X POST "$URL" \
        -H "Api-Token: $TOKEN" -H 'Content-Type: application/json' \
        -d "$body")" || { echo "  !! geen verbinding met $URL - draait de server?"; exit 1; }
    # Toon het antwoord, maar met sessionid/userid-token afgekort.
    printf '%s' "$response" | python3 -c '
import json, sys
try:
    r = json.load(sys.stdin)
    d = (r.get("result") or {}).get("data") or {}
    for k in ("sessionid", "userid"):
        if isinstance(d.get(k), str) and len(d[k]) > 12:
            d[k] = d[k][:8] + "..."
    print("  " + json.dumps(r))
except Exception:
    print("  (geen JSON-antwoord)")'
    CODE="$(printf '%s' "$response" | python3 -c \
        'import json,sys; print(json.load(sys.stdin)["result"]["code"])' 2>/dev/null || echo "?")"
    DATA="$(printf '%s' "$response" | python3 -c \
        'import json,sys; print(json.dumps(json.load(sys.stdin)["result"].get("data") or {}))' 2>/dev/null || echo '{}')"
    if [ "$CODE" != "0" ]; then
        echo "  !! $method gaf code $CODE - hier stopt de rooktest."
        exit 1
    fi
}

field() { # field <naam> : haal een veld uit $DATA
    printf '%s' "$DATA" | python3 -c \
        "import json,sys; print(json.load(sys.stdin).get('$1',''))"
}

echo "1. register ($EMAIL)"
call 1 register "{\"email\":\"$EMAIL\",\"password\":\"$PASSWORD\",\"name\":\"Rooktest\"}"
USERID_NUM="$(field userid)"
echo "   -> numeriek userid: $USERID_NUM (dit is de targetid voor stap 5)"

echo "2. login (sessionid-cookie wordt bewaard)"
call 2 login "{\"email\":\"$EMAIL\",\"password\":\"$PASSWORD\"}" -c "$COOKIES"

echo "3. isloggedin"
call 3 isloggedin '{}' -b "$COOKIES"

echo "4. balance (saldo van de maintainer achter je Api-Token)"
call 4 balance '{}' -b "$COOKIES"

echo "5. useridissue voor targetid $USERID_NUM"
call 5 useridissue "{\"targetid\":$USERID_NUM}" -b "$COOKIES"
USERID_TOKEN="$(field userid)"
echo "   -> userid-token ontvangen (${#USERID_TOKEN} tekens, wordt niet volledig getoond)"

echo "6. userresolve (het Axon-pad: alleen Api-Token + userid, geen cookie)"
call 6 userresolve "{\"userid\":\"$USERID_TOKEN\"}"

echo
echo "Alles groen: register, login, sessie, saldo, userid en userresolve werken."
