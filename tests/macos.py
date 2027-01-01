# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise real WebKit views and GIO in a disposable profile on the logged-in desktop."""
import base64
from pathlib import Path
from http.server import ThreadingHTTPServer
import json
import os
import subprocess as sp
import sys
import tempfile
import threading
import time

from integration import Fixture as SharedFixture, WebApp
from passwords import Login


executable = sys.argv[1] if len(sys.argv) > 1 else "./haxbrowser"


class Fixture(SharedFixture):
    def do_GET(self):
        if self.path in ("/links", "/links.txt"):
            return super().do_GET()
        body = b"""<!doctype html><title>Fixture</title><h1>Mac test</h1>
        <input id="name" onkeydown="document.title=event.key"><button style="position:fixed;top:130px;left:20px;width:100px;height:48px" onclick="document.querySelector('h1').textContent='Hello '+document.querySelector('input').value">OK</button>
        <input type=password><a href="/next">Next</a>"""
        self.send_response(200)
        self.send_header("Content-Type", "text/html")
        self.end_headers()
        self.wfile.write(body)


def call(method, expect_error=False, **args):
    proc = sp.run(["./haxctl", *client_args, method, json.dumps(args)],
                  capture_output=True, text=True, timeout=30)
    result = json.loads(proc.stdout)
    assert ("error" in result) == expect_error, (method, result)
    return result


with tempfile.TemporaryDirectory(dir="/tmp") as root, ThreadingHTTPServer(("127.0.0.1", 0), Fixture) as http:
    os.environ.update(XDG_DATA_HOME=root, XDG_CONFIG_HOME=root+"/config",
                      XDG_RUNTIME_DIR=root, XDG_CACHE_HOME=root+"/cache")
    threading.Thread(target=http.serve_forever, daemon=True).start()
    # The two browsers keep their existing data. Both agent clients default to Quartz.
    profile = "default" if executable.endswith("-cocoa") else "quartz"
    client_args = ["--profile", profile] if profile == "default" else []
    url = f"http://127.0.0.1:{http.server_port}/"
    scripts = Path(root, "config", "haxbrowser", profile, "greasemonkey")
    scripts.mkdir(parents=True)
    (scripts / "example.js").write_text(
        "// @match http://*/*\n// @exclude http://*/next\n"
        "document.body.append('Custom script loaded');"
    )
    browser = sp.Popen([executable, "--private"])
    try:
        for _ in range(100):
            if browser.poll() is not None:
                raise RuntimeError("Browser exited")
            if os.path.exists(f"{root}/haxbrowser/{profile}.sock"):
                break
            time.sleep(.05)
        info = call("tabs")
        assert info["private"] and info["tabs"][0]["active"] is True
        rpc = [{"jsonrpc": "2.0", "id": 1, "method": "initialize",
                "params": {"protocolVersion": "2025-11-25"}},
               {"jsonrpc": "2.0", "id": 2, "method": "tools/list"},
               {"jsonrpc": "2.0", "id": 3, "method": "tools/call",
                "params": {"name": "tabs", "arguments": {}}}]
        out = sp.check_output(["./haxmcp", *client_args], text=True,
                              input="".join(json.dumps(x) + "\n" for x in rpc), timeout=15)
        init, tools, reply = [json.loads(x)["result"] for x in out.splitlines()]
        assert init["serverInfo"]["name"] == "haxbrowser"
        assert len(tools["tools"]) == 35
        assert "private" in call("pwa_install", expect_error=True)["error"]
        assert json.loads(reply["content"][0]["text"])["profile"] == profile
        call("wait", text="Haxbrowser")
        tab = call("new_tab", url=url)["id"]
        call("wait", tab=tab, selector="#name", text="Mac test")
        snapshot = call("snapshot")
        assert snapshot["total"] == 4 and "Custom script loaded" in snapshot["text"], snapshot
        call("fill", selector="#name", text="Mac")
        call("fill", selector="[type=password]", text="x", expect_error=True)
        call("press", selector="#name", key="Enter")
        for _ in range(25):
            if call("snapshot")["title"] == "Enter":
                break
            time.sleep(.05)
        assert call("snapshot")["title"] == "Enter"
        call("pointer", action="click", x=50, y=170)
        call("wait", text="Hello Mac", timeout=2000)
        call("fill", selector="#name", text="Again")
        call("click", selector="button")
        call("wait", text="Hello Again")
        assert call("read", selector="h1")["text"] == "Hello Again"
        call("click", selector="a")
        call("wait", url=url + "next")
        assert "Custom script loaded" not in call("read")["text"]
        call("back")
        call("wait", url=url)
        call("forward")
        call("wait", url=url + "next")
        call("navigate", url=url)
        call("wait", url=url)
        assert call("zoom", percent=125)["zoom"] == 1.25
        assert base64.b64decode(call("screenshot")["png"]).startswith(b"\x89PNG")
        assert call("events")["latest"] > 0
        assert not call("history")["items"]
        call("evaluate", expression="1", expect_error=True)
        assert len(call("close", tab=tab)["tabs"]) == 1
        assert call("undo_close")["url"] in ("about:blank", url)
        call("wait", text="Mac test")
        call("navigate", url=url + "links")
        call("wait", selector="#added a.hax-autolink")
        links = [c for c in call("snapshot")["controls"] if c.get("href")]
        assert [c["href"] for c in links] == [
            url + "docs_(v1)?a=1&b=2", "https://www.example.org/", "https://example.net/#top",
            url + "next", "https://example.com/dynamic", "https://www.example.net/"], links
        call("click", ref=links[0]["ref"])
        call("wait", url=url + "docs_(v1)?a=1&b=2", text="Mac test")
        call("navigate", url=url + "links.txt")
        call("wait", selector="a.hax-autolink")
        assert call("snapshot")["controls"][0]["href"] == "https://example.org/manual"
        print("PASS: static, dynamic and plain-text autolinks with excluded controls")
        assert call("handoff")["paused"]
        assert "paused" in call("tabs", expect_error=True)["error"]
        print("PASS: Mac navigation, isolated DOM, input, screenshot, private mode and handoff")
        browser.terminate()
        browser.wait(timeout=5)
        sock = Path(root, "haxbrowser", profile + ".sock")
        sock.unlink(missing_ok=True)
        browser = sp.Popen([executable, "--private", "--paused"])
        for _ in range(100):
            if sock.exists() or browser.poll() is not None:
                break
            time.sleep(.05)
        assert "paused" in call("tabs", expect_error=True)["error"]
        print("PASS: bundled browser accepts agents by default and honors --paused")
    finally:
        browser.terminate()
        browser.wait(timeout=5)
        http.shutdown()

# Use the same manifest fixture as GTK. Never install a test app in the user's Applications folder.

with tempfile.TemporaryDirectory(dir="/tmp") as root, ThreadingHTTPServer(("127.0.0.1", 0), WebApp) as http:
    profile = f"test-{os.getpid()}"
    client_args = ["--profile", profile]
    os.environ.update(XDG_DATA_HOME=root, XDG_CONFIG_HOME=root+"/config", XDG_RUNTIME_DIR=root,
                      XDG_CACHE_HOME=root+"/cache", HAX_APP_DIR=root + "/Apps")
    threading.Thread(target=http.serve_forever, daemon=True).start()
    url = f"http://127.0.0.1:{http.server_port}"
    browser = sp.Popen([executable, "--profile", profile, url + "/bad"])
    try:
        for _ in range(100):
            if os.path.exists(f"{root}/haxbrowser/{profile}.sock"):
                break
            time.sleep(.05)
        call("wait", text="Bad app")
        assert "this site" in call("pwa_install", expect_error=True)["error"]
        call("navigate", url=url + "/notes-extra")
        call("wait", text="More notes")
        assert call("tabs")["tabs"][0]["manifest"]
        assert not call("pwa_info")["installed"]
        info = call("pwa_install")
        assert info["keyword"] == "notes" and info["installed"]
        assert call("pwa_install")["app_id"] == info["app_id"]
        bundle, = Path(root, "Apps").glob("*.app")
        sp.run(["codesign", "--verify", str(bundle)], check=True)
        sp.run([str(bundle / "Contents/MacOS/hax-launch")], check=True, timeout=10)
        opened = call("wait", text="More notes")["tab"]
        assert opened["in_scope"] and opened["app_id"] == info["app_id"]
        assert len({t["window"] for t in call("tabs")["tabs"]}) == 2
        assert call("focus", tab=1)["active"]
        assert call("focus", tab=opened["id"])["active"]
        assert len(call("close", tab=opened["id"])["tabs"]) == 1
        assert call("pwa_list")["apps"][0]["keyword"] == "notes"
        assert not call("pwa_uninstall", keyword="notes")["installed"]
        assert not bundle.exists() and not call("pwa_list")["apps"]
        print("PASS: web app validation, install, update, signed Mac launcher, launch and removal")
        browser.terminate()
        browser.wait(timeout=5)
        args = [executable, "--profile", profile]
        Path(root, "haxbrowser", profile + ".sock").unlink(missing_ok=True)
        browser = sp.Popen([*args, ":set zoom.default 125", ":set aliases.pin tab-pin",
                            ":macro-record a", ":pin", ":macro-record", ":pin",
                            ":macro-run a ;; open -w", ":session-save test"])
        for _ in range(150):
            if os.path.exists(f"{root}/haxbrowser/{profile}.sock"):
                break
            time.sleep(.05)
        tabs = call("tabs")["tabs"]
        assert tabs[0]["pinned"] and tabs[1]["zoom"] == 1.25, tabs
        assert len({t["window"] for t in tabs}) == 2
        browser.terminate()
        browser.wait(timeout=5)
        Path(root, "haxbrowser", profile + ".sock").unlink(missing_ok=True)
        browser = sp.Popen([*args, "--session", "test"])
        for _ in range(150):
            if os.path.exists(f"{root}/haxbrowser/{profile}.sock"):
                break
            time.sleep(.05)
        tabs = call("tabs")["tabs"]
        assert len(tabs) == 2 and tabs[0]["pinned"] and tabs[1]["zoom"] == 1.25, tabs
        assert len({t["window"] for t in tabs}) == 2
        assert call("new_tab")["zoom"] == 1.25
        print("PASS: aliases, macros, multiple Mac windows, settings, pinning, session save and restore")
    finally:
        browser.terminate()
        browser.wait(timeout=5)
        http.shutdown()

# A real edit in a password field must hand the browser back to the user.
with tempfile.TemporaryDirectory(dir="/tmp") as root, ThreadingHTTPServer(("127.0.0.1", 0), Login) as http:
    os.environ.update(XDG_DATA_HOME=root, XDG_CONFIG_HOME=root+"/config", XDG_RUNTIME_DIR=root,
                      XDG_CACHE_HOME=root+"/cache", HAX_APP_DIR=root + "/Apps")
    threading.Thread(target=http.serve_forever, daemon=True).start()
    url = f"http://127.0.0.1:{http.server_port}/"
    browser = sp.Popen([executable, *client_args, url])
    try:
        for _ in range(150):
            if Path(root, "haxbrowser", profile + ".sock").exists():
                break
            time.sleep(.05)
        call("wait", selector="input[type=password]")
        call("press", selector="input[type=password]", key="space")
        for _ in range(50):
            result = sp.run(["./haxctl", *client_args, "tabs"], capture_output=True, text=True, timeout=5)
            if "paused" in json.loads(result.stdout).get("error", ""):
                break
            time.sleep(.05)
        else:
            raise AssertionError("Editing the password did not suspend agent access")
        print("PASS: editing a login pauses agent access")
    finally:
        browser.terminate()
        browser.wait(timeout=5)
        http.shutdown()
