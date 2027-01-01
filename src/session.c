// SPDX-License-Identifier: GPL-3.0-or-later
#include "platform.h"
#include <glib/gstdio.h>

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
        session_collect(state, tabs, history);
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
