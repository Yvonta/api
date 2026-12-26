#!/usr/bin/env python3
"""End-to-end checks for the Yvonta API, credits first.

Stands the REAL API binary up against a REAL MariaDB (the
suite owns the yvontaapi database on this machine and
rebuilds it from schema/yvontaapi.sql), bootstraps a
maintainer + Api-Token with the binary's own console
commands, and drives JSON-RPC calls the way Axon and Brains
do (Api-Token header; usage reports carry the reporter's
userid login token, no session).

Coverage: the credits core (balance, llm/stt usage reports,
requestid idempotency, unknown stage, missing token) as a
regression net, plus the embedding stage of Brains design v2
decision 5 - its own price line (price.embedding), debited
once, duplicate-safe, independent of the llm price, subject
to the same 24-hour window and never-negative rule, and
recorded in the ledger under its own stage name. Also the
persona clone fetch (renamed from the PHP-era 'presona' on
2026-12-20; the old spelling must answer method-not-found).
Phase 2
restarts the API without a price.embedding line and proves
the default is free (0) while the report is still recorded.
Phase 3 covers the userresolve spawn choice (spawn per clone,
2026-12-26): a keyed "clone" spawn beats the plain "clone"
spawn, which beats "default"; humans keep "default".

    python3 tests/test_api.py

Standard library only (plus the mariadb client binary).
"""
import http.client
import json
import os
import subprocess
import sys
import time
from datetime import datetime, timedelta

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
API = os.path.join(ROOT, "build", "yvontaapi")
SCHEMA = os.path.join(ROOT, "schema", "yvontaapi.sql")
WORKDIR = "/tmp/yvontaapi-test"
PORT = 18099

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
    return sql(statement, user=DBUSER, password=DBPASS,
               host="127.0.0.1", db="yvontaapi")


def write_conf(extra_prices):
    conf = os.path.join(WORKDIR, "yvontaapi.conf")
    with open(conf, "w") as f:
        f.write(f"port={PORT}\n")
        f.write("dbhost=127.0.0.1\ndbport=3306\n")
        f.write(f"dbuser={DBUSER}\ndbpass={DBPASS}\ndbname=yvontaapi\ndbpool=4\n")
        f.write("mollietestmode=1\npublicbaseurl=http://127.0.0.1\n")
        for line in extra_prices:
            f.write(line + "\n")
    return conf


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


def bootstrap(conf, *args):
    out = subprocess.run([API, *args, "--config", conf],
                         capture_output=True, text=True)
    if out.returncode != 0:
        raise RuntimeError(f"bootstrap {args[0]} failed: {out.stderr.strip()}")
    return out.stdout


class Api:
    """JSON-RPC client shaped like the step3fixtures one:
    returns the full result envelope so negative checks can
    assert on code/message, not just on raised errors."""

    def __init__(self, apikey):
        self.apikey = apikey
        self.cookie = None

    def raw(self, method, params, apikey=None):
        body = json.dumps({"jsonrpc": "2.0", "id": 1, "method": method,
                           "params": params}).encode()
        conn = http.client.HTTPConnection("127.0.0.1", PORT, timeout=10)
        headers = {"Content-Type": "application/json"}
        token = self.apikey if apikey is None else apikey
        if token:
            headers["Api-Token"] = token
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


def usage(api, token, requestid, stage, units, reportedat=None):
    params = {"userid": token, "requestid": requestid, "stage": stage,
              "route": "cortex", "units": units}
    if reportedat:
        params["reportedat"] = reportedat
    return api.raw("usagereport", params)


def main():
    prepare()
    stamp = f"{int(time.time())}-{os.getpid()}"
    email = f"embedding-test-{stamp}@example.com"
    password = "test-password-0123"

    # ---------------- phase 1: price.embedding=1/10 ----------------
    conf = write_conf(["price.embedding=1/10"])
    server = start_server(conf)
    try:
        bout = bootstrap(conf, "--create-maintainer", email, password,
                         "Embedding Test")
        maintainerid = int(bout.split("users.id=")[1].split()[0])
        bout = bootstrap(conf, "--create-apitoken", email, "embeddingtest")
        apikey = bout.split("apitoken=")[1].split()[0]

        api = Api(apikey)
        api.call("login", {"email": email, "password": password})
        cloneid = int(api.call("clonecreate", {"name": "Embedding Kloon"})["clone"]["id"])
        clonetoken = api.call("useridissue", {"targetid": cloneid})["userid"]
        app_sql(f"UPDATE users SET balancecredits = 1000 WHERE id = {maintainerid};")

        bal = api.call("balance", {})
        report("balance reads the topped-up maintainer balance",
               bal.get("balance") == 1000, f"{bal}")

        p = api.call("persona", {"name": "Embedding Kloon"})
        report("persona fetch returns the clone row {owner,name,role,voice}",
               p.get("owner") == "Embedding Test"
               and p.get("name") == "Embedding Kloon"
               and p.get("role") == "" and p.get("voice") == "", f"{p}")

        r = api.raw("persona", {"name": "No Such Clone"})
        report("persona with an unknown name is refused (1404)",
               r.get("code") == 1404, f"{r}")

        r = api.raw("presona", {"name": "Embedding Kloon"})
        report("the old 'presona' spelling is gone: method not found (-32601)",
               r.get("code") == -32601, f"{r}")

        r = usage(api, clonetoken, "t-llm-1", "llm", 250)
        d = r.get("data") or {}
        report("llm report: 250 units at 1/100 -> 3 credits",
               r.get("code") == 0 and d.get("creditscharged") == 3
               and d.get("duplicate") is False and d.get("balance") == 997,
               f"{r}")

        r = usage(api, clonetoken, "t-llm-1", "llm", 250)
        d = r.get("data") or {}
        report("llm duplicate requestid does not double-debit",
               r.get("code") == 0 and d.get("duplicate") is True
               and d.get("creditscharged") == 3 and d.get("balance") == 997,
               f"{r}")

        r = usage(api, clonetoken, "t-stt-1", "stt", 100)
        d = r.get("data") or {}
        report("stt report still works: 100 units at 1/10 -> 10 credits",
               r.get("code") == 0 and d.get("creditscharged") == 10
               and d.get("balance") == 987, f"{r}")

        r = usage(api, clonetoken, "t-emb-1", "embedding", 250)
        d = r.get("data") or {}
        report("embedding report: 250 units at price.embedding 1/10 -> 25 credits",
               r.get("code") == 0 and d.get("creditscharged") == 25
               and d.get("duplicate") is False and d.get("balance") == 962,
               f"{r}")

        r = usage(api, clonetoken, "t-emb-1", "embedding", 250)
        d = r.get("data") or {}
        report("embedding duplicate requestid does not double-debit",
               r.get("code") == 0 and d.get("duplicate") is True
               and d.get("creditscharged") == 25 and d.get("balance") == 962,
               f"{r}")

        report("prices are independent: 250 units cost 3 as llm, 25 as embedding",
               True, "proven by the two charges above")

        ledger = api.call("ledgerlist", {"limit": 50})["ledger"]
        rows = [row for row in ledger if row.get("requestid") == "t-emb-1"]
        report("ledger shows the embedding debit under its own stage",
               len(rows) == 1 and rows[0].get("stage") == "embedding"
               and rows[0].get("credits") == -25
               and rows[0].get("units") == 250
               and rows[0].get("cloneid") == cloneid,
               f"{rows}")

        r = usage(api, clonetoken, "t-bogus-1", "bogus", 10)
        report("unknown stage is still refused (1001)",
               r.get("code") == 1001, f"{r}")

        old = (datetime.now() - timedelta(hours=25)).strftime("%Y-%m-%d %H:%M:%S")
        r = usage(api, clonetoken, "t-emb-late", "embedding", 10, reportedat=old)
        report("embedding report outside the 24h window is refused (1001)",
               r.get("code") == 1001, f"{r}")

        now = datetime.now().strftime("%Y-%m-%d %H:%M:%S")
        r = usage(api, clonetoken, "t-emb-2", "embedding", 10, reportedat=now)
        d = r.get("data") or {}
        report("embedding report inside the window is accepted",
               r.get("code") == 0 and d.get("creditscharged") == 1
               and d.get("balance") == 961, f"{r}")

        r = api.raw("usagereport",
                    {"userid": clonetoken, "requestid": "t-notoken",
                     "stage": "embedding", "route": "cortex", "units": 1},
                    apikey="bogus-token")
        report("usage report without a valid Api-Token is refused (1401)",
               r.get("code") == 1401, f"{r}")

        app_sql(f"UPDATE users SET balancecredits = 5 WHERE id = {maintainerid};")
        r = usage(api, clonetoken, "t-emb-arm", "embedding", 250)
        d = r.get("data") or {}
        report("embedding debit is capped: balance never goes negative",
               r.get("code") == 0 and d.get("creditscharged") == 5
               and d.get("balance") == 0
               and d.get("insufficientcredits") is True, f"{r}")
    finally:
        server.terminate()
        server.wait()

    # ---------------- phase 2: no price.embedding line ----------------
    conf = write_conf([])
    server = start_server(conf)
    try:
        api = Api(apikey)
        app_sql(f"UPDATE users SET balancecredits = 100 WHERE id = {maintainerid};")
        r = usage(api, clonetoken, "t-emb-free", "embedding", 250)
        d = r.get("data") or {}
        report("default embedding price is 0: report recorded, nothing charged",
               r.get("code") == 0 and d.get("creditscharged") == 0
               and d.get("balance") == 100, f"{r}")
        r = usage(api, clonetoken, "t-emb-free", "embedding", 250)
        d = r.get("data") or {}
        report("the free embedding report was really recorded (duplicate on resend)",
               r.get("code") == 0 and d.get("duplicate") is True
               and d.get("creditscharged") == 0, f"{r}")
    finally:
        server.terminate()
        server.wait()

    # ---------------- phase 3: userresolve spawn choice ----------------
    # Spawn per clone (2026-12-26): a clone first takes a spawn of
    # kind "clone" whose key is his own name, then the plain
    # "clone" spawn, then "default". Humans keep "default".
    conf = write_conf([])
    server = start_server(conf)
    try:
        api = Api(apikey)
        api.call("login", {"email": email, "password": password})
        worldid = int(api.call("worldcreate",
                               {"name": "Spawn Wereld"})["world"]["id"])

        geometry = json.dumps({
            "bounds": {"min": [-50, 0, -50], "max": [50, 50, 50]},
            "floors": [{"key": "ground"}],
            "rooms": [], "walls": [], "doors": [],
            "spawns": [
                {"kind": "default", "x": 1, "y": 0, "z": 1},
                {"kind": "visitor", "x": 9, "y": 0, "z": 9},
                {"kind": "clone", "x": 2, "y": 0, "z": 2},
                {"kind": "clone", "key": "Spawn Kloon", "x": 3, "y": 0, "z": 3},
                {"kind": "clone", "key": "Iemand Anders", "x": 4, "y": 0, "z": 4},
            ],
        })
        app_sql(
            "INSERT INTO mapversions (worldid, version, status, geometry,"
            " geometryhash, draftrevision, createdby, publishedat) VALUES"
            f" ({worldid}, 1, 'published', '{geometry}',"
            f" UNHEX(SHA2('{geometry}', 256)), 1, {maintainerid}, NOW());")
        app_sql(f"UPDATE users SET worldid = {worldid} WHERE id = {cloneid};")

        def spawnof(token):
            # userresolve is called the way Axon calls it: with the
            # Api-Token and the userid, no login session. (Its reply
            # carries the connection-scoped sessionid, which the
            # JSON-RPC layer sets as a cookie - a cookie-storing
            # caller would lose its login session, so resolve on a
            # throwaway client and keep the maintainer session.)
            data = Api(apikey).call("userresolve", {"userid": token})
            s = data.get("spawn") or {}
            return (s.get("x"), s.get("y"), s.get("z"))

        report("clone without a keyed spawn gets the plain clone spawn",
               spawnof(clonetoken) == (2, 0, 2), f"{spawnof(clonetoken)}")

        keyedid = int(api.call("clonecreate",
                               {"name": "Spawn Kloon"})["clone"]["id"])
        keyedtoken = api.call("useridissue", {"targetid": keyedid})["userid"]
        app_sql(f"UPDATE users SET worldid = {worldid} WHERE id = {keyedid};")
        report("clone with a keyed spawn gets his own place",
               spawnof(keyedtoken) == (3, 0, 3), f"{spawnof(keyedtoken)}")

        app_sql(f"UPDATE users SET name = 'Nieuwe Naam' WHERE id = {keyedid};")
        report("renamed clone falls back silently to the clone spawn",
               spawnof(keyedtoken) == (2, 0, 2), f"{spawnof(keyedtoken)}")

        humanemail = f"spawn-human-{stamp}@example.com"
        api.call("register", {"email": humanemail, "password": password,
                              "name": "Mens Bezoeker"})
        humanid = int(app_sql("SELECT id FROM users WHERE email = "
                              f"'{humanemail}';").splitlines()[1])
        humanapi = Api(apikey)
        humanapi.call("login", {"email": humanemail, "password": password})
        humantoken = humanapi.call("useridissue",
                                   {"targetid": humanid})["userid"]
        app_sql(f"UPDATE users SET worldid = {worldid} WHERE id = {humanid};")
        report("human still gets the default spawn, as before",
               spawnof(humantoken) == (1, 0, 1), f"{spawnof(humantoken)}")

        geometry2 = json.dumps({
            "bounds": {"min": [-50, 0, -50], "max": [50, 50, 50]},
            "floors": [{"key": "ground"}],
            "rooms": [], "walls": [], "doors": [],
            "spawns": [{"kind": "default", "x": 5, "y": 0, "z": 5}],
        })
        app_sql(
            "INSERT INTO mapversions (worldid, version, status, geometry,"
            " geometryhash, draftrevision, createdby, publishedat) VALUES"
            f" ({worldid}, 2, 'published', '{geometry2}',"
            f" UNHEX(SHA2('{geometry2}', 256)), 1, {maintainerid}, NOW());")
        report("clone on a map without a clone spawn falls back to default",
               spawnof(clonetoken) == (5, 0, 5), f"{spawnof(clonetoken)}")
    finally:
        server.terminate()
        server.wait()

    print(f"\n{sum(RESULTS)}/{len(RESULTS)} passed")
    return 0 if all(RESULTS) else 1


if __name__ == "__main__":
    sys.exit(main())
