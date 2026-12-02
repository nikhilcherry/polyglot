"""Typed local API. The TCP listener determines the one accepted Host and Origin."""

import asyncio
import re
import secrets
from contextlib import suppress
from pathlib import Path

from aiohttp import web

from . import ac, nlrule, protocol
from .hub import HubError
from .server_rules import ACTIONS
from .server_store import StateError
from .simhub import BUTTONS

WEB = Path(__file__).resolve().parent.parent / "web"
TOOL_GET = {"/api/signals", "/api/experiment", "/api/prediction", "/api/rules", "/api/activity", "/api/ac"}
TOOL_POST = {
    "/api/learn",
    "/api/experiment/start",
    "/api/experiment/capture",
    "/api/experiment/solve",
    "/api/prediction/lock",
    "/api/rules/propose",
    "/api/rules/delete",
    "/api/send",
}
NAME = re.compile(r"[a-z][a-z0-9_]{0,47}\Z")
BODY_LIMIT = 2048
DATA = web.RequestKey("polyglot_body", dict) if hasattr(web, "RequestKey") else "polyglot_body"


def bad():
    raise StateError("bad_request", 400)


def exact(data, *keys):
    if set(data) != set(keys):
        bad()


def name(value):
    if type(value) is not str or not NAME.fullmatch(value):
        bad()
    return value


def temperature(value):
    if not protocol.is_int(value, -32768, 32767):
        bad()
    return value


def proposal(data):
    if "trigger" in data:
        exact(data, "trigger", "action")
        name(data["trigger"])
    else:
        exact(data, "range", "action")
        limits = data["range"]
        if type(limits) is not dict or set(limits) not in ({"min", "max"}, {"below"}):
            bad()
        for bound in limits.values():
            temperature(bound)
    if type(data["action"]) is not str or data["action"] not in ACTIONS:
        bad()
    return data


def prediction(exp):
    keys = ("id", "status", "solution", "lock", "locks", "attempts")
    return {k: exp[k] for k in keys} if exp else None


def make_app(pg):
    def response(status=200, **result):
        return web.json_response(
            {"ok": status == 200, "simulated": pg.hub.simulated, "source": pg.hub.SOURCE, **result},
            status=status,
        )

    @web.middleware
    async def guard(req, handler):
        try:
            sock = req.transport.get_extra_info("sockname") if req.transport else None
            if not sock or sock[0] != "127.0.0.1":
                raise StateError("forbidden", 403)
            authority = f"127.0.0.1:{sock[1]}"
            if req.headers.getall("Host", []) != [authority]:
                raise StateError("forbidden", 403)
            origins = req.headers.getall("Origin", [])
            origin = f"http://{authority}"
            if origins and origins != [origin]:
                raise StateError("forbidden", 403)
            clients = req.headers.getall("X-Polyglot-Client", [])
            tokens = req.headers.getall("X-Polyglot-Human", [])
            mcp_route = (
                req.method == "GET"
                and req.path in TOOL_GET
                or req.method == "POST"
                and req.path in TOOL_POST
            )
            if clients:
                if clients != ["mcp"] or origins or tokens or not mcp_route:
                    raise StateError("forbidden", 403)
            elif req.method == "POST" and (
                origins != [origin]
                or len(tokens) != 1
                or not tokens[0].isascii()
                or not secrets.compare_digest(tokens[0], pg.human_token)
            ):
                raise StateError("forbidden", 403)
            if req.path == "/ws" and origins != [origin]:
                raise StateError("forbidden", 403)
            if req.query and (
                req.method != "GET" or req.path != "/api/rules" or list(req.query.keys()) != ["id"]
            ):
                bad()
            if req.method == "POST":
                if (
                    len(req.headers.getall("Content-Type", [])) != 1
                    or req.content_type != "application/json"
                    or req.headers.get("Content-Encoding")
                ):
                    bad()
                try:
                    req[DATA] = protocol.loads_strict(await req.read())
                except (protocol.ProtocolError, web.HTTPRequestEntityTooLarge):
                    bad()
            if req.method not in {"GET", "POST"}:
                bad()
            if pg.store.failed:
                raise StateError("store_error", 503)
            return await handler(req)
        except StateError as err:
            return response(err.status, error=err.reason)
        except HubError as err:
            status = (
                503
                if err.code in {"timeout", "disconnected", "unavailable", "store_error", "unknown_result"}
                else 409
            )
            return response(status, error=err.code)
        except web.HTTPException as err:
            return response(err.status if err.status in {403, 404} else 400, error="bad_request")

    app = web.Application(middlewares=[guard], client_max_size=BODY_LIMIT)

    async def prepare(req, resp):
        resp.headers["X-Polyglot-Source"] = pg.hub.SOURCE
        resp.headers["Cache-Control"] = "no-store"
        resp.headers["X-Content-Type-Options"] = "nosniff"
        resp.headers["Referrer-Policy"] = "no-referrer"
        resp.headers["X-Frame-Options"] = "DENY"
        resp.headers["Content-Security-Policy"] = (
            "default-src 'none'; script-src 'self'; style-src 'self'; "
            "img-src 'self' data:; font-src 'self'; connect-src 'self' ws://127.0.0.1:"
            + str(req.transport.get_extra_info("sockname")[1] if req.transport else 0)
            + "; frame-ancestors 'none'; base-uri 'none'; form-action 'none'"
        )

    app.on_response_prepare.append(prepare)

    async def page(req):
        content = (WEB / "index.html").read_text(encoding="utf8")
        return web.Response(
            text=content.replace("__HUMAN_TOKEN__", pg.human_token), content_type="text/html"
        )

    async def asset(req):
        path = WEB / req.path[1:]
        if not path.is_file():
            raise web.HTTPNotFound()
        return web.Response(
            body=path.read_bytes(), content_type="text/javascript" if path.suffix == ".js" else "text/css"
        )

    async def history(req):
        experiment_id = req.match_info.get("experiment_id")
        if experiment_id is None:
            return response(experiments=pg.store.history())
        if not protocol.HEX32.fullmatch(experiment_id):
            bad()
        exp = pg.store.history(experiment_id)
        if exp is None:
            raise StateError("experiment_not_found", 404)
        return response(experiment=pg.experiments.public(exp))

    async def get(req):
        path = req.path
        if path == "/api/ac":
            return response(ac=ac.public(await pg.hub.request("ac_status")))
        if path == "/api/state":
            return web.json_response(pg.snapshot())
        if path == "/api/prediction":
            return response(prediction=prediction(pg.experiments.exp))
        if path == "/api/rules":
            s = pg.rule_snapshot()
            id_ = req.query.get("id")
            if id_ is not None and not (protocol.HEX32.fullmatch(id_) or re.fullmatch(r"[1-9][0-9]?", id_)):
                bad()
            return response(
                drafts=[
                    d for d in s["drafts"] if id_ is None or d["id"] == id_ or str(d.get("rule_id")) == id_
                ],
                rules=[r for r in s["rules"] if id_ is None or str(r["id"]) == id_ or r["draft_id"] == id_],
                drift=s["drift"],
            )
        if path == "/api/signals":
            return response(signals=pg.public_signals())
        if path == "/api/experiment":
            return response(experiment=pg.experiments.public())
        if path == "/api/activity":
            return response(activity=pg.store.state["activity"])
        raise web.HTTPNotFound()

    async def mutate(req):
        data, path = req[DATA], req.path
        e, r = pg.experiments, pg.rules
        click = None
        if path == "/api/prediction/check" and e.exp and e.exp["lock"]:
            click = (e.exp["id"], e.exp["lock"]["lock_hash"], e.exp["seq"])
        async with pg.mutation:
            if path == "/api/sim/press":
                if not pg.hub.simulated:
                    raise StateError("simulator_only", 403)
                if "button" in data:
                    exact(data, "button")
                    if name(data["button"]) not in BUTTONS:
                        bad()
                    await pg.hub.press(data["button"])
                else:
                    exact(data, "temperature")
                    if not protocol.is_int(data["temperature"], 16, 30):
                        bad()
                    await pg.hub.press_temperature(data["temperature"])
                await pg.ordered("list")
                return response()
            if path == "/api/learn":
                exact(data, "name")
                return response(learning=await pg.learn(name(data["name"])))
            if path == "/api/experiment/start":
                exact(data)
                return response(experiment=await e.start())
            if path == "/api/experiment/capture":
                exact(data, "temperature")
                return response(request=await e.request(temperature(data["temperature"])))
            if path == "/api/experiment/confirm":
                exact(data, "request_id", "temperature", "seq")
                if (
                    type(data["request_id"]) is not str
                    or not protocol.HEX32.fullmatch(data["request_id"])
                    or not protocol.is_int(data["seq"], 1)
                ):
                    bad()
                return response(
                    request=await e.confirm(
                        data["request_id"], data["seq"], temperature(data["temperature"])
                    )
                )
            if path == "/api/experiment/solve":
                exact(data, "temperature")
                return response(solution=await e.solve(temperature(data["temperature"])))
            if path == "/api/prediction/lock":
                exact(data, "temperature")
                return response(lock=await e.lock(temperature(data["temperature"])))
            if path == "/api/prediction/check":
                exact(data)
                return response(attempt=await e.arm(click))
            if path == "/api/experiment/stop":
                exact(data)
                return response(experiment=await e.stop())
            if path in {"/api/rules/propose", "/api/parse"}:
                source = "MCP" if "X-Polyglot-Client" in req.headers else "Human page"
                if path == "/api/parse":
                    exact(data, "text")
                    text = data["text"]
                    if type(text) is not str or not 1 <= len(text) <= 300:
                        bad()
                    try:
                        data = nlrule.parse(text, list(pg.store.state["signals"]))
                    except ValueError:
                        raise StateError("unsupported_sentence", 400) from None
                    source = "Offline parser, no AI"
                return response(draft=await r.propose(proposal(data), source))
            if path.startswith("/api/drafts/"):
                exact(data)
                id_ = req.match_info["id"]
                if not protocol.HEX32.fullmatch(id_):
                    bad()
                return response(draft=await r.approve(id_) if path.endswith("/approve") else r.reject(id_))
            if path == "/api/rules/delete":
                exact(data, "id")
                id_ = data["id"]
                if type(id_) is str and re.fullmatch("[1-9][0-9]?", id_):
                    id_ = int(id_)
                if not protocol.is_int(id_, 1, 32):
                    bad()
                return response(rule=await r.delete(id_))
            if path == "/api/reset":
                exact(data)
                return response(reset=await r.reset())
            if path == "/api/send":
                exact(data, "name")
                act = name(data["name"])
                if act not in ACTIONS:
                    bad()
                reply = await pg.hub.request("action_run", action=ACTIONS[act])
                return response(request_id=reply["request_id"])
        raise web.HTTPNotFound()

    shutting_down = False

    async def notify_shutdown(app):
        nonlocal shutting_down
        shutting_down = True
        for change in pg.listeners:
            change.set()

    app.on_shutdown.append(notify_shutdown)

    async def ws(req):
        socket = web.WebSocketResponse(heartbeat=30, max_msg_size=1024)
        await socket.prepare(req)
        change = asyncio.Event()
        pg.listeners.add(change)

        async def stream():
            while not shutting_down:
                change.clear()
                await asyncio.wait_for(socket.send_json(pg.snapshot()), 5)
                await change.wait()

        sender = asyncio.create_task(stream())
        receiver = asyncio.create_task(socket.receive())
        try:
            await asyncio.wait((sender, receiver), return_when=asyncio.FIRST_COMPLETED)
        finally:
            pg.listeners.discard(change)
            for task in [sender, receiver]:
                task.cancel()
                with suppress(asyncio.CancelledError, ConnectionError, RuntimeError, TimeoutError):
                    await task
            await socket.close()
        return socket

    async def lifecycle(app):
        await pg.start()
        try:
            yield
        finally:
            await pg.close()

    app.cleanup_ctx.append(lifecycle)
    app.router.add_get("/", page)
    app.router.add_get("/api/history", history)
    app.router.add_get("/api/history/{experiment_id}", history)
    for path in ["/app.js", "/style.css", "/styles.css"]:
        app.router.add_get(path, asset)
    for path in sorted(TOOL_GET | {"/api/state"}):
        app.router.add_get(path, get)
    for path in sorted(
        TOOL_POST
        | {
            "/api/experiment/confirm",
            "/api/experiment/stop",
            "/api/prediction/check",
            "/api/drafts/{id}/approve",
            "/api/drafts/{id}/reject",
            "/api/reset",
            "/api/parse",
            "/api/sim/press",
        }
    ):
        app.router.add_post(path, mutate)
    app.router.add_get("/ws", ws)
    return app
