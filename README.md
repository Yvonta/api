# Yvonta API

The standalone Yvonta API in C — user stuff and sessions only:
accounts, Api-Tokens, `userid` login tokens and user resolve,
clone records, worlds and maps, and credits (Mollie purchases,
an append-only ledger, idempotent usage reports). No AI lives
here: Brains does the thinking, Axon does voice and speech
conversion, Womb serves avatar files. Design:
`yvonta-api-design.md` + `yvonta-api-datamodel.md` (Yvonta
documentation repo, `Design/`).

## Build

Debian/Ubuntu dependencies:

```
sudo apt install build-essential cmake libmariadb-dev \
    libmicrohttpd-dev libcjson-dev libcurl4-openssl-dev \
    libssl-dev libargon2-dev mariadb-server
```

```
cmake -S . -B build
cmake --build build
```

## Database

```
sudo mariadb < schema/yvontaapi.sql
sudo mariadb -e "CREATE USER 'yvontaapi'@'127.0.0.1' IDENTIFIED BY '...';
  GRANT SELECT, INSERT, UPDATE, DELETE ON yvontaapi.* TO 'yvontaapi'@'127.0.0.1';"
```

## Configure and run

Copy `yvontaapi.conf.example` to `yvontaapi.conf` and fill it
in, or set `YVONTA_*` environment variables (they win over the
file). Secrets never live in code.

```
./build/yvontaapi --config yvontaapi.conf
```

Maintainer signup is manual in v1:

```
./build/yvontaapi --create-maintainer you@example.com 'a-password' 'Your Name' --config yvontaapi.conf
```

## Surface

JSON-RPC 2.0 at `POST /appapi/v2` — every call carries the
`Api-Token` header; login sessions travel as a `sessionid`
cookie next to it. The result convention is EgoLink's:
`result {code, message, data}`, success is `code == 0`.

Proven methods: `register`, `login`, `logout`, `isloggedin`,
`balance`, `userstats`, `persona`.

Finishing-work methods: `apitokencreate`, `apitokenlist`,
`apitokenrevoke`, `useridissue`, `useridrevoke`, `userresolve`
(the Axon hello path: apikey + userid in, a connection-scoped
sessionid plus id/type/name/world/permissions out — for clones
also `voiceid`/`voicesampleref`/`consentcloud`, never persona
or balance), `clonecreate`, `cloneupdate`, `clonelist`,
`cloneget` (the Brains clone-row fetch, Api-Token + the clone's
`userid`), `clonedelete`, `worldcreate`, `worldupdate`,
`worldget`, `worldlist`, `worlddelete`, `worldmemberadd`,
`worldmemberremove`, `worldmemberlist`, `usagereport`
(idempotent on `requestid`, 24-hour late window, balance never
negative), `purchasecreate`, `purchaselist`, `ledgerlist`,
`mapget` (a world's published map as JSON for clients — the
Subworlds client's step 3; same read rule as the REST map
below, `1404` when the world has no published map).

REST: the map of a world is a resource with an ETag —
`GET /v1/worlds/{id}/map`, `GET .../map/geometry`
(`If-None-Match` → 304), `GET/PUT .../map/draft` (`If-Match`
optimistic locking, 409 on conflict), `POST .../map/publish`
(full validation, errors as `{path, code, message}`),
`POST .../map/rollback`. Mollie webhooks land on
`POST /webhooks/mollie` and credit the balance only after the
payment status is verified with Mollie server-side.

## Credits in short

1 credit = €0.01, packs and per-stage prices in the config
file, credits never expire. Brains reports LLM usage and
embedding usage (stage `embedding`, its own price line -
Brains design v2 decision 5; reported by Brains only, never
by Axon), Axon reports STT/TTS usage; each report debits the
maintainer behind the reporter's Api-Token. Sandbox
Api-Tokens grant free test credits once per maintainer
(config `sandboxgrant`).

## Choices where the design was open

- HTTP library: **libmicrohttpd** (datamodel §8 item 1 left it
  open; chosen over libwebsockets for a plain HTTP/JSON API).
- Passwords: **Argon2id** via libargon2 (datamodel rule 3).
- New method names are the design §3.2 proposals made concrete
  (listed above); map editing is REST, per the design's
  recommendation.
- `userstats.usersplaying` is Axon live state and not known
  here; the method returns 0 for it, `usersonline` counts live
  login sessions.
- Mollie test mode (`mollietestmode=1`) replaces Mollie with a
  local double so the purchase → webhook → credit flow can be
  exercised without a key. Off by default; never in production.
- Refunded/charged-back purchases are recorded on the purchase
  row and audited; there is no automatic balance clawback in
  v1.
