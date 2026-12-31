# qutebrowser compatibility

Haxbrowser follows the [qutebrowser command reference](https://github.com/qutebrowser/qutebrowser/blob/4c89a61bb1d29cba30934c52044924ee8ef4999f/doc/help/commands.asciidoc) and [default bindings](https://github.com/qutebrowser/qutebrowser/blob/4c89a61bb1d29cba30934c52044924ee8ef4999f/qutebrowser/config/configdata.yml) at revision `4c89a61`. It uses a native GTK 3 window and WebKitGTK 4.1. The browser, configuration storage, key parser, command dispatcher, socket server and MCP bridge are C programs. DOM operations run in JavaScript. Python is optional for executable user configuration and required for the integration tests.

## Checking support

The upstream command reference contains 112 public commands plus 60 commands used for modes, prompts and debugging. [The command index](../assets/commands.tsv) includes the 112 public names and ten local commands. Use `:help` for the local index and `:help bindings` for the bundled [key map](../assets/bindings.tsv). The file includes normal, insert, hint, caret, passthrough and command bindings. The presence of a command name does not guarantee support for every upstream argument.

| Area | Haxbrowser behavior and differences |
| --- | --- |
| Windows and tabs | Use `:open -w URL`, `:tab-give`, `:tab-take WINDOW/INDEX`, `:window-only`, `:tab-clone`, `:tab-pin`, `:tab-mute` and `:tab-move`. Keyboard commands use positions starting at 1. The numbers shown on tabs are stable ids for MCP. Undo restores closed web tabs. It does not restore entire closed windows. |
| Web apps | [Install, launch and remove Progressive Web Apps](../README.md#progressive-web-apps) with the desktop launcher, local commands or MCP. App tabs share profile data and stay out of browser session saves. |
| Navigation | Use counts, `[[` / `]]`, `gu`, Ctrl+A/X, `gg`, `G`, `/text`, `?text`, `n` and `N`. Prev/next detection uses link relations and English labels. Page marks live in the current document. |
| Input | Use `v` for caret mode, `V` for line selection, Ctrl+V for passthrough and Shift+Esc to leave it. Use `q` followed by a register to record, `q` to stop and `@` plus a register to replay. Macros record normal-mode commands in memory. Hints support letters and numbers. Word dictionaries and all rapid actions are not implemented. `:fake-key` dispatches a synthetic DOM event. |
| Completion | Tab / Shift+Tab cycle through commands, settings, tabs, sessions and library matches. Up / Down traverse in-memory command history. Ctrl+D removes a suggestion from the current list. GTK handles native file and permission dialogs. |
| Library | History, bookmarks and quickmarks live in a per-profile SQLite database. Lists show up to 100 matches. Use `:history QUERY`, `:bookmark-list`, `:bookmark-add`, `:quickmark-save NAME`, `:quickmark-load NAME`. The reload commands refresh the database connection's cache. The older Haxbrowser quickmark file is imported on first use. |
| Sessions | Named sessions store windows, active tabs, zoom, pins, mute state and serialized WebKit history. `:session-save --no-history NAME` omits WebKit history. `:session-load NAME` adds tabs to the current session. Internal pages reopen as the start page. The storage format differs from qutebrowser YAML. |
| Downloads | The browser handles attachment responses and unsupported MIME types. `:download`, `:download -d PATH URL`, `:download -m`, `:downloads` and `:download-cancel ID` use WebKit. List, retry, remove, open and delete use transfer ids for this run. The list page is a snapshot. Reopen it or poll the MCP tool for progress. |
| Debugging | `:devtools` and `:inspector` open WebKit Inspector. `:view-source` shows the current DOM. `:report` displays local diagnostic information. `:jseval` is a local browser command. MCP evaluation requires opt-in. Qt debugger commands, Python object inspection, internal crash commands and the upstream issue reporter are absent. |
| Settings and themes | `:set` shows the implemented settings. The [settings module](../src/settings.c) maps browser options to GTK and WebKit, including fonts, colors, position, search, scripts, cookie policy, content, downloads and proxy selection. The upstream 355-setting reference includes Qt-specific and Chromium-specific options, platform workarounds and UI details without mappings. URL patterns use GLib glob matching for supported web settings. Proxy and cookie policy operate across the profile. |
| Scripting | The Python adapter handles common `c.*` assignments, `config.set`, `bind`, `unbind` and `source`. Code relying on Qt, qutebrowser modules, its complete type system or default values may need changes. The adapter does not load qutebrowser YAML. WebKit handles page scripts and filters. There is no Brave engine or Qt extension ABI. |
| Browser engine | DRM, WebAuthn, codecs, PDF display, site compatibility, permissions and session state depend on the installed WebKitGTK build. The control protocol uses a Unix socket. Chromium CDP clients need a different transport. |

## Configure a profile

The directory for profile `work` is `$XDG_CONFIG_HOME/haxbrowser/work`, normally `~/.config/haxbrowser/work`. Use `:set OPTION VALUE` to persist a setting, `:set -t OPTION VALUE` for a temporary override and `:set OPTION?` to inspect it. Use `:config-diff` to review changes. For example, enter these commands individually.

```text
:set zoom.default 115%
:set scrolling.smooth true
:set tabs.position top
:set colors.tabs.bar.bg #151a21
:set downloads.location.prompt true
:set url.searchengines.docs https://docs.python.org/3/search.html?q={}
:bind ,d open -t https://docs.python.org/
:bind ,m tab-mute
:bind ,x tab-clone ;; tab-pin
:open docs sqlite
```

For an executable configuration, create `config.py` in the profile configuration directory. Haxbrowser runs the file using the system's Python 3 interpreter. Native settings load first. The following file is an example.

```python
config.load_autoconfig()
c.zoom.default = "115%"
c.url.searchengines = {"docs": "https://docs.python.org/3/search.html?q={}"}
config.bind(",d", "open -t https://docs.python.org/")
config.set("content.images", False, "https://example.org/*")
```

Use `:config-source` after editing. `:config-write-py` exports local changes to a new file. `:config-edit`, `:cmd-edit`, `:edit-url` and `:edit-text` use `editor.command` or the `EDITOR` environment variable. Use a foreground editor which waits until editing finishes.

## Filters, page scripts and local programs

- Put one hostname per line or a hosts file in `blocked-hosts` in the profile configuration directory. Three advertising domains are blocked by default. Set `content.blocking.enabled false` to disable filtering. Additional space-separated list paths or HTTP(S) URLs go in `content.blocking.hosts.lists` or `content.blocking.adblock.lists`. Run `:adblock-update` to fetch configured lists and reload the page after compilation. The parser handles host entries, simple domain-only rules and WebKit content blocker JSON. Advanced ABP exceptions, cosmetic syntax and scriptlets require conversion.
- Place trusted `.user.js` files under `greasemonkey/`. Use `:greasemonkey-reload` and reload the page. Metadata support includes `@match`, `@include`, `@exclude`, `@noframes` and document-start injection. WebKit URL patterns apply. Scripts run in the page world with a `GM_addStyle` helper. Privileged GM APIs and dependency downloads are unavailable.
- Put executable scripts in `userscripts/` and run `:spawn -u NAME`. Scripts receive `QUTE_URL`, `QUTE_TITLE`, `QUTE_CONFIG_DIR`, `QUTE_DATA_DIR` and `QUTE_FIFO`. The browser reads newline-delimited commands from the FIFO and processes them after successful exit. `:process` lists active children. `:process PID terminate` requests termination.
- Treat configuration files, scripts, local commands and command-line arguments starting with a colon as trusted code. These can run programs as your OS account. The agent's tools have no generic browser-command or shell-execution method. While enabled, agents can read private page content, history, bookmarks and download paths and act on signed-in sites. Use F8 for private interaction.

## Verification scope

The [integration tests](../tests/integration.py) use a loopback site, temporary profile directories and a private display. They exercise multiple browser restarts, a persistent HttpOnly test cookie, pause and handoff, forms, stale refs, screenshots, user keyboard input, popup tabs, a two-window session, command completion, stored settings and bindings, scripts, downloads, filtering and private browsing. This suite does not establish pixel parity, test every command flag, exercise every native dialog or verify login with third-party identity providers.
