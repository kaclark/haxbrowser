// SPDX-License-Identifier: GPL-3.0-or-later
#include "platform.h"

static GHashTable *macros;
static GPtrArray *recording;
static char *reg;
static guint depth;

static void execute(const char *line, int count) {
    if (!*line || browser.quitting || !current_tab()) return;
    g_auto(GStrv) pair = g_strsplit(line, " ", 2);
    const char *cmd = pair[0], *arg = pair[1] ? pair[1] : "";
    const char *replacement = alias(cmd);
    if (*replacement) {
        g_autofree char *resolved = g_strconcat(replacement, *arg ? " " : "", arg, NULL);
        dispatch_command(resolved, count, FALSE);
        return;
    }
    if (!eq(cmd, "macro-record") && !eq(cmd, "macro-run")) {
        execute_action(line, count);
        return;
    }
    if (!macros)
        macros = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)g_ptr_array_unref);
    if (eq(cmd, "macro-record") && recording) {
        g_hash_table_replace(macros, g_steal_pointer(&reg), g_steal_pointer(&recording));
        notice("Macro saved");
    } else if (!*arg) {
        choose_register(cmd);
        notice("Choose register");
    } else if (eq(cmd, "macro-record")) {
        reg = g_strdup(arg);
        recording = g_ptr_array_new_with_free_func(g_free);
        notice("Recording %s · q to stop", arg);
    } else {
        GPtrArray *saved = g_hash_table_lookup(macros, arg);
        if (!saved || !saved->len) {
            notice("Empty macro");
            return;
        }
        // A command may redefine the register while it is playing.
        g_autoptr(GPtrArray) body = g_ptr_array_ref(saved);
        for (int i = 0; i < MAX(1, count) && !browser.quitting && current_tab(); i++)
            for (guint j = 0; j < body->len; j++)
                dispatch_command(g_ptr_array_index(body, j), 0, FALSE);
    }
}

void dispatch_command(const char *line, int count, gboolean normal) {
    if (!*line || browser.quitting || !current_tab()) return;
    if (depth >= 16) {
        notice("Recursive command stopped");
        return;
    }
    g_autofree char *copy = g_strdup(line);
    if (!depth && normal && !g_str_has_prefix(line, "macro-") && !g_str_has_prefix(line, "cmd-repeat") &&
        !g_str_has_prefix(line, "cmd-set-text")) {
        if (recording) g_ptr_array_add(recording, g_strdup(copy));
        remember_action(copy);
    }
    depth++;
    if (g_str_has_prefix(copy, "bind ") || g_str_has_prefix(copy, "jseval ") ||
        g_str_has_prefix(copy, "spawn ") || g_str_has_prefix(copy, "open ") ||
        g_str_has_prefix(copy, "set aliases."))
        execute(copy, count);
    else {
        g_auto(GStrv) parts = g_strsplit(copy, ";;", -1);
        for (int i = 0; parts[i] && !browser.quitting && current_tab(); i++)
            execute(g_strstrip(parts[i]), count);
    }
    depth--;
}
