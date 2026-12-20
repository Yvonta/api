#!/usr/bin/env python3
"""Concurrency checks for the usagereport debit path.

Stands the REAL API binary up against a REAL MariaDB (the
suite owns the yvontaapi database on this machine and
rebuilds it from schema/yvontaapi.sql), bootstraps a
maintainer + Api-Token + two clones with the binary's own
calls, then fires PAIRED simultaneous usage reports - two
reporters, one barrier release - the shape that raced
before the 2026-12-20 fix (Brains step-4 suite): the old
insert-then-lock order deadlocked on the maintainer row's
share-to-exclusive upgrade, the deadlock victim's failed
balance read was ignored, and it wrote a phantom balance
of 0 back, zeroing the maintainer.

Phase 1: 80 pairs of distinct requestids at 1 credit each
(stage llm, 100 units at the default price 1/100) from a
1000-credit balance. The balance must end at exactly 840,
every report must charge exactly 1, the ledger must hold
all 160 debits with balanceafter values 999..840 each
exactly once, and no report may see a phantom 0.

Phase 2: 20 pairs firing the SAME requestid simultaneously.
Each pair must debit exactly once (one duplicate=0, one
duplicate=1) - 20 credits in total.

    python3 tests/test_usagereport_concurrency.py

Standard library only (plus the mariadb client binary).
"""
import http.client
import json
import os
import subprocess
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
API = os.path.join(ROOT, "build", "yvontaapi")
SCHEMA = os.path.join(ROOT, "schema", "yvontaapi.sql")
WORKDIR = "/tmp/yvontaapi-concurrency-test"
PORT = 18098

DBUSER = "yvontaapi"
DBPASS = "apitest-pass-0123456789"

RESULTS = []


def report(name, ok, detail=""):
    RESULTS.append(ok)
    print(f"{'PASS' if ok else 'FAIL'}  {name}  {detail}", flush=True)


def sql(statement, user="root", password=None, host=None, db=None):
    argv = ["mariadb", "--batch", "--raw"]
    if host:
        argv += ["-h", host]
    argv += ["-u", user]
    if password:
        argv += [f"-p{password}"]
    if db:
        argv += [db]
    argv += ["-e", statement]
    out = subprocess.run(argv, capture_output=True, text=True)
    if out.returncode != 0:
        raise RuntimeError(f"mariadb failed: {out.stderr.strip()}")
    return out.stdout


def app_sql(statement):
    kwargs = {"user": DBUSER, "password": DBPASS,
              "host": "127.0.0.1", "db": "yvontaapi"}
    return sql(statement, **kwargs)


def prepare():
    os.makedirs(WORKDIR, exist_ok=True)
    sql("DROP DATABASE IF EXISTS yvontaapi;")
    with open(SCHEMA) as f:
        schema = f.read()
    proc = subprocess.run(["mariadb", "-u", "root"], input=schema,
                          capture_output=True, text=True)
    if proc.returncode != 0:
        raise RuntimeError(f"schema load failed: {proc.stderr.strip()}")
    sql(f"CREATE USER IF NOT EXISTS '{DBUSER}'@'127.0.0.1' "
        f"IDENTIFIED BY '{DBPASS}';"
        f"ALTER USER '{DBUSER}'@'127.0.0.1' IDENTIFIED BY '{DBPASS}';"
        f"GRANT SELECT, INSERT, UPDATE, DELETE ON yvontaapi.* "
        f"TO '{DBUSER}'@'127.0.0.1'; FLUSH PRIVILEGES;")


def write_conf():
    conf = os.path.join(WORKDIR, "yvontaapi.conf")
    with open(conf, "w") as f:
        f.write(f"port={PORT}\n")
        f.write("dbhost=127.0.0.1\ndbport=3306\n")
        f.write(f"dbuser={DBUSER}\ndbpass={DBPASS}\ndbname=yvontaapi\ndbpool=8\n")
        f.write("mollietestmode=1\npublicbaseurl=http://127.0.0.1\n")
    return conf


def bootstrap(conf, *args):
    out = subprocess.run([API, *args, "--config", conf],
                         capture_output=True, text=True)
    if out.returncode != 0:
        raise RuntimeError(f"bootstrap {args[0]} failed: {out.stderr.strip()}")
    return out.stdout


class Api:
    def __init__(self, apikey):
        self.apikey = apikey
        self.cookie = None

    def raw(self, method, params):
        body = json.dumps({"jsonrpc": "2.0", "id": 1, "method": method,
                           "params": params}).encode()
        conn = http.client.HTTPConnection("127.0.0.1", PORT, timeout=30)
        headers = {"Content-Type": "application/json",
                   "Api-Token": self.apikey}
        if self.cookie:
            headers["Cookie"] = self.cookie
        conn.request("POST", "/appapi/v2", body, headers)
        resp = conn.getresponse()
        raw = resp.read().decode()
        setcookie = resp.getheader("Set-Cookie")
        conn.close()
        if setcookie:
            self.cookie = setcookie.split(";")[0]
        return (json.loads(raw).get("result") or {})

    def call(self, method, params):
        result = self.raw(method, params)
        if result.get("code") != 0:
            raise RuntimeError(f"{method} -> code {result.get('code')}: "
                               f"{result.get('message')}")
        return result.get("data") or {}


def start_server(conf):
    proc = subprocess.Popen([API, "--config", conf],
                            stdout=subprocess.DEVNULL,
                            stderr=subprocess.DEVNULL)
    api = Api("__probe__")
    deadline = time.time() + 20
    while time.time() < deadline:
        try:
            api.raw("isloggedin", {})
            return proc
        except Exception:
            time.sleep(0.2)
    proc.terminate()
    raise RuntimeError("API server did not come up")


def usage(api, token, requestid):
    return api.raw("usagereport",
                   {"userid": token, "requestid": requestid,
                    "stage": "llm", "route": "cortex", "units": 100})


def fire_pair(apikey, jobs):
    """Run two usagereport calls released on one barrier.

    jobs: [(token, requestid), (token, requestid)].
    Returns the two result envelopes, in job order."""
    barrier = threading.Barrier(2)
    results = [None, None]

    def worker(idx, token, requestid):
        api = Api(apikey)
        barrier.wait()
        try:
            results[idx] = usage(api, token, requestid)
        except Exception as exc:  # a dead connection is a result too
            results[idx] = {"code": -1, "message": str(exc)}

    threads = [threading.Thread(target=worker, args=(i, t, r))
               for i, (t, r) in enumerate(jobs)]
    for t in threads:
        t.start()
    for t in threads:
        t.join()
    return results


def db_balance(maintainerid):
    out = app_sql(f"SELECT balancecredits FROM users WHERE id = {maintainerid};")
    return int(out.strip().splitlines()[-1])


def main():
    prepare()
    stamp = f"{int(time.time())}-{os.getpid()}"
    email = f"race-test-{stamp}@example.com"
    password = "RaceTest!234"
    conf = write_conf()
    server = start_server(conf)
    try:
        bout = bootstrap(conf, "--create-maintainer", email, password,
                         "Race Test")
        maintainerid = int(bout.split("users.id=")[1].split()[0])
        bout = bootstrap(conf, "--create-apitoken", email, "racetest")
        apikey = bout.split("token=")[1].split()[0]

        api = Api(apikey)
        api.call("login", {"email": email, "password": password})
        tokens = []
        for name in ("Race Kloon A", "Race Kloon B"):
            cloneid = int(api.call("clonecreate", {"name": name})["clone"]["id"])
            tokens.append(api.call("useridissue", {"targetid": cloneid})["userid"])
        app_sql(f"UPDATE users SET balancecredits = 1000 WHERE id = {maintainerid};")

        # ---------- phase 1: 80 pairs, distinct requestids ----------
        pairs = 80
        bad = []
        seen_balances = []
        all_balances = []
        for p in range(pairs):
            res = fire_pair(apikey, [(tokens[0], f"race-{p}-a"),
                                     (tokens[1], f"race-{p}-b")])
            for r in res:
                d = r.get("data") or {}
                if r.get("code") == 0 and "balance" in d:
                    all_balances.append(d.get("balance"))
                if r.get("code") != 0 or d.get("creditscharged") != 1 \
                        or d.get("duplicate") is not False:
                    bad.append(r)
                else:
                    seen_balances.append(d.get("balance"))
        report("phase 1: all 160 paired reports charged exactly 1 credit",
               not bad, f"bad={bad[:3]}")
        report("phase 1: no report saw a phantom 0 balance",
               len(all_balances) == 160 and all(b > 0 for b in all_balances),
               f"min={min(all_balances) if all_balances else None}")
        report("phase 1: reported balances are 999..840, each exactly once",
               sorted(seen_balances) == list(range(840, 1000)),
               f"count={len(seen_balances)}")
        final = db_balance(maintainerid)
        report("phase 1: final balance is exactly 1000 - 160 = 840",
               final == 840, f"balance={final}")
        out = app_sql("SELECT COUNT(*), SUM(-credits), COUNT(DISTINCT balanceafter), "
                      "MIN(balanceafter), MAX(balanceafter) FROM creditledger "
                      "WHERE requestid LIKE 'race-%';")
        count, total, distinct, low, high = out.strip().splitlines()[-1].split("\t")
        report("phase 1: ledger holds all 160 debits, balanceafter 840..999 distinct",
               int(count) == 160 and int(total) == 160 and int(distinct) == 160
               and int(low) == 840 and int(high) == 999,
               f"count={count} sum={total} distinct={distinct} range={low}..{high}")
        out = app_sql("SELECT COUNT(*) FROM creditledger "
                      "WHERE requestid LIKE 'race-%' AND credits = 0;")
        zero_rows = int(out.strip().splitlines()[-1])
        report("phase 1: no zero-credit ledger rows (the old phantom write)",
               zero_rows == 0, f"rows={zero_rows}")

        # ---------- phase 2: 20 pairs, same requestid ----------
        before = db_balance(maintainerid)
        dup_bad = []
        for p in range(20):
            res = fire_pair(apikey, [(tokens[0], f"dup-{p}"),
                                     (tokens[0], f"dup-{p}")])
            flags = sorted((r.get("data") or {}).get("duplicate")
                           for r in res)
            charged = sum((r.get("data") or {}).get("creditscharged", 0)
                          for r in res)
            if any(r.get("code") != 0 for r in res) or flags != [False, True] \
                    or charged != 2:  # both envelopes report the one charge of 1... see below
                dup_bad.append(res)
        after = db_balance(maintainerid)
        report("phase 2: every simultaneous duplicate pair debited exactly once",
               not dup_bad and before - after == 20,
               f"bad={dup_bad[:2]} balance {before} -> {after}")
        out = app_sql("SELECT COUNT(*) FROM creditledger WHERE requestid LIKE 'dup-%';")
        rows = int(out.strip().splitlines()[-1])
        report("phase 2: ledger holds exactly 20 duplicate-pair debits",
               rows == 20, f"rows={rows}")
    finally:
        server.terminate()

    print(f"\n{sum(RESULTS)}/{len(RESULTS)} checks passed")
    return 0 if all(RESULTS) else 1


if __name__ == "__main__":
    sys.exit(main())
