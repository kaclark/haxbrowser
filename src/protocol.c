// SPDX-License-Identifier: GPL-3.0-or-later
#define _DEFAULT_SOURCE
#include "protocol.h"
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

JsonObject *parse_object(const char *text) {
    g_autoptr(JsonNode) node = json_from_string(text, NULL);
    return node && JSON_NODE_HOLDS_OBJECT(node) ? json_node_dup_object(node) : NULL;
}

char *encode(JsonObject *o) {
    g_autoptr(JsonNode) node = json_node_init_object(json_node_alloc(), o);
    return json_to_string(node, FALSE);
}

JsonObject *failure(const char *message) {
    JsonObject *o = json_object_new();
    setstr(o, "error", message);
    return o;
}

char *socket_path(const char *profile) {
    if (!*profile || strlen(profile) > 40 ||
        strspn(profile, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") !=
            strlen(profile))
        return NULL;
    // Stdio hosts often filter XDG_RUNTIME_DIR from child environments.
    const char *runtime = g_getenv("XDG_RUNTIME_DIR");
#ifdef __APPLE__
    // Darwin's per-user temporary path can exceed sun_path for long profiles.
    g_autofree char *dir = runtime && *runtime
        ? g_build_filename(runtime, "haxbrowser", NULL)
        : g_strdup_printf("/tmp/haxbrowser-%u", (unsigned)getuid());
#else
    g_autofree char *standard = g_strdup_printf("/run/user/%u", (unsigned)getuid());
    if (!runtime || !*runtime)
        runtime = g_file_test(standard, G_FILE_TEST_IS_DIR) ? standard : g_get_user_runtime_dir();
    g_autofree char *dir = g_build_filename(runtime, "haxbrowser", NULL);
#endif
    struct stat st;
    if (g_mkdir_with_parents(dir, 0700) || lstat(dir, &st) || !S_ISDIR(st.st_mode) ||
        st.st_uid != getuid() || (st.st_mode & 0077))
        return NULL;
    char *path = g_strdup_printf("%s/%s.sock", dir, profile);
    if (strlen(path) >= sizeof(((struct sockaddr_un *)0)->sun_path)) g_clear_pointer(&path, g_free);
    return path;
}

// One registry drives both JSON Schema discovery and validation in the browser.
typedef struct {
    const char *name, *description;
    int min, max; // 0,0 denotes string
} Field;
static const Field fields[] = {
    {"keyword", "Short web app keyword from pwa_list, such as pulse.", 0, 0},
    {"app_id", "Profile-specific web app id from pwa_list or pwa_install.", 0, 0},
    {"tab", "Stable tab id from tabs. Defaults to the foreground tab.", 1, G_MAXINT},
    {"url", "Absolute HTTP(S) URL.", 0, 0},
    {"ref", "Element ref returned by snapshot in this document.", 0, 0},
    {"selector", "CSS selector for a single element.", 0, 0},
    {"text", "Literal text.", 0, 0},
    {"value", "Option value.", 0, 0},
    {"key", "Enter, Escape, Tab, BackSpace, Delete, Left, Right, Up, Down or space.", 0, 0},
    {"offset", "Start at this character or control index.", 0, 10000000},
    {"limit", "Maximum number of characters to read.", 1, 50000},
    {"x", "Horizontal pixels (scroll delta or viewport x).", -100000, 100000},
    {"y", "Vertical pixels (scroll delta or viewport y).", -100000, 100000},
    {"action", "move or click.", 0, 0},
    {"percent", "Web page zoom percentage.", 25, 500},
    {"transfer", "Transfer id from downloads.", 1, G_MAXINT},
    {"timeout", "Milliseconds to wait (default 5000).", 100, 20000},
    {"since", "Only return events after this sequence number.", 0, G_MAXINT},
    {"expression", "JavaScript expression returning a JSON-serializable value.", 0, 0},
};

typedef struct {
    const char *name, *description, *required, *optional;
} Tool;
static const Tool tools[] = {
    {"pwa_info", "Inspect the page's web app manifest and installation status.", "", "tab"},
    {"pwa_install", "Install or update the web app and its desktop launcher with user authorization.",
     "", "tab"},
    {"pwa_list", "List installed web apps in this profile.", "", ""},
    {"pwa_launch", "Launch by keyword or app_id in a visible window. Follow with wait.", "",
     "keyword app_id"},
    {"pwa_uninstall", "Remove by keyword or app_id with user authorization. Keeps shared site data.", "",
     "keyword app_id"},
    {"tabs", "List the user's open tabs, ids, loading and history state. Check first.", "", ""},
    {"history", "Search the profile's recent visits. Optional text filter, 100 rows per offset.", "",
     "text offset"},
    {"bookmarks", "Search saved bookmarks, 100 rows per offset.", "", "text offset"},
    {"quickmarks", "Search named quickmarks, 100 rows per offset.", "", "text offset"},
    {"downloads", "List transfers, paths, progress and failures from this run.", "", ""},
    {"download", "Download an HTTP(S) URL with the visible session into the browser download directory.",
     "url", "tab"},
    {"cancel_download", "Cancel a running transfer. Does not delete completed files.", "transfer", ""},
    {"undo_close", "Reopen the most recently closed web tab with its history.", "", ""},
    {"clone_tab", "Duplicate an existing tab with its history and focus the copy.", "tab", ""},
    {"zoom", "Set page zoom.", "percent", "tab"},
    {"stop", "Stop loading the page.", "", "tab"},
    {"handoff",
     "Pause all agent access for private input or human review. Only the user can resume with F8 or the "
     "browser button.",
     "", ""},
    {"new_tab", "Open and focus a tab, optionally at a URL. Follow with wait.", "", "url"},
    {"focus", "Bring a tab into view.", "tab", ""},
    {"close", "Close a tab. Leaves a start page if this was the last tab.", "tab", ""},
    {"navigate", "Load a URL in the visible session. Follow with wait.", "url", "tab"},
    {"back", "Go back in history.", "", "tab"},
    {"forward", "Go forward in history.", "", "tab"},
    {"reload", "Reload the page.", "", "tab"},
    {"wait",
     "Wait for a settled document, optionally matching an exact URL, visible selector and/or rendered "
     "text.",
     "", "tab url selector text timeout"},
    {"snapshot",
     "Get page overview and up to 100 rendered controls with document-scoped refs. Use offset to page.",
     "", "tab offset"},
    {"read", "Read rendered text from the document or one element. Default limit 8000.", "",
     "tab selector ref offset limit"},
    {"click", "Click one control identified by ref or selector.", "", "tab ref selector"},
    {"fill",
     "Replace editable text and fire input/change. Give ref or selector. Leave secrets to the user.",
     "text", "tab ref selector"},
    {"select", "Choose a select option by value. Give ref or selector.", "value", "tab ref selector"},
    {"press", "Send one key to the page, optionally focusing a ref or selector first.", "key",
     "tab ref selector"},
    {"scroll", "Scroll the viewport by x/y or reveal a ref or selector.", "", "tab x y ref selector"},
    {"pointer",
     "Move or click within the visible web viewport for canvas, hover or framed content. x/y are window "
     "logical pixels relative to web content. Check tabs for size.",
     "action x y", "tab"},
    {"screenshot", "Capture the visible web viewport as PNG. May include sensitive data.", "", "tab"},
    {"events", "Recent resource responses, navigation and page errors for a tab. No headers or bodies.",
     "", "tab since"},
    {"evaluate", "Run a trusted JavaScript expression in the page world. Requires explicit opt-in.",
     "expression", "tab"},
};

static gboolean contains(const char *list, const char *key) {
    if (!*key || strchr(key, ' ')) return FALSE;
    for (const char *s = list; *s;) {
        size_t len = strcspn(s, " ");
        if (strlen(key) == len && !strncmp(s, key, len)) return TRUE;
        s += len;
        if (*s) s++;
    }
    return FALSE;
}

JsonArray *tool_list(gboolean eval) {
    JsonArray *list = json_array_new();
    for (guint i = 0; i < G_N_ELEMENTS(tools); i++) {
        const Tool *t = &tools[i];
        if (!eval && eq(t->name, "evaluate")) continue;
        JsonObject *tool = json_object_new(), *schema = json_object_new(), *props = json_object_new();
        JsonArray *required = json_array_new();
        setstr(tool, "name", t->name);
        setstr(tool, "description", t->description);
        setobj(tool, "inputSchema", schema);
        setstr(schema, "type", "object");
        setbool(schema, "additionalProperties", FALSE);
        setobj(schema, "properties", props);
        setarr(schema, "required", required);
        for (guint j = 0; j < G_N_ELEMENTS(fields); j++) {
            const Field *f = &fields[j];
            if (contains(t->required, f->name))
                json_array_add_string_element(required, f->name);
            else if (!contains(t->optional, f->name))
                continue;
            JsonObject *prop = json_object_new();
            setobj(props, f->name, prop);
            setstr(prop, "description", f->description);
            setstr(prop, "type", f->max ? "integer" : "string");
            if (f->max) {
                setint(prop, "minimum", f->min);
                setint(prop, "maximum", f->max);
            }
        }
        json_array_add_object_element(list, tool);
    }
    return list;
}

char *validate(const char *method, JsonObject *args) {
    const Tool *t = NULL;
    for (guint i = 0; i < G_N_ELEMENTS(tools); i++)
        if (eq(method, tools[i].name)) t = &tools[i];
    if (!t) return g_strdup("Unknown tool");
    if (!args) return g_strdup("Expected an arguments object");
    g_autoptr(GList) keys = json_object_get_members(args);
    for (GList *it = keys; it; it = it->next)
        if (!contains(t->required, it->data) && !contains(t->optional, it->data))
            return g_strdup_printf("Unexpected argument: %s", (char *)it->data);
    for (guint j = 0; j < G_N_ELEMENTS(fields); j++) {
        const Field *f = &fields[j];
        JsonNode *v = member(args, f->name);
        if (!v) {
            if (contains(t->required, f->name)) return g_strdup_printf("Missing %s", f->name);
            continue;
        }
        if (f->max) {
            if (json_node_get_value_type(v) != G_TYPE_INT64 || json_node_get_int(v) < f->min ||
                json_node_get_int(v) > f->max)
                return g_strdup_printf("Invalid integer: %s", f->name);
        } else if (json_node_get_value_type(v) != G_TYPE_STRING ||
                   (!*json_node_get_string(v) && !eq(f->name, "text") && !eq(f->name, "value")))
            return g_strdup_printf("Invalid string: %s", f->name);
    }
    if ((eq(method, "pwa_launch") || eq(method, "pwa_uninstall")) &&
        has(args, "keyword") == has(args, "app_id"))
        return g_strdup("Supply either keyword or app_id");
    gboolean target = has(args, "ref") || has(args, "selector");
    if (has(args, "ref") && has(args, "selector")) return g_strdup("Choose ref or selector");
    if (!target && (contains("click fill select", method) ||
                    (eq(method, "scroll") && !has(args, "x") && !has(args, "y"))))
        return g_strdup("Supply ref or selector, or coordinates for scroll");
    if (has(args, "action") && !contains("move click", str(args, "action")))
        return g_strdup("Choose move or click");
    if (has(args, "key") &&
        !contains("Enter Escape Tab BackSpace Delete Left Right Up Down space", str(args, "key")))
        return g_strdup("Unsupported key");
    return NULL;
}

JsonObject *profile_request(const char *path, const char *method, JsonObject *args) {
    g_autofree char *invalid = validate(method, args);
    if (invalid) return failure(invalid);
    g_autoptr(JsonObject) call = json_object_new();
    setstr(call, "method", method);
    setobj(call, "params", json_object_ref(args));
    g_autofree char *json = encode(call);
    g_autofree char *wire = g_strconcat(json, "\n", NULL);
    if (strlen(wire) > REQUEST_LIMIT) return failure("Request exceeds 128 KiB");

    g_autoptr(GSocketAddress) addr = g_unix_socket_address_new(path);
    g_autoptr(GSocketClient) client = g_socket_client_new();
    g_socket_client_set_timeout(client, 30);
    g_autoptr(GError) err = NULL;
    g_autoptr(GSocketConnection) conn =
        g_socket_client_connect(client, G_SOCKET_CONNECTABLE(addr), NULL, &err);
    if (!conn) return failure("Cannot reach this profile. Start haxbrowser with the same --profile.");
    GIOStream *io = G_IO_STREAM(conn);
    if (!g_output_stream_write_all(g_io_stream_get_output_stream(io), wire, strlen(wire), NULL, NULL,
                                   &err))
        return failure(err->message);
    g_autoptr(GString) buf = g_string_new(NULL);
    while (buf->len <= RESPONSE_LIMIT) {
        char chunk[8192];
        gssize n =
            g_input_stream_read(g_io_stream_get_input_stream(io), chunk, sizeof chunk, NULL, &err);
        if (n < 0) return failure(err->message);
        if (n == 0) break;
        g_string_append_len(buf, chunk, n);
        if (chunk[n - 1] == '\n') {
            JsonObject *result = parse_object(buf->str);
            if (result) return result;
            break;
        }
    }
    return failure("Incomplete or invalid reply. Check the tab before retrying.");
}
