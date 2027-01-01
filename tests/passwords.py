"""End-to-end login tests. Always run with a disposable desktop, D-Bus and locked-down test HOME."""
import os
from pathlib import Path
import subprocess as sp
import sys
import tempfile
import threading
import time
from http.server import ThreadingHTTPServer
from urllib.parse import parse_qs

import integration as ui

USER = "exampleuser"
PASSWORD = "DisposableLogin829"


class Login(ui.Fixture):
    submitted = None

    def do_GET(self):
        self.send_response(200)
        self.send_header("Content-Type", "text/html")
        self.end_headers()
        action = "https://other.invalid/" if self.path == "/cross" else "/"
        kind = "new-password" if self.path == "/reset" else "current-password"
        method = "get" if self.path == "/get" else "post"
        style = "display:none" if self.path == "/hidden" else ""
        self.wfile.write(f"""<!doctype html><title>Empty</title>
            <form method="{method}" action="{action}">
            <input name="user" autocomplete="username">
            <input name="pass" type="password" autocomplete="{kind}" style="{style}">
            <button>Login</button></form>
            <script>
              const [user,pass] = document.querySelectorAll('input');
              document.oninput = () => document.title =
                user.value && pass.value ? 'Filled' : 'Empty';
            </script>""".encode())

    def do_POST(self):
        Login.submitted = parse_qs(self.rfile.read(int(self.headers["Content-Length"])).decode())
        self.send_response(303)
        self.send_header("Location", "/done")
        self.end_headers()


def window(name, timeout=5):
    for _ in range(int(timeout * 10)):
        assert ui.browser.poll() is None
        result = sp.run(["xdotool", "search", "--onlyvisible", "--all", "--pid",
                         str(ui.browser.pid), "--name", "^" + name], capture_output=True, text=True)
        if not result.returncode:
            return result.stdout.splitlines()[-1]
        time.sleep(.1)
    raise AssertionError("Expected window " + name)


def approve(title="Empty"):
    dialog = window("Haxbrowser Passwords")
    sp.run(["xdotool", "windowfocus", dialog], check=True)
    ui.keys("Tab", "Return")
    time.sleep(.35)
    sp.run(["xdotool", "windowfocus", window(title)], check=True)


def check_storage():
    keyring = Path(os.environ["XDG_DATA_HOME"], "keyrings/login.keyring")
    assert keyring.read_bytes().startswith(b"GnomeKeyring")
    for path in Path.home().rglob("*"):
        if path.is_file():
            contents = path.read_bytes()
            for encoding in ["utf-8", "utf-16-le", "utf-16-be"]:
                assert PASSWORD.encode(encoding) not in contents, path


def open_page(url, *options, profile="test"):
    ui.PROFILE_ARGS = ["--profile", profile]
    ui.sock = Path(os.environ["XDG_RUNTIME_DIR"], "haxbrowser", profile + ".sock")
    ui.start(*options, url)
    window("Empty")


def exercise(url, other):
    open_page(url, "--paused")
    ui.keys("Tab")
    sp.run(["xdotool", "type", USER], check=True)
    ui.keys("Tab")
    sp.run(["xdotool", "type", PASSWORD], check=True)
    window("Filled")
    ui.keys("Return")
    approve()
    assert Login.submitted == {"user": [USER], "pass": [PASSWORD]}
    ui.stop()
    check_storage()
    print("Saved login after redirect", flush=True)

    open_page(url, "--paused")
    ui.keys("Tab")
    window("Filled")
    assert "paused" in ui.cli("tabs", False)["error"]
    ui.keys("F8")
    window("Empty")
    assert PASSWORD not in str(ui.cli("snapshot"))
    ui.stop()
    print("Filled after restart and cleared before returning control", flush=True)

    for page, options, profile in [
        (url, [], "test"), (url, ["--paused", "--private"], "test"),
        (url, ["--paused"], "other"), (other, ["--paused"], "test"),
        (url + "cross", ["--paused"], "test"), (url + "reset", ["--paused"], "test"),
        (url + "hidden", ["--paused"], "test"), (url + "get", ["--paused"], "test"),
    ]:
        open_page(page, *options, profile=profile)
        ui.keys("Tab")
        time.sleep(.25)
        window("Empty", .5)
        ui.stop()

    open_page(url)
    ui.ex("password-fill")
    window("Filled")
    assert "paused" in ui.cli("tabs", False)["error"]
    Login.submitted = None
    ui.keys("Return")
    window("Empty")
    assert Login.submitted == {"user": [USER], "pass": [PASSWORD]}
    ui.stop()

    open_page(url, "--paused")
    sp.run(["xdotool", "mousemove", "--window", window("Empty"), "60", "62", "click", "1"], check=True)
    window("Filled")
    ui.keys("Tab", "ctrl+a")
    sp.run(["xdotool", "type", PASSWORD + "new"], check=True)
    ui.ex("password-save")
    approve("Filled")
    ui.stop()
    check_storage()

    open_page(url, "--paused")
    ui.keys("Tab")
    window("Filled")
    ui.keys("Return")
    window("Empty")
    assert Login.submitted == {"user": [USER], "pass": [PASSWORD + "new"]}
    ui.ex("password-forget")
    approve()
    ui.stop()

    open_page(url, "--paused")
    ui.keys("Tab")
    time.sleep(.35)
    window("Empty", .5)
    ui.stop()
    check_storage()
    print("PASS: agent pause, profile, origin, private mode, unsafe forms, removal and storage")


def main():
    if "--isolated" not in sys.argv:
        with tempfile.TemporaryDirectory() as tmp:
            os.environ.update(HOME=tmp, GDK_BACKEND="x11", WEBKIT_DISABLE_DMABUF_RENDERER="1",
                              GIO_USE_VFS="local", G_DEBUG="fatal-criticals")
            for key in ["DATA_HOME", "CACHE_HOME", "CONFIG_HOME", "RUNTIME_DIR"]:
                os.environ["XDG_" + key] = tmp + "/" + key
                os.mkdir(tmp + "/" + key, 0o700)
            for key in ["GNOME_KEYRING_CONTROL", "SSH_AUTH_SOCK", "DBUS_SESSION_BUS_ADDRESS"]:
                os.environ.pop(key, None)
            sys.exit(sp.call(["xvfb-run", "-a", "dbus-run-session", "--", sys.executable,
                              __file__, "--isolated", tmp]))
    assert Path.home() == Path(sys.argv[-1]) and not Path.home().joinpath("DATA_HOME/keyrings").exists()
    sp.run(["gnome-keyring-daemon", "--unlock", "--components=secrets"],
           input=b"disposable-keyring", check=True)
    sp.run(["gnome-keyring-daemon", "--start", "--components=secrets"], check=True)
    ui.browser = None
    ui.log = sys.stderr
    with (ThreadingHTTPServer(("127.0.0.1", 0), Login) as http,
          ThreadingHTTPServer(("127.0.0.1", 0), Login) as other):
        for server in (http, other):
            threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            exercise(f"http://127.0.0.1:{http.server_port}/", f"http://127.0.0.1:{other.server_port}/")
        finally:
            if ui.browser and ui.browser.poll() is None:
                ui.browser.terminate()
                ui.browser.wait(timeout=5)


if __name__ == "__main__":
    main()
