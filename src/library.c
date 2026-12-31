// SPDX-License-Identifier: GPL-3.0-or-later
#include "browser.h"
#include <sqlite3.h>
#include <glib/gstdio.h>

static sqlite3 *db;
static sqlite3_stmt *prepare(const char *sql) {
    sqlite3_stmt *s = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &s, NULL) != SQLITE_OK)
        g_error("Profile database: %s", sqlite3_errmsg(db));
    return s;
}
static gboolean change(const char *sql, const char *url, const char *title) {
    sqlite3_stmt *s = prepare(sql);
    if (url) sqlite3_bind_text(s, 1, url, -1, SQLITE_TRANSIENT);
    if (title) sqlite3_bind_text(s, 2, title, -1, SQLITE_TRANSIENT);
    gboolean ok = sqlite3_step(s) == SQLITE_DONE;
    if (!ok) notice("Database error: %s", sqlite3_errmsg(db));
    sqlite3_finalize(s);
    return ok && sqlite3_changes(db) > 0;
}

void library_init(void) {
    g_autofree char *file = g_build_filename(browser.dir, "library.sqlite", NULL);
    if (sqlite3_open(browser.private_mode ? ":memory:" : file, &db) != SQLITE_OK)
        g_error("Could not open library: %s", sqlite3_errmsg(db));
    sqlite3_busy_timeout(db, 1000);
    const char *sql = "CREATE TABLE IF NOT EXISTS history(url TEXT PRIMARY KEY,title TEXT,visited "
                      "INTEGER,hits INTEGER);"
                      "CREATE INDEX IF NOT EXISTS recent ON history(visited);"
                      "CREATE TABLE IF NOT EXISTS bookmarks(url TEXT PRIMARY KEY,title TEXT);"
                      "CREATE TABLE IF NOT EXISTS quickmarks(url TEXT,title TEXT PRIMARY KEY);";
    if (sqlite3_exec(db, sql, NULL, NULL, NULL) != SQLITE_OK)
        g_error("Could not initialize library: %s", sqlite3_errmsg(db));
    g_autofree char *legacy = g_build_filename(browser.dir, "quickmarks", NULL);
    g_autoptr(GKeyFile) marks = g_key_file_new();
    if (!browser.private_mode && g_key_file_load_from_file(marks, legacy, 0, NULL)) {
        g_auto(GStrv) keys = g_key_file_get_keys(marks, "marks", NULL, NULL);
        for (int i = 0; keys && keys[i]; i++) {
            g_autofree char *url = g_key_file_get_string(marks, "marks", keys[i], NULL);
            if (url && web_url(url))
                change("INSERT OR IGNORE INTO quickmarks VALUES(?,?)", url, keys[i]);
        }
        g_autofree char *backup = g_strconcat(legacy, ".bak", NULL);
        g_rename(legacy, backup);
    }
}

void visit(Tab *t) {
    if (!web_url(uri(t)) || t->load_error || browser.private_mode) return;
    const char *title = webkit_web_view_get_title(t->view);
    change("INSERT INTO history VALUES(?,?,unixepoch(),1) ON CONFLICT(url) DO UPDATE SET "
           "title=excluded.title,visited=excluded.visited,hits=hits+1",
           uri(t), title ? title : "");
}

JsonObject *library_query(const char *kind, const char *text, int offset) {
    gboolean history = eq(kind, "history");
    const char *table = history ? "history" : eq(kind, "bookmarks") ? "bookmarks" : "quickmarks";
    g_autofree char *sql = g_strdup_printf(
        "SELECT url,title%s FROM %s WHERE instr(lower(url),lower(?1)) OR instr(lower(title),lower(?1)) "
        "ORDER BY %s rowid DESC LIMIT 100 OFFSET ?2",
        history ? ",visited,hits" : "", table, history ? "visited DESC," : "");
    sqlite3_stmt *s = prepare(sql);
    sqlite3_bind_text(s, 1, text, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(s, 2, offset);
    JsonObject *result = json_object_new();
    JsonArray *items = json_array_new();
    setarr(result, "items", items);
    while (sqlite3_step(s) == SQLITE_ROW) {
        JsonObject *row = json_object_new();
        setstr(row, "url", (const char *)sqlite3_column_text(s, 0));
        setstr(row, "title", (const char *)sqlite3_column_text(s, 1));
        if (history) {
            setint(row, "visited", sqlite3_column_int64(s, 2));
            setint(row, "visits", sqlite3_column_int(s, 3));
        }
        json_array_add_object_element(items, row);
    }
    sqlite3_finalize(s);
    return result;
}

void library_complete(const char *cmd, const char *query) {
    const char *kinds[] = {"quickmarks", "bookmarks", "history"};
    for (int k = 0; k < 3; k++) {
        if (g_str_has_prefix(cmd, "quickmark-") && k != 0) continue;
        if (g_str_has_prefix(cmd, "bookmark-") && k != 1) continue;
        g_autoptr(JsonObject) result = library_query(kinds[k], query, 0);
        JsonArray *items = json_object_get_array_member(result, "items");
        for (guint i = 0; i < json_array_get_length(items); i++) {
            JsonObject *row = json_array_get_object_element(items, i);
            gboolean by_name = !k && g_str_has_prefix(cmd, "quickmark-");
            suggest(str(row, by_name ? "title" : "url"), str(row, by_name ? "url" : "title"));
        }
    }
}

static void listing(const char *kind, const char *text, GString *html) {
    g_autoptr(JsonObject) result = library_query(kind, text, 0);
    JsonArray *items = json_object_get_array_member(result, "items");
    g_string_append_printf(html, "<h2>%s</h2>", kind);
    for (guint i = 0; i < json_array_get_length(items); i++) {
        JsonObject *row = json_array_get_object_element(items, i);
        const char *url = str(row, "url");
        if (!web_url(url)) continue;
        g_autofree char *link =
            g_markup_printf_escaped("<p><a href=\"%s\">%s</a><br><small>%s</small></p>", url,
                                    *str(row, "title") ? str(row, "title") : url, url);
        g_string_append(html, link);
    }
    if (!json_array_get_length(items)) g_string_append(html, "<p>No matching pages</p>");
}

gboolean library_command(const char *cmd, const char *args, gboolean fresh) {
    if (eq(cmd, "history") || eq(cmd, "bookmark-list")) {
        g_autoptr(GString) html = g_string_new("");
        if (eq(cmd, "history"))
            listing("history", args, html);
        else {
            if (eq(args, "--jump")) args = "";
            listing("quickmarks", args, html);
            listing("bookmarks", args, html);
        }
        show_page(eq(cmd, "history") ? "History" : "Bookmarks", html->str);
    } else if (eq(cmd, "history-clear")) {
        change("DELETE FROM history", NULL, NULL);
        notice("Cleared browsing history");
    } else if (eq(cmd, "bookmark-add") || eq(cmd, "quickmark-add") || eq(cmd, "quickmark-save")) {
        gboolean mark = cmd[0] == 'q';
        gboolean toggle = eq(args, "--toggle") || eq(args, "-t");
        const char *url = uri(current_tab());
        const char *name = webkit_web_view_get_title(current_tab()->view);
        g_auto(GStrv) parts = g_strsplit(args, " ", 2);
        if (eq(cmd, "quickmark-save"))
            name = args;
        else if (*args && !toggle) {
            url = parts[0];
            name = parts[1];
        }
        if (!web_url(url)) {
            notice("Expected an HTTP(S) page");
            return TRUE;
        }
        if (mark && (!name || !*name)) {
            prompt(":quickmark-save ");
            return TRUE;
        }
        if (toggle && change("DELETE FROM bookmarks WHERE url=?", url, NULL))
            notice("Bookmark removed");
        else if (change(mark ? "INSERT OR REPLACE INTO quickmarks VALUES(?,?)"
                             : "INSERT OR REPLACE INTO bookmarks VALUES(?,?)",
                        url, name ? name : url))
            notice("%s saved", mark ? "Quickmark" : "Bookmark");
    } else if (eq(cmd, "quickmark-del") || eq(cmd, "bookmark-del")) {
        gboolean ok = change(cmd[0] == 'q' ? "DELETE FROM quickmarks WHERE title=?"
                                           : "DELETE FROM bookmarks WHERE url=?",
                             *args ? args : uri(current_tab()), NULL);
        notice("%s", ok ? "Removed" : "No match");
    } else if (eq(cmd, "quickmark-load") || eq(cmd, "bookmark-load")) {
        gboolean mark = cmd[0] == 'q';
        sqlite3_stmt *s = prepare(mark ? "SELECT url FROM quickmarks WHERE title=?"
                                       : "SELECT url FROM bookmarks WHERE url=?1 OR title=?1");
        sqlite3_bind_text(s, 1, args, -1, SQLITE_TRANSIENT);
        if (sqlite3_step(s) == SQLITE_ROW)
            open_input((const char *)sqlite3_column_text(s, 0), fresh);
        else
            notice("No matching %s", mark ? "quickmark" : "bookmark");
        sqlite3_finalize(s);
    } else if (eq(cmd, "bookmarks-reload") || eq(cmd, "quickmarks-reload")) {
        sqlite3_db_release_memory(db);
        notice("Library refreshed");
    } else
        return FALSE;
    return TRUE;
}

JsonObject *save_tab(Tab *t, gboolean history) {
    JsonObject *state = json_object_new();
    setstr(state, "url", web_url(uri(t)) ? uri(t) : "");
    setbool(state, "pinned", t->pinned);
    setbool(state, "muted", webkit_web_view_get_is_muted(t->view));
    json_object_set_double_member(state, "zoom", webkit_web_view_get_zoom_level(t->view));
    if (history && web_url(uri(t))) {
        WebKitWebViewSessionState *session_state = webkit_web_view_get_session_state(t->view);
        g_autoptr(GBytes) data = webkit_web_view_session_state_serialize(session_state);
        webkit_web_view_session_state_unref(session_state);
        if (data) {
            g_autofree char *b64 = g_base64_encode(g_bytes_get_data(data, NULL), g_bytes_get_size(data));
            setstr(state, "history", b64);
        }
    }
    return state;
}

Tab *restore_tab(JsonObject *state) {
    const char *url = str(state, "url");
    Tab *t = new_tab(NULL, NULL);
    t->pinned = json_object_get_boolean_member_with_default(state, "pinned", FALSE);
    webkit_web_view_set_is_muted(t->view,
                                 json_object_get_boolean_member_with_default(state, "muted", FALSE));
    double zoom = json_object_get_double_member_with_default(state, "zoom", 1);
    webkit_web_view_set_zoom_level(t->view, CLAMP(zoom, .25, 5));
    tab_update(t);
    if (*str(state, "history") && web_url(url)) {
        gsize len = 0;
        guchar *bytes = g_base64_decode(str(state, "history"), &len);
        g_autoptr(GBytes) data = g_bytes_new_take(bytes, len);
        WebKitWebViewSessionState *stored = webkit_web_view_session_state_new(data);
        if (stored) {
            webkit_web_view_restore_session_state(t->view, stored);
            webkit_web_view_session_state_unref(stored);
            WebKitBackForwardListItem *item = webkit_back_forward_list_get_current_item(
                webkit_web_view_get_back_forward_list(t->view));
            if (item && web_url(webkit_back_forward_list_item_get_uri(item))) {
                webkit_web_view_go_to_back_forward_list_item(t->view, item);
                return t;
            }
        }
    }
    load_url(t, web_url(url) ? url : "");
    return t;
}

gboolean session(const char *operation, const char *name, gboolean history) {
    if (browser.private_mode) {
        notice("Sessions disabled in private mode");
        return FALSE;
    }
    if (!*name) name = setting("session.default_name");
    if (!*name || strpbrk(name, "/\\\n") || name[0] == '.') {
        notice("Invalid session name");
        return FALSE;
    }
    g_autofree char *dir = g_build_filename(browser.dir, "sessions", NULL);
    g_mkdir_with_parents(dir, 0700);
    g_autofree char *path = g_build_filename(dir, name, NULL);
    if (eq(operation, "session-list")) {
        g_autoptr(GDir) folder = g_dir_open(dir, 0, NULL);
        g_autoptr(GString) names = g_string_new(NULL);
        const char *entry;
        while (folder && (entry = g_dir_read_name(folder)))
            g_string_append_printf(names, "%s\n", entry);
        show_text("Sessions", names->str);
        return TRUE;
    }
    if (eq(operation, "session-delete")) {
        gboolean ok = !g_unlink(path);
        notice("%s", ok ? "Session removed" : "Cannot remove session");
        return ok;
    }
    if (eq(operation, "session-save")) {
        g_autoptr(JsonObject) state = json_object_new();
        JsonArray *tabs = json_array_new();
        setarr(state, "tabs", tabs);
        for (GList *it = browser.windows; it; it = it->next) {
            Window *window = it->data;
            GtkNotebook *nb = GTK_NOTEBOOK(window->book);
            for (int i = 0; i < gtk_notebook_get_n_pages(nb); i++) {
                Tab *t = g_object_get_data(G_OBJECT(gtk_notebook_get_nth_page(nb, i)), "tab");
                if (t->pwa) continue; // App launchers have a separate lifecycle.
                JsonObject *item = save_tab(t, history);
                setint(item, "window", window->id);
                setbool(item, "selected", i == gtk_notebook_get_current_page(nb));
                if (t == current_tab()) setint(state, "active", json_array_get_length(tabs));
                json_array_add_object_element(tabs, item);
            }
        }
        if (!json_array_get_length(tabs)) {
            notice("No browser tabs to save");
            return FALSE;
        }
        g_autofree char *text = encode(state);
        gboolean ok = g_file_set_contents(path, text, -1, NULL);
        notice("%s", ok ? "Saved session" : "Cannot write session");
        return ok;
    }
    g_autofree char *text = NULL;
    if (!g_file_get_contents(path, &text, NULL, NULL)) {
        g_autofree char *legacy = g_build_filename(browser.dir, "session", NULL);
        if (eq(name, "default") && g_file_get_contents(legacy, &text, NULL, NULL)) {
            g_auto(GStrv) urls = g_strsplit(text, "\n", -1);
            for (int i = 0; urls[i]; i++)
                if (web_url(urls[i])) new_tab(urls[i], NULL);
            return TRUE;
        }
        notice("Session not found");
        return FALSE;
    }
    g_autoptr(JsonObject) state = parse_object(text);
    if (!state || !has(state, "tabs") || !JSON_NODE_HOLDS_ARRAY(member(state, "tabs"))) {
        notice("Invalid session");
        return FALSE;
    }
    JsonArray *tabs = json_object_get_array_member(state, "tabs");
    Tab *active = NULL, *selected = NULL;
    int last_group = -1;
    for (guint i = 0; i < json_array_get_length(tabs); i++) {
        JsonNode *node = json_array_get_element(tabs, i);
        if (!JSON_NODE_HOLDS_OBJECT(node)) continue;
        JsonObject *item = json_node_get_object(node);
        int group = getint(item, "window", 0);
        if (last_group != -1 && group != last_group) {
            if (selected) focus_tab(selected);
            new_window();
            selected = NULL;
        }
        last_group = group;
        Tab *tab = restore_tab(item);
        if (json_object_get_boolean_member_with_default(item, "selected", FALSE)) selected = tab;
        if (i == getint(state, "active", 0)) active = tab;
    }
    if (selected) focus_tab(selected);
    if (active) focus_tab(active);
    return TRUE;
}
