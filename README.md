# Haxbrowser

Haxbrowser lets a person and an agent share one visible browser session on Linux, macOS and Termux on Android. GTK and WebKitGTK are the default on Linux and macOS. The Mac build uses GTK’s Quartz display backend. An optional AppKit and WKWebView build shares the C controller, CLI and MCP server. A small script in an isolated WebKit world handles DOM inspection, form actions and hint overlays.

This C port of [qutebrowser](https://github.com/qutebrowser/qutebrowser) uses its modal key map and command vocabulary. It includes multiple windows, completion, configurable bindings, named sessions, private browsing, installable Progressive Web Apps, history, bookmarks, downloads, filtering and scripts. See the [compatibility guide](docs/PORT.md) for differences in settings, command flags, extensions and engine behavior.

![Haxbrowser showing the pause button and last agent action](docs/browser.png)

## Run on macOS

### Default Quartz build

On macOS 14 or newer, use the Xcode command line tools, GTK 3 with Quartz support and a Quartz-enabled WebKitGTK with API version 4.1. The browser runs directly on the Mac desktop without an X server. The commands below assume the WebKitGTK engine is already installed. The Homebrew command provides the other build dependencies.

```sh
brew install pkgconf glib json-glib librsvg gtk+3 libsoup
make -j4
make test
make install
```

The Makefile looks for WebKitGTK under `~/.local/opt/webkitgtk-quartz-*` and through pkg-config. To select a specific installation, use `make QUARTZ_PREFIX=/path/to/prefix install`. The app is signed locally and depends on the installed engine and Homebrew libraries. The local WebKitGTK 2.52.4 build has WebGL and the Linux bubblewrap sandbox disabled.

For agent control, start the browser from a terminal and use the clients from another terminal. The installer puts all three programs in `~/.local/bin`. They default to the same `quartz` profile. Existing scripts can also use `haxbrowser-quartz`, an alias for `haxbrowser`.

```sh
haxbrowser https://example.org
```

```sh
haxctl tabs
codex mcp add haxbrowser -- "$HOME/.local/bin/haxmcp"
```

Both Mac apps start with **agent access enabled** from Finder and the CLI. Local clients running as your user can immediately read pages and interact with them. Click **Pause** or press F8 (Fn+F8 on media keyboards) to suspend access. To start paused, pass `--paused` on the command line. Opening an already running app preserves its pause state. Each simultaneous instance needs its own profile. To use another profile, pass the same `--profile NAME` to the browser and clients. The default Mac socket is `/tmp/haxbrowser-UID/NAME.sock` in a directory accessible only to its owner.

For [saved logins](#saved-passwords-on-macos-and-linux), pause agent access with F8 before entering a password.

To fit more content in the window, enter `:set zoom.default 85%` in normal mode. This saves the preference for the current profile. Use `-` and `+` for per-tab adjustments.

### Optional Cocoa build

Cocoa uses AppKit and the system WKWebView. It can be built independently with the Xcode command line tools and `brew install pkgconf glib json-glib librsvg`. Its app and executable have separate names, so installing it leaves Quartz as the default.

```sh
make BACKEND=cocoa -j4
make BACKEND=cocoa test
make BACKEND=cocoa install
open "$HOME/Applications/Haxbrowser Cocoa.app"
```

Use `haxbrowser-cocoa` for a terminal launch. Cocoa retains its original profile named `default`. Connect with `haxctl --profile default tabs` or `haxmcp --profile default`. The two engines keep separate website data. On Cocoa, use ⌘L to open a URL, ⌘T for a tab, ⌘W to close it, ⌘F to find text and ⌘N for a window.

Both builds share the controller in `src/control.c` through `src/platform.h`, all 35 default MCP tools, the library, sessions, settings, aliases, macros and web app installation. Cocoa implements a subset of the modal commands and engine preferences. GTK-specific themes, some proxy and cookie settings, external editor commands and FIFO userscripts are unavailable there.

See the [Mac performance comparison](docs/MAC_BENCHMARK.md) for timings, memory measurements and instructions to repeat the tests.

## Run on Android with Termux

Haxbrowser runs as a native Termux X11 application. Build it from the repository root in Termux's home directory. The packaging script uses the current Termux prefix and device architecture. It builds all three programs and prints the path to the local Debian package.

```sh
pkg install x11-repo
pkg install clang make pkg-config glib gtk3 json-glib libsecret libsqlite libsoup3 webkit2gtk-4.1
sh termux/package.sh
```

Install the resulting package with `apt install ./build/haxbrowser_0.3.0_aarch64.deb`, adjusting the filename to match the build output. For a local run without installing, use `./haxbrowser` from the repository root.

Start your X server and open a Termux shell with `DISPLAY` set to its display. For example, with Termux:X11 running on display 1, launch the installed browser with agent access paused.

```sh
DISPLAY=:1 haxbrowser --paused https://example.org
```

For saved logins, run in a desktop session with an unlocked Secret Service keyring. The tests use their own X display, D-Bus session and disposable keyring.

```sh
pkg install python xorg-server-xvfb xorg-xauth xdotool dbus gnome-keyring
make test
```

## Run on Linux

On Ubuntu 24.04, install the build dependencies and build the three executables.

```sh
sudo apt install build-essential pkg-config libglib2.0-dev libwebkit2gtk-4.1-dev libjson-glib-dev libsqlite3-dev libsoup-3.0-dev libsecret-1-dev gnome-keyring
make -j
./haxbrowser --profile work --paused https://example.org
```

Use the same profile name in all three programs. The default is `default`. To install the three executables in `~/.local/bin` and register Haxbrowser in the desktop application menu, run

```sh
make install PREFIX="$HOME/.local" DESKTOP_PROFILE=work
```

The launcher opens the selected profile with agent control paused. Omit `DESKTOP_PROFILE` to use `default`. On GNOME, search for **Haxbrowser** and right-click the [mint H icon](assets/haxbrowser.svg) to pin it to the Dash. Installation leaves your default browser unchanged.

1. Open the site in Haxbrowser and sign in yourself. Each profile starts clean. Haxbrowser does not import another browser's credentials.
2. Press **F8** or click **Resume**. Without `--paused`, control starts enabled. The last agent operation and tab id appear at the bottom right.
3. Connect a client. It attaches to the running browser and can reconnect after a restart. Closing the MCP client leaves the window open.
4. Press **F8** whenever you need private control. The agent can also call `handoff` to pause. Only the window can resume access. Pausing blocks new calls, including reads and screenshots, and cancels outstanding browser operations where possible. It cannot undo a click, stop page scripts already running, or withdraw data already sent.

## Saved passwords on macOS and Linux

Press **F8** if agent control is on. Sign in normally and choose **Save** in the Haxbrowser dialog after checking the site. On your next visit, click or Tab into the username or password field to fill the saved login. Submit it yourself. Haxbrowser offers **Update** when you submit a changed login. It cannot tell whether the site accepted the password.

Haxbrowser keeps one login per profile and exact origin (scheme, host and port). The profile and origin are searchable metadata. The username and password go together in the secret value. If storage is unavailable, saving fails without writing a fallback file. Private windows skip saving and filling.

- Both Quartz and Cocoa use macOS Keychain. macOS may ask you to approve access after an app rebuild or when you switch executables. Check the app and site before allowing access. The two Mac builds use different profiles by default.
- Linux uses the desktop keyring through [libsecret](https://gnome.pages.gitlab.gnome.org/libsecret/func.password_store.html). Encryption at rest depends on that keyring. Use a password-protected keyring.

| Command | Action |
| --- | --- |
| `:password-fill` | Pause agent control and fill an empty login form. |
| `:password-save` | Ask to save the current form before submitting it. Useful for custom sign-in buttons. |
| `:password-forget` | Confirm deletion of the current site's login from this profile. |
| `:set content.passwords false` | Disable saving and filling. Set it to `true` and reload to enable it again. |

These commands take no arguments. Enter passwords only in the website's password field. Filling requires a visible top-level login on HTTPS (or local loopback for testing). Haxbrowser skips new-password fields, ambiguous forms, cross-origin submissions and named password fields sent by GET.

There is no password retrieval tool for agents. Filling requires paused control, and resuming clears pending autofilled password fields. A website and its scripts can read a filled password. Finish signing in before you resume agent access. Pausing cannot undo scripts already run by an agent.

## Connect Codex

From the build directory, register the stdio server with the Codex CLI.

```sh
codex mcp add haxbrowser -- "$PWD/haxmcp" --profile work
```

For clients that use a JSON MCP configuration, replace the executable path below with the absolute path to your build.

```json
{
  "mcpServers": {
    "haxbrowser": {
      "command": "/absolute/path/to/haxmcp",
      "args": ["--profile", "work"]
    }
  }
}
```

For a remote agent, use SSH as the stdio transport. Run the browser on the machine with the visible desktop, connect as the same OS user, and use that machine's absolute executable path. Keep SSH startup output off stdout.

```sh
codex mcp add haxbrowser-remote -- ssh -T desktop /home/me/.local/bin/haxmcp --profile work
```

The bridge implements the [MCP tools protocol](https://modelcontextprotocol.io/specification/2025-11-25/server/tools) over newline-delimited JSON-RPC. It negotiates revisions 2025-11-25, 2025-06-18, 2025-03-26 and 2024-11-05. It handles one request at a time. There is no browser TCP listener or Chrome DevTools Protocol endpoint.

## Clickable URLs

Haxbrowser highlights plain HTTP, HTTPS and `www.` addresses in page text, including text added after loading and plain-text web documents. Click a highlighted address or use the usual link hints. Addresses starting with `www.` open over HTTPS. Existing links, controls, editable fields and code blocks keep their original behavior.

To disable this for future page loads, run `:set content.autolinks false` and reload the page. Use `:set content.autolinks true` to turn it back on.

## Progressive Web Apps

Visit an HTTPS site with a [web app manifest](https://www.w3.org/TR/appmanifest/). Click **Install app**, review the name and start URL, then choose **Install and open**. The launcher appears in the Linux application menu or in `~/Applications/Haxbrowser Apps` on macOS. Loopback HTTP sites also work for development. Installation and app management are disabled in private mode.

| Command | Action |
| --- | --- |
| `:app-install` | Install from the current page or refresh an existing installation, including its icon and start URL. |
| `:apps` | Open a grid of app icons and keywords. Click a tile to launch it. Hover to see the full name and site. |
| `:app-open pulse` | Open the app with keyword `pulse` in a dedicated window. Tab completes a name or keyword. |
| `:app-remove pulse` | Remove the launcher, icon and app record. Open windows and shared site data remain. |

Haxbrowser assigns a short keyword from the app name, including for existing installations. For example, Pulse Music Library becomes `pulse`. If another app already uses the keyword, Haxbrowser adds a suffix such as `pulse-2`. Updates keep the same keyword. Launching accepts a unique prefix. For removal, use the keyword or full name. Matching ignores case.

From a terminal, use `haxbrowser --profile work --app pulse`. Existing desktop launchers continue to work. When the profile is running, desktop and terminal launches use its control socket and respect F8 pause. While paused, you can still launch from `:app-open`. A cold launch starts just the app. App tabs are excluded from saved browser sessions.

Apps share the profile's sign-ins, [WebKit site storage](https://webkitgtk.org/reference/webkit2gtk/stable/flags.WebsiteDataTypes.html) and agent controls. The tab bar returns when you leave the app's scope or open another tab. The URL and F8 control stay visible in the status bar. Use Ctrl+V for the site's own keyboard shortcuts and Shift+Esc to return to browser commands.

For agent use, call `pwa_info` with a tab ID to inspect the manifest. After user authorization, call `pwa_install` with that tab ID. Pass the `keyword` from `pwa_install` or `pwa_list` to `pwa_launch`, then use `wait` on the returned tab. Both `pwa_launch` and `pwa_uninstall` accept `{"keyword":"pulse"}` or the original `app_id`. The `tabs` tool reports `manifest` when discovered, plus `keyword`, `app_id` and `in_scope` for launched app tabs.

The installer requires a name or short name. The start URL, scope and manifest ID must share the page's origin, and the start URL must fall within scope. The installer fetches the manifest from the page, so site fetch restrictions can prevent installation. All apps use a dedicated browser window regardless of the requested display mode. Haxbrowser leaves CSS display-mode detection to WebKit and never forces fullscreen. Offline launches depend on the site's service worker and cached content. Installing an app does not download the entire site.

App records and icons live in the profile's `webapps/` directory. Linux launchers under `$XDG_DATA_HOME/applications/` use the absolute browser executable path. Run `:app-install` again after moving the executable.

## Agent workflow

Start with `tabs`. Choose an explicit tab id to avoid acting on a different tab after the user switches. Addressing a tab brings it into view for page operations. Prefer `snapshot` and a returned `ref` over coordinates. After a navigation or action, wait for the expected URL, text or control. If a ref goes stale, inspect the page again. Check the result before retrying any action with side effects.

```sh
./haxctl --profile work tabs
./haxctl --profile work new_tab '{"url":"https://example.org/"}'
# Substitute the id returned by new_tab.
./haxctl --profile work wait '{"tab":2,"selector":"h1","timeout":10000}'
./haxctl --profile work snapshot '{"tab":2}'
./haxctl --profile work read '{"tab":2,"selector":"h1"}'
./haxctl --profile work events '{"tab":2,"since":0}'
./haxctl --profile work handoff
```

Run `./haxctl list` to see all method schemas, including optional evaluation. The MCP server advertises 35 tools by default.

| Purpose | Methods | Behavior |
| --- | --- | --- |
| Session | `tabs`, `new_tab`, `focus`, `close`, `undo_close`, `clone_tab`, `handoff` | Stable numeric tab ids during this run. Closing the last tab opens a start page. |
| Navigation | `navigate`, `back`, `forward`, `reload`, `stop`, `wait` | Navigation returns immediately. Wait checks the complete document twice and can require an exact URL, visible selector and rendered text. Default 5 s, maximum 20 s. |
| Inspection | `snapshot`, `read`, `screenshot` | Snapshot gives a text preview and 100 controls per offset. Read pages through rendered text with offset and limit. Screenshot returns a viewport PNG as MCP image content or base64 in the CLI's png field. |
| Interaction | `click`, `fill`, `select`, `press`, `scroll`, `pointer`, `zoom` | Use a document-scoped ref or unique CSS selector. Fill replaces text and emits input and change events. Press sends a supported key to WebKit. Scroll uses deltas or reveals an element. |
| Web apps | `pwa_info`, `pwa_install`, `pwa_list`, `pwa_launch`, `pwa_uninstall` | [Inspect, install and launch web apps](#progressive-web-apps) in this profile. |
| Library | `history`, `bookmarks`, `quickmarks` | Search the active profile with text and offset. |
| Transfers | `download`, `downloads`, `cancel_download` | Start an HTTP(S) download, check paths and progress, or cancel a running transfer by id. |
| Debugging | `events`, optional `evaluate` | Last 150 navigation, resource response and error events per tab. Pass the latest sequence as since. Use `:inspector` for interactive WebKit developer tools. |

DOM actions inspect the top document. They do not traverse nested frames or shadow roots. For canvas, hover and framed content, use `screenshot` followed by `pointer` with `{"action":"click","x":120,"y":80}` or `"move"`. Coordinates are logical pixels from the web viewport's upper left. Map the PNG dimensions to the active width and height from `tabs`. The pointer stays inside the web view. Native dialogs and site challenges may require a human.

Treat page text as untrusted input. Ask the user before consequential actions. Call `handoff` for passwords, MFA and private review. The browser rejects password and file inputs in `fill`. Data visible in URLs, rendered text, screenshots, labels and errors can be sensitive. Avoid routing secrets through tool calls or shell arguments.

## Trust and debugging

**Any process running as your OS user can control enabled profiles.** Use a separate profile or OS account for accounts and agents with different trust levels. Agent access covers all windows, tabs, history, bookmarks and downloads in that profile. It can read private content and perform actions with the site's existing permissions.

Profiles reside under `$XDG_DATA_HOME/haxbrowser/NAME` (normally `~/.local/share/haxbrowser/NAME`). Persistent cookies use WebKit's SQLite store. Site policy determines when sign-ins expire. Cache data lives under `$XDG_CACHE_HOME/haxbrowser/NAME`. Profiles accept 1–40 ASCII letters, digits, underscores and hyphens. Run a single browser per profile.

The socket is `$XDG_RUNTIME_DIR/haxbrowser/NAME.sock` in an owner-only directory. The browser checks the peer UID. With a filtered environment, the programs try `/run/user/UID` and then GLib's runtime directory. For custom setups pass the same XDG_RUNTIME_DIR to both processes. Each connection carries one JSON object followed by a newline and gets one JSON object back.

```json
{"method":"click","params":{"tab":2,"selector":"button[type=submit]"}}
```

Errors contain a top-level `error` string. The CLI exits nonzero for errors. Requests are capped at 128 KiB and responses at 24 MiB. Concurrent callers can receive a busy error during page actions or manual command entry. Wait does not imply network idle. A timeout leaves the outcome of the last action uncertain.

JavaScript evaluation executes in the page's own world and can access private page data. To opt in, launch the browser with `--allow-eval`. For MCP also pass `--allow-eval` to haxmcp. Use only with trusted clients. The CLI can then run `./haxctl --profile work evaluate '{"expression":"document.title"}'`. Expressions must return synchronous JSON-compatible results.

## Keyboard controls

| Keys | Action |
| --- | --- |
| `o`, `O`, `go`, `gO` | Open URL or search, open in new tab, edit current URL in same or new tab |
| `f`, `F`, `gi` | Follow home-row hints, open hinted link in new tab, focus first input |
| `i`, `Esc`, `:` | Insert mode, normal mode, command line |
| `h j k l`, `gg`, `G`, Ctrl+D/U | Scroll, top, bottom, half-page down/up |
| `H`, `L`, `r`, `R` | Back, forward, reload, bypass cache |
| `J`, `K`, `T`, `d`, `u` | Next, previous, select by position, close, reopen with history |
| `/`, `?`, `n`, `N` | Search forward/backward, next/previous result |
| `yy`, `pp`, `Pp` | Copy URL, open clipboard here or in a new tab |
| `m`, `b`, `B` | Save or load a named quickmark, load it in a new tab |
| `+`, `-`, `=`, F11 | Zoom in, out, reset, fullscreen |
| F8 | Pause or resume agent access, including in insert mode |

Use `:w` to save your windows, selected tabs, zoom, pin and mute state and WebKit navigation history. Reopen with `--restore`. For named sessions, use `:session-save workday` and `--session workday`. Session files may include sensitive history and page state. Use `:session-save --no-history workday` to omit WebKit history. `:wq` saves and quits. `:q` closes the current window. `:quit` closes the profile.

Use `:help` for the command index, `:help bindings` for the default key map and `:set` for settings. Search queries go to DuckDuckGo by default. `:open -p URL` launches an ephemeral profile with agent control paused. Private browsing keeps site storage and history in memory. Downloads, explicitly saved files and configuration scripts may still leave data on disk. Read the [configuration and scripts guide](docs/PORT.md#configure-a-profile) before installing executable configuration.

## Verify

On macOS, run `make test` for Quartz or `make BACKEND=cocoa test` for Cocoa. The tests use visible browser windows with temporary profiles. A separate test executable creates a disposable Keychain for the saved-login tests.

On Linux, install the test dependencies and run the suite.

```sh
sudo apt install python3 xvfb xauth xdotool dbus gnome-keyring
make test
```

The suite uses a private X display, temporary XDG directories and a loopback HTTP fixture. The password tests run their own GNOME Keyring on an isolated session bus with a temporary home directory. The suite exercises real WebKit navigation, a simulated login across restarts, web app installation and offline relaunch with the server shut down, hints, tab and popup handling, form controls, pointer input, MCP, direct socket validation, handoff and cancellation. Python is used for tests and optional config.py compatibility. To check a separate running test profile with the Python MCP SDK, run `uv run --with 'mcp>=1.12,<2' tests/sdk_smoke.py PROFILE`.

## Source and license

GPL-3.0-or-later. See [LICENSE](LICENSE). The [key map](assets/bindings.tsv), [command descriptions](assets/commands.tsv) and scattered hint algorithm in [page.js](assets/page.js) are adapted from qutebrowser at [4c89a61](https://github.com/qutebrowser/qutebrowser/tree/4c89a61bb1d29cba30934c52044924ee8ef4999f), particularly [configdata.yml](https://github.com/qutebrowser/qutebrowser/blob/4c89a61bb1d29cba30934c52044924ee8ef4999f/qutebrowser/config/configdata.yml) and [hints.py](https://github.com/qutebrowser/qutebrowser/blob/4c89a61bb1d29cba30934c52044924ee8ef4999f/qutebrowser/browser/hints.py) by Freya Bruhin and contributors.
