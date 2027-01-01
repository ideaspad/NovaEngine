"""Own one explicitly marked Android Chrome tab and optionally a temporary context.

The main page opens the rival during a trusted touch, then closes it on receipt.
No browser shutdown, script injection, broad input, or clearing any site data.
"""

from __future__ import annotations

import math
import re
import secrets
import time
from contextlib import contextmanager
from http.client import HTTPConnection, HTTPException
from urllib.parse import urlsplit

from shipment import cdp, check, sha, vm

LANDING = b'<!doctype html><meta charset="utf-8"><link rel="icon" href="data:,"><title>Nova test</title>Nova browser test'


def foreground(adb, launcher):
    raw = adb("shell", "dumpsys activity activities | grep 'mResumedActivity' | sed -n '1p'")
    if launcher + "/" in raw:
        return "launcher"
    if "com.android.chrome/" not in raw:
        return "other"
    if "firstrun" in raw.lower() or "first_run" in raw.lower():
        return "chrome-setup"
    return "chrome"


def marked(port, landing, closing=None):
    # Only return a target whose complete URL equals our one-use landing URL.
    # Do not create a log or a subscription for any other page.
    conn = HTTPConnection("127.0.0.1", port, timeout=3)
    try:
        conn.request("GET", "/json/list")
        ans = conn.getresponse()
        check(ans.status == 200, "Chrome target response")
        pages = vm.document(ans.read())
        if landing is None:
            # Existing IDs are used only to refuse a reused tab. Never log them.
            return {item.get("id") for item in pages}
        if closing is not None:
            check(
                all(item.get("id") != closing or item.get("url") == landing for item in pages),
                "the target redirected during teardown",
            )
        own = [a.get("id") for a in pages if a.get("type") == "page" and a.get("url") == landing]
        check(
            len(own) <= 1 and (not own or re.fullmatch(r"[a-zA-Z0-9_-]{1,128}", own[0])),
            "ambiguous test landing",
        )
        return own[0] if own else None
    finally:
        conn.close()


def close_marked(port, landing, target):
    check(marked(port, landing) == target, "test landing changed")
    conn = HTTPConnection("127.0.0.1", port, timeout=5)
    try:
        conn.request("GET", "/json/close/" + target)
        ans = conn.getresponse()
        check(ans.status == 200, "test landing close failed")
        ans.read()
    finally:
        conn.close()
    for _ in range(30):
        if marked(port, landing, target) is None:
            return
        time.sleep(0.12)
    raise RuntimeError("test landing still present")


def home(adb, launcher):
    if foreground(adb, launcher) in ("chrome", "chrome-setup"):
        adb("shell", "am start -W -a android.intent.action.MAIN -c android.intent.category.HOME 2>&1")
    check(foreground(adb, launcher) == "launcher", "launcher not restored")


@contextmanager
def wake(run, adb, out, launcher):
    file = out / "warmup.jsonl"

    def record(step, **kw):
        with file.open("a", encoding="utf8") as f:
            f.write(vm.canonical(dict(step=step, timeNs=time.time_ns(), **kw)) + "\n")

    check(foreground(adb, launcher) == "launcher", "expected original home screen")
    check(
        "showing=false" in adb("shell", "dumpsys window policy | grep 'showing=' | sed -n '1p'"),
        "locked phone",
    )
    check("Awake" in adb("shell", "dumpsys power | grep 'mWakefulness=' | sed -n '1p'"), "screen asleep")
    path = "/control/" + secrets.token_hex(16) + "/open"
    prior = marked(run.forward, None) if adb("shell", "pidof com.android.chrome || true") else set()
    landing = run.origin + path
    hits = 0

    def prepare():
        nonlocal hits
        hits += 1
        record("landingServed", sha=sha(LANDING))
        return 200, LANDING, "text/html; charset=utf-8"

    run.landing = path, prepare
    run.active = True
    run.warm_url = landing
    record("newLanding", url=sha(landing.encode()), original="launcher")
    try:
        adb(
            "shell",
            "am",
            "start",
            "-W",
            "-a",
            "android.intent.action.VIEW",
            "-d",
            landing,
            "--ez",
            "create_new_tab",
            "true",
            "-p",
            "com.android.chrome",
        )
        for _ in range(60):
            state = foreground(adb, launcher)
            if state == "chrome-setup":
                record("needsSetup")
                raise RuntimeError("Chrome first run requires user interaction")
            if state == "chrome":
                try:
                    candidate = marked(run.forward, landing)
                    if candidate:
                        check(candidate not in prior, "existing tab reused, refusing control")
                        run.warm_target = candidate
                except (OSError, HTTPException):
                    pass
                if run.warm_target and hits:
                    break
            time.sleep(0.25)
        record("observed", foreground=foreground(adb, launcher), served=hits, owned=bool(run.warm_target))
        check(run.warm_target and hits == 1, "Chrome did not load a single exclusive test page")
        prior.clear()
        record("owned", main=sha(run.warm_target.encode()))
        yield
    finally:
        try:
            if run.warm_target and not run.warm_closed:
                live = run.url if run.warm_in_use else landing
                if run.warm_in_use and marked(run.forward, landing) == run.warm_target:
                    live = landing
                close_marked(run.forward, live, run.warm_target)
                run.warm_closed = True
            record("returned", closed=run.warm_closed)
        finally:
            home(adb, launcher)
            record("launcherRestored")


def local_version(port, version):
    con = HTTPConnection("127.0.0.1", port, timeout=6)
    try:
        con.request("GET", "/json/version")
        resp = con.getresponse()
        check(resp.status == 200, "local Chrome version")
        info = vm.document(resp.read(65536))
    finally:
        con.close()
    check(
        info.get("Browser") == "Chrome/" + version
        and info.get("Android-Package", "com.android.chrome") == "com.android.chrome",
        "wrong Chrome provider",
    )
    endpoint = urlsplit(info["webSocketDebuggerUrl"])
    check(
        endpoint.scheme == "ws"
        and endpoint.netloc in ("127.0.0.1:" + str(port), "localhost:" + str(port))
        and not endpoint.query
        and not endpoint.fragment
        and re.fullmatch(r"/devtools/browser(?:/[a-zA-Z0-9_-]+)?", endpoint.path),
        "local browser endpoint",
    )
    return "ws://127.0.0.1:" + str(port) + endpoint.path


def missing(e):
    s = str(e).lower()
    if not s.startswith("cdp command target.create") or " failed:" not in s:
        return False
    return any(
        m in s
        for m in (
            "failed to create browser context.",
            "not supported",
            "unsupported",
            "not implemented",
            "-32601",
        )
    )


def marker():
    return "about:blank#nova-" + secrets.token_hex(16)


def valid_id(s):
    return type(s) == str and re.fullmatch(r"[a-zA-Z0-9_-]{1,128}", s)


def belongs(browser, target, context, urls):
    info = browser.send_command("Target.getTargetInfo", {"targetId": target})["targetInfo"]
    check(
        info.get("targetId") == target
        and info.get("type") == "page"
        and (not context or info.get("browserContextId") == context),
        "wrong page or profile",
    )
    check(info.get("url") in urls, "target navigated away")
    return info["url"]


def wait_for_close(browser, target):
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline:
        try:
            browser.send_command("Target.getTargetInfo", {"targetId": target})
        except cdp.CdpCaptureError as exc:
            if (
                "no target with given id" in str(exc).lower()
                or "no such target" in str(exc).lower()
                or "target not found" in str(exc).lower()
            ):
                return
            raise
        time.sleep(0.08)
    raise TimeoutError("target still present")


def no_previous_storage(page, origin):
    data = page.send_command("Storage.getUsageAndQuota", {"origin": origin})
    check(
        type(data.get("usage")) in (int, float)
        and data["usage"] == 0
        and type(data.get("quota")) in (int, float)
        and data["quota"] > 0
        and all(type(x.get("usage")) in (int, float) and x["usage"] == 0 for x in data["usageBreakdown"]),
        "origin occupied or quota unavailable",
    )
    return data["quota"]


class Tab:
    def __init__(self, run, browser, page, target, landing, context):
        self.run, self.browser, self.page, self.target, self.landing, self.context = (
            run,
            browser,
            page,
            target,
            landing,
            context,
        )
        self.main = sha(target.encode())

    def own(self, url):
        if not self.run.warm_in_use:
            belongs(self.browser, self.target, self.context, (url,))
        frame = self.page.send_command("Page.getFrameTree")["frameTree"]["frame"]
        check(frame["url"] + frame.get("urlFragment", "") == url, "frame outside test target")

    def prepare(self):
        self.own(self.landing)
        self.page.send_command("Page.enable")
        quota = no_previous_storage(self.page, self.run.origin)
        self.run.log("empty", origin=self.run.origin, usage=0, quota=quota)

    def navigate(self):
        self.own(self.landing)
        result = self.page.send_command("Page.navigate", {"url": self.run.url})
        check(result.get("frameId") and not result.get("errorText"), "blocked navigation")

    def press(self):
        run = self.run
        check(run.ready and run.phase == 6 and not run.input, "unexpected activation")
        self.own(run.url)
        call = self.page.send_command
        doc = call("DOM.getDocument", {"depth": 0})["root"]
        node = call("DOM.querySelector", {"nodeId": doc["nodeId"], "selector": "button#open-rival:enabled"})[
            "nodeId"
        ]
        check(type(node) == int and node > 0, "button absent or disabled")
        border = call("DOM.getBoxModel", {"nodeId": node})["model"]["border"]
        sight = call("Page.getLayoutMetrics")["cssVisualViewport"]
        check(len(border) == 8 and all(math.isfinite(i) for i in border), "button box")
        x = (border[0] + border[4]) / 2
        y = (border[1] + border[5]) / 2
        check(
            0 < x < sight["clientWidth"] and 0 < y < sight["clientHeight"], "button outside visible viewport"
        )
        self.own(run.url)
        run.input = True
        run.log(
            "touch",
            main=self.main,
            mode="browser-automation",
            human=False,
            point=[x, y],
            size=[sight["clientWidth"], sight["clientHeight"]],
            count=1,
        )
        call("Input.dispatchTouchEvent", {"type": "touchStart", "touchPoints": [{"x": x, "y": y}]})
        call("Input.dispatchTouchEvent", {"type": "touchEnd", "touchPoints": []})

    def confirm(self):
        self.own(self.run.url)
        windows = [r["params"] for r in self.page.raw_messages if r.get("method") == "Page.windowOpen"]
        check(
            len(windows) == 1
            and windows[0].get("userGesture") is True
            and windows[0]["url"] == self.run.url + ".rival",
            "expected exactly one confirmed application popup request",
        )
        self.run.log(
            "popup", main=self.main, userGesture=True, urlSha256=sha(windows[0]["url"].encode()), count=1
        )


def make(browser, landing, ordinary, log, warm):
    # Only an explicit unsupported response can select the already marked
    # ordinary tab. A timeout is ambiguous and must never trigger a retry.
    context = None
    try:
        reply = browser.send_command("Target.createBrowserContext", {"disposeOnDetach": True})
        context = reply.get("browserContextId")
        check(valid_id(context), "invalid temporary profile")
    except cdp.CdpCaptureError as exc:
        if not ordinary or not missing(exc):
            raise
        log("unsupported", method="Target.createBrowserContext")
        return warm, None
    try:
        params = {"url": landing}
        if context:
            params.update(browserContextId=context)
        try:
            reply = browser.send_command("Target.createTarget", params)
        except cdp.CdpCaptureError as exc:
            if not context or not ordinary or not missing(exc):
                raise
            browser.send_command("Target.disposeBrowserContext", {"browserContextId": context})
            context = None
            log("unsupported", method="Target.createTarget")
            return warm, None
        target = reply.get("targetId")
        check(valid_id(target), "unconfirmed target")
        return target, context
    except BaseException:
        if context:
            browser.send_command("Target.disposeBrowserContext", {"browserContextId": context})
        raise


@contextmanager
def new_page(run, version, ordinary):
    port = run.forward
    endpoint = local_version(port, version)
    with cdp.CdpSessionClient(endpoint) as browser:
        meta = browser.send_command("Browser.getVersion")
        check(
            meta.get("product") == "Chrome/" + version
            and "Android" in meta["userAgent"]
            and "Headless" not in meta["userAgent"],
            "browser product",
        )
        landing = marker()
        target, context = make(browser, landing, ordinary, run.log, run.warm_target)
        if not context and target == run.warm_target:
            run.warm_in_use = True
            landing = run.warm_url
        key = sha(target.encode())
        try:
            run.log(
                "allocated",
                main=key,
                landing=sha(landing.encode()),
                profile="temporary" if context else "new-page",
            )
            for _ in range(60):
                current = (
                    landing
                    if run.warm_in_use
                    else belongs(browser, target, context, ("", "about:blank", landing))
                )
                if current == landing:
                    break
                time.sleep(0.1)
            check(current == landing, "blank marker missing")
            with cdp.CdpSessionClient(f"ws://127.0.0.1:{port}/devtools/page/{target}") as page:
                tab = Tab(run, browser, page, target, landing, context)
                tab.prepare()
                yield tab
        finally:
            if context:
                browser.send_command("Target.disposeBrowserContext", {"browserContextId": context})
            elif run.warm_in_use:
                live = landing if marked(run.forward, landing) == target else run.url
                close_marked(run.forward, live, target)
                run.warm_closed = True
            if context:
                wait_for_close(browser, target)
            run.log("retired", main=key, contextDisposed=bool(context), mayRetainVisit=not bool(context))
