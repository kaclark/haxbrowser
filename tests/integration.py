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

    def do_GET(self):
        self.send_response(200)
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


def exercise():
    assert rpc("tools/list")["error"]["code"] == -32002
    assert rpc("initialize", {"protocolVersion": "2025-11-25", "capabilities": {},
        "clientInfo": {"name": "test", "version": "1"}})["result"]["capabilities"] == {"tools": {}}
    rpc("notifications/initialized", notify=True)
    assert rpc("ping")["result"] == {}
    tools = {t["name"] for t in rpc("tools/list")["result"]["tools"]}
    assert "snapshot" in tools and "evaluate" not in tools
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
    tool("wait", text="Haxbrowser")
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
        os.environ.update(GDK_BACKEND="x11", WEBKIT_DISABLE_DMABUF_RENDERER="1", G_DEBUG="fatal-criticals")
        sock = Path(tmp, "RUNTIME_DIR/haxbrowser/test.sock")
        url = f"http://127.0.0.1:{http.server_port}"
        threading.Thread(target=http.serve_forever, daemon=True).start()
        rpc_id = 0
        browser = None
        log = tempfile.TemporaryFile(mode="w+t")
        bridge = sp.Popen(["./haxmcp", *PROFILE_ARGS], stdin=sp.PIPE, stdout=sp.PIPE, text=True)
        try:
            exercise()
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
