"""Exercise a real WebKit process, socket, CLI and MCP bridge on a private X display."""
import base64
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess as sp
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

ROOT = Path(__file__).resolve().parents[1]
PROFILE = "test"
PROFILE_ARGS = ["--profile", PROFILE]
os.chdir(ROOT)


class Fixture(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    ad_requested = False

    def do_GET(self):
        self.send_response(200)
        if self.path == "/links.txt":
            self.send_header("Content-Type", "text/plain; charset=utf-8")
            self.end_headers()
            self.wfile.write(b"Plain text: https://example.org/manual.")
            return
        if self.path == "/links":
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.end_headers()
            self.wfile.write(f"""<!doctype html><title>Links</title>
            <p id="urls">See (http://127.0.0.1:{self.server.server_port}/docs_(v1)?a=1&amp;b=2),
                www.example.org and https://example.net/#top.</p>
            <div id="skip"><a href="/next">https://example.org</a>
            <code>https://example.org</code><pre>https://example.org</pre>
            <div contenteditable><b>https://example.org</b></div>
            <textarea>https://example.org</textarea><button>https://example.org</button>
            javascript:alert(1) https://example.org@other.invalid</div>
            <p id="dynamic">Waiting</p>
            <script>setTimeout(() => {{
              document.querySelector('#dynamic').firstChild.data = 'https://example.com/dynamic';
              document.body.insertAdjacentHTML('beforeend','<p id="added">www.example.net</p>');
            }}, 200)</script>""".encode())
            return
        if self.path == "/attachment":
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Content-Disposition", 'attachment; filename="report.txt"')
            self.end_headers()
            self.wfile.write(b"private fixture")
            return
        if self.path == "/ad":
            Fixture.ad_requested = True
        self.send_header("Content-Type", "text/html; charset=utf-8")
        if self.path == "/login":
            self.send_header("Set-Cookie", "signedin=yes; Path=/; Max-Age=3600; HttpOnly")
        self.end_headers()
        user = "Signed in" if "signedin=yes" in self.headers.get("Cookie", "") else "Guest"
        page = """<!doctype html><title>Test</title>
        <h1>USER</h1><label>Message <input id="msg"></label>
        <input type="password" value="sensitive-test">
        <select><option>Red</option><option>Blue</option></select>
        <button id="save" onclick="save()">Save</button>
        <a href="/next">Next</a><a target="_blank" href="/other">Popup</a>
        <div style="position:absolute;top:250px;left:50px;width:140px;height:60px"
             onmousemove="this.textContent='Hovered'" onclick="this.id='clicked'"></div>
        <output></output><div style="height:2000px"></div>
        <script>
        const msg = document.querySelector('#msg');
        function save() {
          document.querySelector('output').textContent = msg.value + document.querySelector('select').value;
        }
        msg.onkeydown = e => {if(e.key === 'Enter') save()};
        setTimeout(()=>document.body.insertAdjacentHTML('beforeend','<p>Ready</p>'),150);
        </script>""".replace("USER", user)
        if self.path == "/blocked":
            page += f'<img src="http://localhost:{self.server.server_port}/ad">'
        self.wfile.write(page.encode())


def cli(method, ok=True, **params):
    result = sp.run(["./haxctl", *PROFILE_ARGS, method, json.dumps(params)],
                    capture_output=True, text=True, timeout=30)
    assert result.returncode == (0 if ok else 1), (method, result.stdout[:400], result.stderr)
    assert not result.stderr, result.stderr
    return json.loads(result.stdout)


def rpc(method, params=None, notify=False):
    global rpc_id
    rpc_id += 1
    msg = dict(jsonrpc="2.0", method=method, params=params or {})
    if not notify:
        msg["id"] = str(rpc_id)
    bridge.stdin.write(json.dumps(msg) + "\n")
    bridge.stdin.flush()
    if not notify:
        response = json.loads(bridge.stdout.readline())
        assert response["id"] == str(rpc_id), response
        return response


def tool(name, **params):
    result = rpc("tools/call", {"name": name, "arguments": params})["result"]
    assert not result["isError"], result
    item = result["content"][0]
    return json.loads(item["text"]) if item["type"] == "text" else item


def keys(*args):
    sp.run(["xdotool", "key", "--delay", "55", *args], check=True)
    time.sleep(.15)


def start(*args):
    global browser
    browser = sp.Popen(["./haxbrowser", *PROFILE_ARGS, *args], stderr=log)
    for _ in range(150):
        assert browser.poll() is None, "Browser failed to start"
        windows = sp.run(["xdotool", "search", "--onlyvisible", "--pid", str(browser.pid)],
                         capture_output=True, text=True).stdout.splitlines()
        if windows and sock.exists():
            sp.run(["xdotool", "windowfocus", windows[-1]], check=True)
            return
        time.sleep(.1)
    raise TimeoutError("No browser window")


def stop():
    keys("Escape", "colon", "q", "Return")
    assert browser.wait(timeout=5) == 0
    assert not sock.exists()


def ex(line, *extra):
    keys("Escape", "colon")
    sp.run(["xdotool", "type", "--delay", "6", "--", line], check=True)
    keys(*extra, "Return")


def active():
    return next(t for t in tool("tabs")["tabs"] if t["active"])


class WebApp(Fixture):
    fetching = threading.Event()
    proceed = threading.Event()

    def do_GET(self):
        self.send_response(200)
        kind = "text/html"
        if self.path == "/assets/app.webmanifest":
            kind = "application/manifest+json"
            body = json.dumps({"id": "notes#ignored", "name": "Notes <test> & co\nExec=untrusted",
                               "start_url": "../notes/start?app=1", "scope": "../notes/",
                               "display": "standalone", "icons": [{"src":"icon.png", "sizes":"256x256"}]})
        elif self.path == "/notes-extra":
            body = '<link rel="manifest" href="/extra.webmanifest"><p>More notes</p>'
        elif self.path == "/extra.webmanifest":
            kind = "application/manifest+json"
            body = json.dumps({"id": "/extra", "name": "Notes Plus", "start_url": "/notes-extra"})
        elif self.path == "/assets/icon.png":
            kind = "image/png"
            body = base64.b64decode("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUBAScY42YAAAAASUVORK5CYII=")
        elif self.path == "/pending":
            body = '<link rel="manifest" href="/slow"><p>Pending</p>'
        elif self.path == "/slow":
            kind = "application/manifest+json"
            WebApp.fetching.set()
            WebApp.proceed.wait(timeout=5)
            body = '{"name":"Cancelled"}'
        elif self.path == "/invalid":
            kind = "application/manifest+json"
            body = '{"name":"Bad","start_url":"https://example.com/app"}'
        elif self.path == "/bad":
            body = '<link rel="manifest" href="/invalid"><p>Bad app</p>'
        elif self.path == "/notes/sw.js":
            kind = "application/javascript"
            body = """
            self.addEventListener('install', event => event.waitUntil(
              caches.open('v1').then(cache => cache.add('/notes/start?app=1'))));
            self.addEventListener('fetch', event => {
              if (event.request.mode === 'navigate')
                event.respondWith(caches.match(event.request));
            });"""
        elif self.path == "/notes/setup":
            body = """<link rel="manifest" href="../assets/app.webmanifest">
            <p>Loading</p><script>
            navigator.serviceWorker.register('sw.js').then(() => navigator.serviceWorker.ready)
              .then(() => document.querySelector('p').textContent = 'Worker ready')
              .catch(err => document.querySelector('p').textContent = err.message);
            </script>"""
        else:
            user = "Signed in" if "signedin=yes" in self.headers.get("Cookie", "") else "Guest"
            body = f"<title>Notes</title><p>Cached page · {user}</p>"
        self.send_header("Content-Type", kind + ("; charset=utf-8" if isinstance(body, str) else ""))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body.encode() if isinstance(body, str) else body)


def autolinks():
    start("--allow-eval", url + "/links")
    tool("wait", selector="#added a")
    dest = url + "/docs_(v1)?a=1&b=2"
    links = [c for c in tool("snapshot")["controls"] if c.get("href")]
    assert [a["href"] for a in links] == [
        dest, "https://www.example.org/", "https://example.net/#top", url + "/next",
        "https://example.com/dynamic", "https://www.example.net/"], links
    assert cli("evaluate", expression="""(() => {
        const a = document.querySelector('#urls a');
        const style = getComputedStyle(a);
        return style.textDecorationLine.includes('underline') &&
            style.color !== getComputedStyle(a.parentNode).color &&
            a.nextSibling.data.startsWith('),') && !document.querySelector('#skip .hax-autolink');
    })()""")["value"]
    tool("click", ref=links[0]["ref"])
    tool("wait", url=dest, text="Ready")
    tool("navigate", url=url + "/links.txt")
    tool("wait", selector="a.hax-autolink")
    assert tool("snapshot")["controls"][0]["href"] == "https://example.org/manual"
    ex("set content.autolinks false")
    tool("navigate", url=url + "/links")
    tool("wait", selector="#added")
    assert not cli("evaluate", expression="!!document.querySelector('.hax-autolink')")["value"]
    ex("set content.autolinks true")
    stop()
    print("PASS: clickable URLs, punctuation, dynamic text, excluded controls and opt-out")


def web_apps():
    with ThreadingHTTPServer(("127.0.0.1", 0), WebApp) as server:
        base = f"http://127.0.0.1:{server.server_port}"
        threading.Thread(target=server.serve_forever, daemon=True).start()
        start("--allow-eval", url + "/login")
        tool("wait", text="Ready")
        assert "manifest" in cli("pwa_install", False)["error"]
        tool("navigate", url=base + "/bad")
        tool("wait", text="Bad app")
        assert "this site" in cli("pwa_install", False)["error"]
        assert not tool("pwa_list")["apps"]
        tool("navigate", url=base + "/pending")
        tool("wait", text="Pending")
        pending = sp.Popen(["./haxctl", *PROFILE_ARGS, "pwa_install"], stdout=sp.PIPE)
        assert WebApp.fetching.wait(timeout=3)
        keys("F8")
        WebApp.proceed.set()
        assert "paused" in json.loads(pending.communicate(timeout=3)[0])["error"]
        keys("F8")
        assert not tool("pwa_list")["apps"]
        tool("navigate", url=base + "/notes/setup")
        tool("wait", text="Worker ready", timeout=10000)
        assert active()["manifest"]
        info = tool("pwa_info")
        assert info["manifest_id"] == base + "/notes" and not info["installed"], info
        assert info["scope"] == base + "/notes/" and info["display"] == "standalone"
        app_id = info["app_id"]
        installed = tool("pwa_install", tab=active()["id"])
        assert installed["installed"] and installed["app_id"] == app_id
        assert installed["keyword"] == "notes"
        assert tool("pwa_install") == installed
        assert tool("pwa_info") == installed
        assert tool("pwa_list")["apps"] == [installed]
        assert "error" in cli("pwa_uninstall", False, app_id="../lock")
        launcher = Path(tmp, "DATA_HOME/applications", f"haxbrowser-{app_id}.desktop")
        fields = launcher.read_text().splitlines()
        assert [s for s in fields if s.startswith("Exec=")] == [
            f'Exec="{ROOT}/haxbrowser" --profile test --app {app_id}']
        icon = Path(tmp, "DATA_HOME/haxbrowser/test/webapps", app_id + ".png")
        assert "Icon=" + str(icon) in fields, fields
        assert icon.read_bytes().startswith(b"\x89PNG")
        if shutil.which("desktop-file-validate"):
            sp.run(["desktop-file-validate", launcher], check=True)
        launch = ["./haxbrowser", *PROFILE_ARGS, "--app", app_id]
        # An existing installation gains a keyword without needing a reinstall.
        record = icon.with_suffix(".json")
        legacy = json.loads(record.read_text())
        del legacy["keyword"]
        record.write_text(json.dumps(legacy))
        ex("apps")
        tool("wait", text="notes", selector="main button img.logo")
        assert app_id not in tool("read")["text"]
        assert json.loads(record.read_text())["keyword"] == "notes"
        assert "Notes <test> & co" in cli("evaluate", expression="document.querySelector('button').title")["value"]
        assert cli("evaluate", expression="""document.images[0].naturalWidth > 0 &&
            document.images[0].src.startsWith('data:image/png;base64,')""")["value"]
        tool("click", selector="button img")
        tool("wait", text="Cached page")
        assert active()["keyword"] == "notes"
        tool("close", tab=active()["id"])
        keys("d")
        saved = icon.read_bytes()
        icon.unlink()
        ex("apps")
        tool("wait", text="notes", selector="button span.logo")
        assert cli("evaluate", expression="document.querySelector('.logo').textContent")["value"] == "N"
        icon.write_bytes(saved)
        keys("d")
        tool("navigate", url=base + "/notes-extra")
        tool("wait", text="More notes")
        assert tool("pwa_install")["keyword"] == "notes-2"
        assert tool("pwa_install")["keyword"] == "notes-2"
        assert "Ambiguous" in cli("pwa_launch", False, keyword="not")["error"]
        assert "Unknown" in cli("pwa_uninstall", False, keyword="not")["error"]
        assert len(tool("pwa_list")["apps"]) == 2
        ex("apps")
        tool("wait", text="notes-2")
        assert cli("evaluate", expression="""(() => {
            const [a,b] = document.querySelectorAll('button');
            return a.offsetLeft < b.offsetLeft && a.offsetTop === b.offsetTop &&
              a.querySelector('img').offsetTop < a.querySelector('span').offsetTop;
        })()""")["value"]
        # A normal mouse click takes the separate, local page message path.
        point = cli("evaluate", expression="""(() => {
            const r = document.querySelector('button').getBoundingClientRect();
            return [r.x + r.width / 2, r.y + r.height / 2];
        })()""")["value"]
        tool("pointer", action="click", x=int(point[0]), y=int(point[1]))
        time.sleep(.3)
        tool("wait", text="Cached page")
        assert active()["keyword"] == "notes"
        tool("close", tab=active()["id"])
        keys("d")
        ex("app-remove notes-2")
        assert tool("pwa_list")["apps"] == [installed]
        ex("app-open NoTeS")
        tool("wait", text="Cached page")
        assert active()["app_id"] == app_id
        tool("close", tab=active()["id"])
        ex("app-open UNTRUSTED", "Tab")
        tool("wait", text="Cached page")
        tool("close", tab=active()["id"])
        sp.run(launch, check=True, timeout=5)
        tool("wait", text="Cached page · Signed in")
        tab = active()
        assert tab["in_scope"] and tab["app_id"] == app_id
        standalone_height = tab["height"]
        assert len({t["window"] for t in tool("tabs")["tabs"]}) == 2
        tool("navigate", url=url + "/account")
        tool("wait", text="Ready")
        assert not active()["in_scope"] and active()["height"] < standalone_height
        tool("back")
        tool("wait", text="Cached page")
        assert active()["in_scope"] and active()["height"] == standalone_height
        tool("close", tab=tab["id"])
        stop()
        server.shutdown()

    # The origin is unreachable. A new WebKit process must load from the persisted service worker.
    start("--app", "notes")
    tool("wait", text="Cached page · Signed in", timeout=10000)
    assert len(tool("tabs")["tabs"]) == 1 and active()["in_scope"]
    keys("F8")
    assert "paused" in cli("pwa_list", False)["error"]
    keys("F8")
    stop()
    start("--private", url + "/account")
    tool("wait", text="Ready")
    for name in ["pwa_list", "pwa_install", "pwa_info"]:
        assert "private" in cli(name, False)["error"]
    stop()
    start(url + "/account")
    tool("wait", text="Signed in")
    tab = tool("pwa_launch", keyword="notes")
    tool("wait", text="Cached page")
    tool("close", tab=tab["id"])
    assert not tool("pwa_uninstall", keyword="notes")["installed"]
    assert not launcher.exists() and not icon.exists() and not tool("pwa_list")["apps"]
    assert "Unknown" in cli("pwa_launch", False, app_id=app_id)["error"]
    stop()
    print("PASS: web app install, desktop launcher, shared profile, offline restart and removal")


def extended():
    config = Path(tmp, "CONFIG_HOME/haxbrowser/test")
    downloads = Path(tmp, "downloads")
    (config / "greasemonkey").mkdir(exist_ok=True)
    (config / "userscripts").mkdir(exist_ok=True)
    (config / "config.py").write_text(
        "config.load_autoconfig()\n"
        "c.downloads.location.directory = " + repr(str(downloads)) + "\n"
        "config.bind('xb', 'bookmark-add')\n"
        "c.url.searchengines = {'local': '" + url + "/search?q={}'}\n")
    (config / "greasemonkey/test.user.js").write_text(
        "// ==UserScript==\n// @match http://127.0.0.1/*\n// ==/UserScript==\n"
        "document.body.dataset.script='ready';\n")
    runner = config / "userscripts/test"
    runner.write_text('#!/bin/sh\nprintf "tab-mute\\n" > "$QUTE_FIFO"\n')
    runner.chmod(0o700)
    (config / "blocked-hosts").write_text("0.0.0.0 localhost\n")
    start("--allow-eval", url + "/account")
    tool("wait", text="Signed in")
    assert cli("evaluate", expression="document.body.dataset.script")["value"] == "ready"
    assert tool("history", text="account")["items"][0]["visits"] >= 2
    keys("x", "b")
    assert tool("bookmarks")["items"][0]["url"] == url + "/account"
    ex("quickmark-save desk")
    assert tool("quickmarks")["items"][0]["title"] == "desk"
    ex("open local hello world")
    tool("wait", url=url + "/search?q=hello%20world")
    ex("quickmark-load de", "Tab")
    tool("wait", url=url + "/account")
    ex("set zoom.default 125%")
    ex("bind zc tab-clone")
    keys("z", "c")
    tool("wait", text="Signed in")
    assert len(tool("tabs")["tabs"]) == 2
    ex("tab-pin")
    assert active()["pinned"]
    assert "pinned" in cli("close",False,tab=active()["id"])["error"]
    ex("spawn -u test")
    assert active()["muted"]
    ex("tab-move -")
    assert tool("tabs")["tabs"][0]["active"]
    ex("tab-pin")
    ex("tab-only")
    assert len(tool("tabs")["tabs"]) == 1
    keys("q", "a", "plus", "q")
    assert active()["zoom"] == 1.35, active()
    keys("at", "a")
    assert abs(active()["zoom"] - 1.45) < .01
    ex("session-save workspace")
    ex("session-list")
    tool("wait", text="workspace")
    keys("d")
    ex("session-load workspace")
    tool("wait", text="Signed in")
    assert active()["back"] and active()["muted"] and abs(active()["zoom"] - 1.45)<.01
    ex("session-delete workspace")
    keys("d")
    ex("open -w " + url + "/window")
    tool("wait", text="Signed in")
    tabs = tool("tabs")["tabs"]
    assert len({t["window"] for t in tabs}) == 2
    ex("session-save two")
    first = tabs[0]
    tool("focus", tab=first["id"])
    time.sleep(.3)
    ex("tab-take 2/1")
    assert len({t["window"] for t in tool("tabs")["tabs"]}) == 1
    tool("focus", tab=first["id"])
    tool("wait")
    for i in range(2):
        assert tool("download", url=url + "/attachment")["requested"]
        for _ in range(100):
            items = tool("downloads")["items"]
            if len(items)>i and items[0]["state"]!="running":
                break
            time.sleep(.05)
        assert items[0]["state"] == "finished", items
        path = Path(items[0]["path"])
        assert path.parent == downloads and path.read_bytes() == b"private fixture"
    assert len(list(downloads.iterdir())) == 2
    ex("download-clear")
    assert not tool("downloads")["items"]
    ex("history")
    tool("wait", text="/account")
    keys("d")
    ex("bookmark-list")
    tool("wait", text="desk")
    keys("d")
    ex("open -t " + url + "/blocked")
    tool("wait", text="Ready")
    time.sleep(.2)
    assert not Fixture.ad_requested, "blocked request reached the server"
    keys("d")
    ex("quit")
    assert browser.wait(timeout=5) == 0
    start("--session", "two")
    # Window focus can still change while the restored pages are loading.
    restored = tool("tabs")["tabs"]
    assert len({t["window"] for t in restored}) == 2
    second = next(t["id"] for t in restored if t["window"] == 2)
    tool("focus", tab=second)
    tool("wait", tab=second, text="Signed in")
    time.sleep(.2)
    ex("window-only")
    assert len(tool("tabs")["tabs"]) == 1
    tool("navigate",url=url + "/again")
    tool("wait", text="Signed in")
    assert active()["zoom"] == 1.25
    keys("z", "c")
    tool("wait")
    assert len(tool("tabs")["tabs"]) == 2
    assert tool("bookmarks")["items"] and tool("quickmarks")["items"]
    duplicate=tool("clone_tab",tab=active()["id"])
    tool("wait",tab=duplicate["id"])
    assert tool("zoom",percent=150)["zoom"]==1.5
    tool("close",tab=duplicate["id"])
    tool("undo_close")
    tool("wait")
    assert active()["zoom"]==1.5
    assert "error" in cli("cancel_download",False,transfer=999)
    ex("history-clear")
    assert tool("history")["items"] == []
    stop()
    start("--private", url + "/account")
    tool("wait", text="Guest")
    assert tool("tabs")["private"] and not tool("history")["items"]
    assert not tool("bookmarks")["items"]
    stop()
    print("PASS: library, completion, macros, filters, config.py, userscripts, downloads, private mode, windows and sessions")


def exercise():
    assert rpc("tools/list")["error"]["code"] == -32002
    assert rpc("initialize", {"protocolVersion": "2025-11-25", "capabilities": {},
        "clientInfo": {"name": "test", "version": "1"}})["result"]["capabilities"] == {"tools": {}}
    rpc("notifications/initialized", notify=True)
    assert rpc("ping")["result"] == {}
    tools = {t["name"] for t in rpc("tools/list")["result"]["tools"]}
    assert len(tools) == 35 and "snapshot" in tools and "evaluate" not in tools
    assert {"pwa_info", "pwa_install", "pwa_list", "pwa_launch", "pwa_uninstall"} <= tools
    assert rpc("tools/call", {"name":"fill"})["error"]["code"] == -32602
    assert rpc("tools/call", {"name":"tabs"})["result"]["isError"]
    start("--paused", url + "/login")
    assert sock.stat().st_mode & 0o077 == 0
    duplicate = sp.run(["./haxbrowser", *PROFILE_ARGS], capture_output=True, timeout=3)
    assert duplicate.returncode == 1
    time.sleep(.6)
    assert "paused" in cli("tabs", False)["error"]
    keys("F8")
    tool("wait", text="Ready")
    assert tool("tabs")["tabs"][0]["url"].endswith("/login")
    assert "error" in cli("evaluate", False, expression="document.title")
    assert "error" in cli("navigate", False, url="file:///etc/hosts")
    assert "error" in cli("click", False, ref="1", selector="a")
    assert "error" in cli("close", False, tab="1")
    assert "error" in cli("fill", False, selector="input[type=password]", text="test")
    assert "error" in cli("wait", False, selector=".missing", timeout=200)
    with socket.socket(socket.AF_UNIX) as slow, socket.socket(socket.AF_UNIX) as bad:
        slow.connect(str(sock))
        slow.sendall(b'{')
        bad.connect(str(sock))
        bad.sendall(b'{"method":"navigate","params":{"url":false}}\n')
        assert "error" in json.loads(bad.recv(1024))
        assert cli("tabs")["profile"] == PROFILE
    assert tool("handoff") == {"paused": True}
    assert "paused" in cli("tabs", False)["error"]
    assert "paused" in cli("screenshot", False)["error"]
    keys("F8")
    tool("navigate", url=url + "/account", tab=1)
    tool("wait", text="Signed in")
    tool("pointer", action="move", x=110, y=265)
    tool("wait", text="Hovered", timeout=1500)
    tool("pointer", action="click", x=110, y=265)
    tool("wait", selector="#clicked", timeout=1500)
    assert "error" in cli("pointer", False, action="click", x=-1, y=0)
    snapshot = tool("snapshot")
    assert "sensitive-test" not in json.dumps(snapshot)
    refs = {item["name"]: item["ref"] for item in snapshot["controls"]}
    tool("fill", ref=refs["Message"], text='Møøse "x"')
    tool("select", selector="select", value="Blue")
    tool("click", ref=refs["Save"])
    assert tool("read", selector="output")["text"] == 'Møøse "x"Blue'
    tool("fill", selector="#msg", text="keyboard")
    tool("press", key="Enter", ref=refs["Message"])
    tool("wait", text="keyboardBlue")
    assert tool("read", selector="output", offset=1, limit=2)["text"] == "ey"
    assert tool("scroll", y=500)["y"] > 0
    tool("scroll", ref=refs["Message"])
    shot = tool("screenshot")
    assert shot["mimeType"] == "image/png" and base64.b64decode(shot["data"]).startswith(b"\x89PNG")
    events = tool("events")
    assert any(e.get("status") == 200 for e in events["events"]), events
    assert not tool("events", since=events["latest"])["events"]
    tool("click", ref=refs["Next"])
    assert tool("wait", text="Ready")["tab"]["url"].endswith("/next")
    assert "Stale" in cli("click", False, ref=refs["Next"])["error"]
    tool("back")
    assert tool("wait")["tab"]["url"].endswith("/account")
    tool("forward")
    assert tool("wait")["tab"]["url"].endswith("/next")
    tool("reload")
    tool("wait", selector="p")
    tool("click", selector="a[target]")
    time.sleep(.4)
    assert len(tool("tabs")["tabs"]) == 2
    popup = tool("wait", url=url + "/other")["tab"]
    tool("close", tab=popup["id"])
    second = tool("new_tab", url=url + "/second")["id"]
    tool("wait", text="Signed in")
    tool("focus", tab=1)
    assert len(tool("close", tab=second)["tabs"]) == 1
    keys("Escape", "f", "a")
    keys("h", "i", "Return")
    tool("wait", text="hiRed", timeout=1500)
    keys("Escape", "Shift_L+f", "a")
    assert len(tool("tabs")["tabs"]) == 2
    tool("wait", text="Ready")
    keys("d")
    assert len(tool("tabs")["tabs"]) == 1
    keys("u")
    assert len(tool("tabs")["tabs"]) == 2
    tool("wait")
    pending = sp.Popen(["./haxctl", *PROFILE_ARGS, "wait", '{"text":"absent"}'], stdout=sp.PIPE)
    time.sleep(.3)
    keys("F8")
    assert "paused" in json.loads(pending.communicate(timeout=2)[0])["error"]
    assert rpc("tools/call", {"name":"read"})["result"]["isError"]
    keys("F8")
    tool("close", tab=tool("tabs")["tabs"][-1]["id"])
    keys("colon", "w", "Return")
    stop()
    start("--allow-eval", "--restore")
    tool("wait", text="Signed in")
    assert cli("evaluate", expression="document.title") == {"value":"Test"}
    assert tool("close", tab=1)["tabs"][0]["id"] == 2
    tool("wait", text="Haxbrowser", timeout=15000)
    stop()


if __name__ == "__main__":
    if "--private-display" not in sys.argv:
        for dep in ["xvfb-run", "xdotool", "dbus-run-session"]:
            if not shutil.which(dep):
                sys.exit("Install xvfb, xauth, xdotool and dbus to run the integration suite.")
        sys.exit(sp.call(["xvfb-run", "-a", "dbus-run-session", "--", sys.executable,
                          __file__, "--private-display"]))
    with tempfile.TemporaryDirectory() as tmp, ThreadingHTTPServer(("127.0.0.1", 0), Fixture) as http:
        for key in ["DATA_HOME", "CACHE_HOME", "CONFIG_HOME", "RUNTIME_DIR"]:
            os.environ["XDG_" + key] = tmp + "/" + key
            os.mkdir(tmp + "/" + key, 0o700)
        os.environ.update(GDK_BACKEND="x11", WEBKIT_DISABLE_DMABUF_RENDERER="1", GIO_USE_VFS="local", G_DEBUG="fatal-criticals")
        sock = Path(tmp, "RUNTIME_DIR/haxbrowser/test.sock")
        url = f"http://127.0.0.1:{http.server_port}"
        threading.Thread(target=http.serve_forever, daemon=True).start()
        rpc_id = 0
        browser = None
        log = tempfile.TemporaryFile(mode="w+t")
        bridge = sp.Popen(["./haxmcp", *PROFILE_ARGS], stdin=sp.PIPE, stdout=sp.PIPE, text=True)
        try:
            exercise()
            autolinks()
            web_apps()
            extended()
            print("PASS: shared login, persistence, keyboard and agent control, MCP, isolation and pause")
        finally:
            bridge.stdin.close()
            bridge.wait(timeout=5)
            if browser and browser.poll() is None:
                browser.terminate()
                browser.wait(timeout=5)
            log.seek(0)
            for line in log:
                if not line.startswith("libEGL warning"):
                    print(line, file=sys.stderr, end="")
            http.shutdown()
