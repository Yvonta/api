# Yvonta API — build log

Started 2026-12-14. Building the full Yvonta API in C from
`yvonta-api-design.md` + `yvonta-api-datamodel.md`, decided state
(decisions items 1-33, 45-48). Dirk creates the GitHub repo himself;
nothing is pushed anywhere.

## Stages
- [x] 0. Read design + datamodel fully; study Dirk's C style (aura-clonewomb).
- [x] 1. Environment: MariaDB server + dev libs.
- [x] 2. Schema .sql (10 tables, from datamodel appendix).
- [x] 3. Core modules: config, log, database, util (hash/random/hex).
- [x] 4. httpserver + jsonrpc plumbing.
- [x] 5. user module: register/login/logout/isloggedin/balance/userstats/presona.
- [x] 6. token module: Api-Token CRUD, userid issue/revoke/rotate, userresolve.
- [x] 7. clone CRUD + clone fetch for Brains.
- [x] 8. world + worldmembers.
- [x] 9. map: draft/publish/rollback, geometry validation + canonical JSON + ETag GETs.
- [x] 10. credits: packs, Mollie checkout + webhook, usage report (idempotent), ledger.
- [x] 11. Build with warnings, run against local MariaDB, curl smoke tests.
- [x] 12. README + zip.

## Notes / choices where the design is open
- HTTP library: libmicrohttpd (datamodel §8 item 1 was open; libmicrohttpd
  chosen over libwebsockets for a plain HTTP/JSON server — simpler request
  model; noted for Dirk).
- Passwords: Argon2id via libargon2 (datamodel rule 3).
- New JSON-RPC method names (design §3.2 says names are proposals):
  userresolve, useridissue, useridrevoke, apitokencreate, apitokenlist,
  apitokenrevoke, clonecreate, cloneupdate, clonelist, cloneget,
  worldcreate, worldupdate, worldget, worldlist, worldmemberadd,
  worldmemberremove, worldmemberlist, usagereport, purchasecreate,
  purchaselist, ledgerlist. Map editing is REST per design recommendation.

## Environment notes
- First `apt-get update` hung on the mirror; retry with acquire
  timeouts worked. MariaDB 10.11.14 installed; schema applied
  cleanly (all 10 tables, checks and FKs accepted).
- libmariadb-dev on Ubuntu noble ships <mysql.h> in
  /usr/include/mariadb (not <mysql/mysql.h>); CMake finds both.
- Bootstrap: the first maintainer and first Api-Token are created
  on the server console (`--create-maintainer`,
  `--create-apitoken`), matching manual v1 signup. After that,
  login + apitokencreate work through the API.
- A user's home world (`users.worldid`) is read by userresolve
  but no API method sets it in v1 (operator/DB or future
  dashboard, per the design's dashboard-first stance, §8.4).
- `userstats.usersplaying` returns 0: playing is Axon live
  state (datamodel §6 marks it a decision); usersonline counts
  live login sessions.
- Refund/chargedback webhooks record the purchase status and
  an audit row; no automatic balance clawback in v1.

## Bugs found by the smoke tests and fixed
1. `mysql_affected_rows()` does not reflect prepared statements,
   so optimistic-lock and status-flip checks read garbage.
   DATABASE_EXEC now records `mysql_stmt_affected_rows()` per
   pooled connection; DATABASE_AFFECTED reads that.
2. MariaDB HEX() returns uppercase while our own SHA-256 hex is
   lowercase; ETag comparison and handed-out map hashes are
   now normalized to lowercase.

## Smoke test results (2026-12-14, local MariaDB + mollietestmode)
41/41 scripted checks passed, plus extra manual checks:
- login maintainer, isloggedin (raw cookie), balance
- apitokencreate (sandbox) -> one-time 1000-credit grant; balance 1000
- register user; useridissue for user and for clone
- worldcreate, worldmemberadd, worldlist, worldmemberlist
- map: draft save (If-Match 0 -> revision 1), publish -> version 1,
  geometry fetch, If-None-Match -> 304, stale If-Match -> 409,
  publish without a default spawn -> 422 with {path,code,message},
  rollback version 1 -> new published version 3
- userresolve for user (world, map version/hash, default spawn)
  and for clone (voiceid/voicesampleref/consentcloud present,
  roletext/persona absent); resolve after useridrevoke -> refused
- presona returns {owner,name,role,voice}; cloneget (Brains path)
  returns the full row incl. consent; clonecreate/update/list/delete
- usagereport llm 1000 units -> 10 credits debited; same requestid
  again -> duplicate, no second debit; stt 600 units -> 60 credits;
  reportedat older than 24h -> rejected; balance 1000 -> 930
- purchasecreate (pack small) -> Mollie test payment; webhook ->
  balance +1000 and purchase paid; replayed webhook -> no change;
  purchaselist, ledgerlist show purchase/grant/debit rows
- logout -> isloggedin fails; wrong password -> 1401 + authfail row
- log table holds audit rows (tokencreate, useridissue/revoke,
  clonecreate, worldcreate, mapdraft/mappublish/maprollback) and
  authfail rows (login, hello); server stderr log contains no
  credential values (grep-verified)

## Not tested
- Real Mollie API (no key): create-payment request shape and the
  webhook verification fetch are implemented per Mollie's API
  but only exercised through the test double.
- TLS termination (deploy behind a reverse proxy / the VPS),
  load/concurrency beyond the 8-connection pool smoke level,
  and the nightly jobs of datamodel §5 (authfail purge, ledger
  drift check) - those are operations, not endpoints.
