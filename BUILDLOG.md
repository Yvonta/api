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

## Follow-up 2026-12-20: embedding usage stage (Brains v2 decision 5)

Dirk decided 2026-12-16 that embedding usage gets its OWN
tariff, not folded into stage=llm. Built now, ahead of Brains'
hybrid-retrieval step:

- `usagereport` accepts stage `embedding` (credits.c stage
  list). Every existing rule applies unchanged: Api-Token +
  reporter userid auth, requestid idempotency, 24-hour late
  window, debit capped so the balance never goes negative,
  append-only ledger row carrying the stage. Stage discipline
  is unchanged: embedding is reported by Brains only; Axon
  never sends it (nothing server-side can enforce who holds
  the token - the discipline lives in the reporters, as with
  llm/stt today).
- Own price line, same mechanism as every stage:
  `price.embedding=<num>/<den>` in the config, default price
  0/1 (free placeholder; Dirk prices it). Units are embedded
  tokens, like llm units.
- Schema: 'embedding' appended to the stage ENUM of
  `usagereports` and `creditledger` (appended at the end, so
  existing ENUM values keep their meaning). Dirk's running
  database needs the one-time migration:
    ALTER TABLE usagereports MODIFY stage
      ENUM('stt','llm','tts','voiceclone','avatar','hosting',
      'other','embedding') NOT NULL;
    ALTER TABLE creditledger MODIFY stage
      ENUM('stt','llm','tts','voiceclone','avatar','hosting',
      'other','embedding') NULL;
- Defect found and fixed on the way (config.c): a
  `price.<stage>` config line used to APPEND a second entry
  under the same stage name, and CONFIG_PRICEFOR returns the
  first match - so a price set in the config file silently
  never took effect (the shipped example values equal the
  defaults, which is why nobody noticed). A price line now
  REPLACES the existing entry for its stage, as the example
  config always promised. CONFIG_MAX_STAGES 8 -> 16 so the
  price table is not exhausted by the eighth default stage.

## Tests (2026-12-20)

- New `tests/test_api.py` (stdlib only): the real binary
  against a real MariaDB, bootstrapped maintainer/token/clone
  through the API's own calls. 15/15 passed: balance, llm
  report + duplicate, stt report, embedding report at
  price.embedding=1/10 (250 units -> 25 credits), embedding
  duplicate (no second debit), llm-vs-embedding price
  independence (same 250 units: 3 vs 25 credits), ledger row
  under stage=embedding, unknown stage refused, embedding
  report outside the 24h window refused, inside accepted,
  missing Api-Token refused, debit capped at a 5-credit
  balance (never negative), and - after a restart without a
  price.embedding line - the default price 0 records the
  report and charges nothing.
- The original build's 41 ad-hoc curl checks were never saved
  into this tree, so there was nothing to re-run verbatim;
  tests/test_api.py is the rebuilt equivalent for the credits
  surface. As a consumer-side regression, the Brains step-3
  suite (real API + Axon + Brains, metering included) passes
  20/20 against this updated API.
- Clean rebuild from scratch: zero warnings (-Wall -Wextra).
- Not tested: a real Brains reporting embedding stage (that
  reporter is the hybrid-retrieval step, not built yet), and
  everything already listed under "Not tested" above.

## Follow-up 2026-12-20: usagereport race fixed (the lock Dirk approved)

- Found by the Brains step-4 suite, reproduced standalone:
  two usagereport calls arriving together could ZERO the
  maintainer's balance. Mechanism, pinned down in credits.c:
  the debit transaction INSERTed the usagereports row first
  and took the maintainer row lock (SELECT ... FOR UPDATE)
  only after. The insert itself takes a foreign-key SHARE
  lock on that same users row (fkusagereportsmaintainer), so
  two concurrent reports deadlocked on the share-to-exclusive
  upgrade. InnoDB killed one victim - and the victim's failed
  balance read was IGNORED (balancetext stayed "0"), so it
  went on in autocommit with a phantom balance of 0, charged
  0, and wrote balancecredits = 0 back. Every later report
  then saw 0. One reporter never triggers it; two metering
  Brains processes do.
- The fix (credits.c, usagereport path only; no schema
  change): the whole debit is still one transaction, but the
  maintainer row is locked FIRST - SELECT balancecredits ...
  FOR UPDATE as the transaction's first statement, its
  result now checked (a failed lock read aborts with 1500;
  the balance is never guessed). Concurrent reports for one
  maintainer queue on that lock instead of racing. The
  idempotency insert sits inside the same locked
  transaction, so two simultaneous reports with the same
  requestid also resolve to exactly one debit; the schema's
  UNIQUE KEY uqrequestid on usagereports.requestid already
  existed and stays the backstop (no new index needed). The
  balance write is one atomic in-place update inside the
  transaction (balancecredits = balancecredits - <capped
  debit>), never a value computed from an earlier read
  written back. Every existing rule is unchanged: requestid
  idempotency (duplicate acks with the original charge),
  the 24-hour window, the capped never-negative debit, all
  stages and prices as before.
- Evidence (new tests/test_usagereport_concurrency.py,
  stdlib only: real binary + real MariaDB, two clone
  reporters released in barrier-synchronised pairs):
  BEFORE the fix - balance zeroed by pair 2 of 80: final
  balance 0 instead of 840, 155 of 160 ledger rows with
  credits = 0 / balanceafter = 0, only 5 real credits
  debited (2/8 checks). AFTER the fix - 8/8: all 160 paired
  reports charged exactly 1 credit, reported balances
  999..840 each exactly once, final balance exactly 840,
  ledger complete with distinct balanceafter 840..999, no
  zero-credit rows; 20 simultaneous same-requestid pairs
  debited exactly once each (840 -> 820, 20 ledger rows).
- Regression: tests/test_api.py 15/15 and the Brains step-3
  suite 20/20 against the fixed binary; clean rebuild,
  zero warnings (-Wall -Wextra).

## Follow-up 2026-12-20: `presona` renamed to `persona` (Dirk's decision)

- Dirk decided 2026-12-20 that the PHP-era misspelling may be
  corrected: EgoLink was never really in use, so NO backward
  compatibility is needed - he prefers logical over compatible.
  The JSON-RPC method `presona` is now `persona`; there is no
  alias, and a call to `presona` answers method-not-found
  (-32601) like any unknown method.
- Renamed in this tree: the dispatch entry in jsonrpc.c, the
  handler USER_PRESONA -> USER_PERSONA (user.c/user.h), the
  1404 message ("persona not found"), the header comments and
  the README method list. The handler itself is unchanged: it
  still resolves a clone name of the Api-Token's maintainer to
  {owner, name, role, voice} and still accepts and ignores
  `invars`. Earlier entries in this log keep the old spelling
  where they record what was built at the time.
- Same decision applied on the client side: EgoLink's
  EgoLinkPresona.cs -> EgoLinkPersona.cs (class EgoLinkPersona
  already read correctly), its call now sends `persona`;
  `parrent_id` -> `parentid` in the legacy storage DTO (the
  new API has no remote storage, so no server payload carries
  the old field name), and EgoLinkSocketSteam.cs ->
  EgoLinkSocketStream.cs (class EgoLinkSocketStream). The
  design documents in ~/workspace/your_files were swept to
  the new spelling in the same round.
- Tests: tests/test_api.py gained three checks (persona
  fetch returns the clone row, unknown name -> 1404, old
  spelling -> -32601) and passes 18/18; the usagereport
  concurrency suite still passes 8/8 and the Brains step-3
  suite 20/20 against the renamed binary. Clean rebuild,
  zero warnings (-Wall -Wextra).

## Follow-up 2026-12-24: `mapget` JSON-RPC method (Subworlds step 3)

- One new method on `/appapi/v2`, in the house patterns:
  `mapget {worldid}` (optional `version`) returns
  `{worldid, version, geometryhash, map}` — the world's
  published map document parsed back into a JSON object
  (`MAP_MAPGET` in src/map.c, registered in jsonrpc.c).
  Until now the mapversions store was reachable only over
  the REST resource; no JSON-RPC method could hand a map
  to a client. Read access reuses map.c's own rule (the
  session user or the Api-Token's maintainer with a role
  in the world, or a public world). Codes: 1401 no token,
  1001 no worldid, 1403 no access, 1404 no published map,
  1500 stored map not valid JSON.
- Why: the Subworlds client (step 3, "the world as data")
  fetches the configured world's map at world entry and
  builds its scene from the document's new `objects`
  array; the Axon geometry in the same document is
  untouched. The seed family-home map lives in the client
  tree (`subworlds/seed/`), not in this API.
- Tests: the existing suite still passes 18/18. A live
  smoke run against a real database published the seed
  map through the API's own canonical form and read it
  back with mapget: full document returned (geometry +
  14 objects), token-only read OK for the owner's token,
  and 1404/1401/1403/1001 verified on the four refusal
  shapes. Clean build, zero warnings (-Wall -Wextra).

## Follow-up 2026-12-26: spawn per clone in `userresolve`

- `TOKEN_USERRESOLVE` (src/token.c) no longer hands every
  participant the map's `default` spawn. The choice is now:
  a clone first takes a spawn of kind `clone` whose `key`
  equals his own name (a place of his own in the world,
  written in the map by the world designer), then the plain
  `clone` spawn, then `default`. Anyone else gets `default`,
  exactly as before. A key that matches nothing falls back
  silently, so a renamed clone never breaks his login.
- No schema change, no new field, no Axon change (verified
  in the Axon sources: `REALITY_SPAWN` trusts the resolve
  spawn outright, and its map parser already reads a
  per-spawn `key`), no client change. Accepted behaviour
  change: clones now land on the existing `clone` spawn
  instead of on top of the visitor at `default`.
- Why: the live-ISO kiosk world (New York) wants Brandon
  Cole and Stefan Brandt standing ~68 m apart so their
  conversations do not overlap; the map carries the two
  keyed spawns, the API only had to choose by name.
- Tests: tests/test_api.py phase 3 pins the order (keyed
  clone spawn wins; unkeyed clone -> clone spawn; renamed
  clone -> clone spawn; human -> default; clone on a map
  without a clone spawn -> default). Suite 23/23 on the
  normal build and on an ASan/UBSan build (no sanitizer
  reports); usagereport concurrency suite still 8/8.
  Clean build, zero warnings (-Wall -Wextra). The updated
  New York map itself also passed this API's own REST
  draft -> publish validation, and resolves against it
  end-to-end (Brandon -44,0,-2; Stefan 22,0,-18).
- One pre-existing quirk noticed while testing (not
  changed): userresolve's reply carries the
  connection-scoped `sessionid`, which the JSON-RPC layer
  sets as the session cookie - a cookie-storing caller
  that resolves mid-session overwrites its login session.
  Real callers (Axon) resolve without a login session, so
  nothing hits it today; the test resolves on a throwaway
  client, the way Axon does.

## 2026-12-26 - Dirk's static-libcurl link fix restored
Dirk had fixed the static-libcurl link failure himself
(commits "zlib" + "http2" in Yvonta/api: SSL_LIB and
NGHTTP2_LIB finds, nghttp2 + ssl + z on the link line);
the spawn-step commit of this tree overwrote it, which
is why a fresh clone failed to link on his machine today
("undefined reference to symbol 'inflateEnd'"). His
version is restored verbatim (state of his commit
edff92e) rather than replaced by the pkg-config pattern
the Subworlds client uses: his hand-named dependency
list is what his machine's /usr/local static curl needs.
Also adopted from his repo: LICENSE, build.sh and his
.gitignore (with this tree's *.conf protection lines
kept). His repo's src/commons.* and src/linkedlist.*
were NOT adopted: nothing in his repo references them
and his CMakeLists does not compile them.
  One adaptation was needed: his NGHTTP2_LIB find has no
  REQUIRED, so on a machine without the nghttp2 dev
  library the variable stays NOTFOUND and putting it on
  the link line is a hard CMake error (hit on the build
  VM). It is now linked only when found; on Dirk's
  machine, where it is found, the link line is unchanged.
