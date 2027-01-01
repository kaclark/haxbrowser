# SPDX-License-Identifier: GPL-3.0-or-later
"""Compare the installed Mac CLIs on a local fixture. Emit one JSON record per trial."""
import argparse
import base64
import ctypes
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import socket
import struct
import subprocess
import tempfile
import threading
from time import perf_counter as clock, sleep


class Page(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        token = self.path.strip("/")
        if not token.isdigit():
            self.send_error(404)
            return
        body = b"""<!doctype html><meta charset=utf-8><title>Local benchmark</title>
        <style>body{font:16px system-ui}main{width:800px;display:grid;grid-template-columns:repeat(4,1fr)}
        article{padding:6px;border-bottom:1px solid #ccc} .wide article{padding:9px}</style>
        <input id="q"><button onclick="document.querySelector('output').textContent=q.value">Apply</button>
        <output></output><div id="ready"></div><main></main>
        <script>
        const grid=document.querySelector('main');
        const t=performance.now();
        for(let i=0;i<400;i++){
            const card=document.createElement('article');
            card.innerHTML='<a href="#'+i+'">Item '+i+'</a><div>Local test card</div>';
            grid.append(card);
        }
        for(let i=0;i<12;i++){grid.classList.toggle('wide'); void grid.offsetHeight;}
        const elapsed=performance.now()-t;
        onload=()=>document.querySelector('#ready').textContent='TOKEN '+elapsed;
        </script>""".replace(b"TOKEN", token.encode())
        self.send_response(200)
        self.send_header("Content-Type", "text/html")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def request(path, method, **params):
    with socket.socket(socket.AF_UNIX) as client:
        client.settimeout(10)
        client.connect(path)
        client.sendall((json.dumps(dict(method=method, params=params)) + "\n").encode())
        with client.makefile("rb") as stream:
            return json.loads(stream.readline())


def helpers():
    rows = subprocess.check_output(["ps", "-axo", "pid=,ppid=,comm="], text=True)
    result = {}
    for row in rows.splitlines():
        pid, parent, command = row.split(None, 2)
        name = Path(command).name
        if name.startswith("com.apple.WebKit.") or name in ("WebKitWebProcess", "WebKitNetworkProcess",
                                                           "WebKitGPUProcess"):
            result[int(pid)] = (int(parent), name)
    return result


def cpu_time(pids):
    rows = subprocess.check_output(["ps", "-p", ",".join(map(str, pids)), "-o", "time="], text=True)
    times = [row.split(":") for row in rows.splitlines()]
    if len(times) == len(pids):
        return sum(60*int(m) + float(s) for m, s in times)


def footprint(pid):
    # Darwin rusage_info_v0 has a 16-byte UUID followed by ten uint64_t fields.
    info = (ctypes.c_uint64 * 12)()
    if ctypes.CDLL(None).proc_pid_rusage(pid, 0, ctypes.byref(info)):
        return None
    return round(info[9] / 2**20, 2)


def trial(backend, binary, base, root, idle_only=False):
    profile = "bench"
    path = f"{root}/haxbrowser/{profile}.sock"
    env = dict(os.environ, XDG_RUNTIME_DIR=root, XDG_DATA_HOME=root, XDG_CONFIG_HOME=root+"/config",
               XDG_CACHE_HOME=root+"/cache")
    before = helpers()
    start = clock()
    proc = subprocess.Popen([binary, "--private", "--profile", profile, base+"0"], env=env,
                            stdout=subprocess.DEVNULL)
    result = dict(backend=backend)

    def call(method, **params):
        response = request(path, method, **params)
        if "error" in response:
            raise RuntimeError((method, response))
        return response

    def ready(token):
        deadline = clock() + 12
        while clock() < deadline:
            if proc.poll() is not None:
                raise RuntimeError(f"Browser exited with {proc.returncode}")
            try:
                text = request(path, "read", selector="#ready").get("text", "")
                if text.startswith(f"{token} "):
                    return float(text.split()[1])
            except (FileNotFoundError, ConnectionRefusedError):
                pass
            sleep(.003)
        raise TimeoutError(f"Page {token} did not load")

    def sample(label):
        sleep(5 if idle_only else .4)
        # macOS launches WKWebView helpers under launchd. Exclude preexisting helpers.
        pids = [proc.pid]
        memory = {"browser": footprint(proc.pid)}
        for pid, (parent, name) in helpers().items():
            if (parent == proc.pid or (backend == "cocoa" and pid not in before
                                      and name.startswith("com.apple.WebKit."))):
                pids.append(pid)
                memory[name + "-" + str(pid)] = footprint(pid)
        result[label] = memory
        if None not in memory.values():
            result[label+"_MiB"] = round(sum(memory.values()), 1)
        if label == "one_tab":
            t = clock()
            initial = cpu_time(pids)
            sleep(10 if idle_only else 2)
            final = cpu_time(pids)
            if None not in (initial, final):
                result["idle_pct_one_core"] = round(100 * (final - initial) / (clock()-t), 2)

    def timed(metric, count, fn):
        values = []
        for i in range(count):
            t = clock()
            fn(i)
            values.append(round(1000*(clock()-t), 3))
        result[metric+"_ms"] = values

    try:
        ready(0)
        result["startup_ms"] = round(1000*(clock()-start), 2)
        sample("one_tab")
        if idle_only:
            return result
        layout = []

        def navigate(i):
            call("navigate", url=base+str(i+1))
            layout.append(ready(i+1))

        timed("navigate", 5, navigate)
        result["dom_layout_ms"] = layout
        timed("tabs", 8, lambda i: call("tabs"))
        timed("snapshot", 5, lambda i: call("snapshot"))

        def form(i):
            value = f"row {i}"
            call("fill", selector="#q", text=value)
            call("click", selector="button")
            assert call("read", selector="output")["text"] == value

        timed("form", 5, form)

        def screenshot(i):
            data = base64.b64decode(call("screenshot")["png"])
            assert data.startswith(b"\x89PNG")
            result["pixels"] = struct.unpack(">II", data[16:24])

        timed("screenshot", 3, screenshot)
        for i in (6, 7):
            call("new_tab", url=base+str(i))
            ready(i)
        assert len(call("tabs")["tabs"]) == 3
        sample("three_tabs")
        return result
    finally:
        proc.terminate()
        proc.wait(timeout=10)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pairs", type=int, default=6, help="measured pairs following pair 0 (warmup)")
    parser.add_argument("--idle-only", action="store_true",
                        help="measure 10 seconds of idle CPU after 5 seconds of settling only")
    parser.add_argument("--bindir", type=Path, default=Path.home()/".local/bin")
    args = parser.parse_args()
    builds = [("cocoa", args.bindir/"haxbrowser-cocoa"), ("quartz", args.bindir/"haxbrowser")]
    with ThreadingHTTPServer(("127.0.0.1", 0), Page) as http:
        threading.Thread(target=http.serve_forever, daemon=True).start()
        for i in range(args.pairs + 1):
            for name, binary in (builds if i % 2 else builds[::-1]):
                with tempfile.TemporaryDirectory(dir="/tmp") as root:
                    row = trial(name, binary, f"http://127.0.0.1:{http.server_port}/", root, args.idle_only)
                    print(json.dumps(dict(pair=i, **row)), flush=True)
                sleep(.5)
        http.shutdown()


if __name__ == "__main__":
    main()
