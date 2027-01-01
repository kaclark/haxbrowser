// SPDX-License-Identifier: GPL-3.0-or-later
#define _GNU_SOURCE
#include "browser.h"
#include <glib/gstdio.h>
#include <unistd.h>

static const char *modes[] = {"normal", "insert", "command", "hint", "caret", "passthrough", "register"};
static char **help;
static GQueue history;
static GHashTable *macros;
static GString *recording;
static char *reg;
static guint depth;
static char *killed;
static void execute(const char *line, int count);

void commands_init(void) {
    g_autofree char *text = resource("/hax/commands.tsv");
    help = g_strsplit(text, "\n", -1);
    macros = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
}

static const char *entry_text(void) {
    return gtk_entry_get_text(GTK_ENTRY(app.entry));
}
static void replace_entry(const char *value) {
    app.filling = TRUE;
    gtk_entry_set_text(GTK_ENTRY(app.entry), value);
    gtk_editable_set_position(GTK_EDITABLE(app.entry), -1);
    app.filling = FALSE;
}

typedef struct {
    char *text, *detail;
} Suggestion;
static void free_suggestion(gpointer data) {
    Suggestion *s = data;
    g_free(s->text);
    g_free(s->detail);
    g_free(s);
}
static char *completion_prefix;
void suggest(const char *value, const char *detail) {
    if (!*value || strpbrk(value, "\r\n")) return;
    Suggestion *s = g_new0(Suggestion, 1);
    s->text = g_strconcat(completion_prefix, value, NULL);
    s->detail = g_strdup(detail ? detail : "");
    g_strdelimit(s->detail, "\n\t\r", ' ');
    g_ptr_array_add(app.suggestions, s);
}
static void render(void) {
    if (!app.suggestions->len || app.mode != COMMAND || eq(setting("completion.show"), "never")) {
        gtk_widget_hide(app.completion);
        return;
    }
    g_autoptr(GString) lines = g_string_new(NULL);
    int start = MAX(0, app.index - 4);
    for (int i = start; i < MIN((int)app.suggestions->len, start + 6); i++) {
        Suggestion *s = app.suggestions->pdata[i];
        g_autofree char *row =
            g_markup_printf_escaped("%s%s   <span foreground='#859aab'>%s</span>",
                                    i == app.index ? "▸  " : "   ", s->text, s->detail);
        if (i > start) g_string_append_c(lines, '\n');
        if (i == app.index)
            g_string_append_printf(lines, "<span foreground='#71e8bf'>%s</span>", row);
        else
            g_string_append(lines, row);
    }
    gtk_label_set_markup(GTK_LABEL(app.completion), lines->str);
    gtk_widget_show(app.completion);
}
static void find_text(const char *line) {
    WebKitFindController *find = webkit_web_view_get_find_controller(current_tab()->view);
    if (!line[1]) {
        webkit_find_controller_search_finish(find);
        return;
    }
    const char *ignore = setting("search.ignore_case");
    guint options = enabled("search.wrap") ? WEBKIT_FIND_OPTIONS_WRAP_AROUND : 0;
    if (eq(ignore, "always") ||
        (eq(ignore, "smart") && !strpbrk(line + 1, "ABCDEFGHIJKLMNOPQRSTUVWXYZ")))
        options |= WEBKIT_FIND_OPTIONS_CASE_INSENSITIVE;
    if (*line == '?') options |= WEBKIT_FIND_OPTIONS_BACKWARDS;
    webkit_find_controller_search(find, line + 1, options, 10000);
}
static void edited(GtkEditable *entry, Window *owner) {
    (void)entry;
    if (win != owner || app.filling || app.mode != COMMAND) return;
    app.index = -1;
    app.hist_index = -1;
    g_ptr_array_set_size(app.suggestions, 0);
    const char *line = entry_text();
    if (*line == '/' || *line == '?') {
        if (enabled("search.incremental")) find_text(line);
    } else if (*line == ':' && (int)strlen(line + 1) >= atoi(setting("completion.min_chars"))) {
        g_auto(GStrv) parts = g_strsplit(line + 1, " ", 2);
        if (!parts[0] || !parts[1]) {
            completion_prefix = ":";
            for (int i = 1; help[i]; i++) {
                g_auto(GStrv) pieces = g_strsplit(help[i], "\t", 2);
                if (pieces[0] && g_str_has_prefix(pieces[0], line + 1)) suggest(pieces[0], pieces[1]);
            }
        } else {
            const char *cmd = parts[0], *query = parts[1];
            while (query[0] == '-' && strchr(query, ' '))
                query = strchr(query, ' ') + 1;
            g_autofree char *prefix = g_strndup(line, strlen(line) - strlen(query));
            completion_prefix = prefix;
            if (eq(cmd, "set") || eq(cmd, "config-cycle") || eq(cmd, "config-unset"))
                settings_complete(query);
            else if (eq(cmd, "app-open") || eq(cmd, "app-remove"))
                pwa_complete(query);
            else if (eq(cmd, "tab-select") || eq(cmd, "tab-focus")) {
                for (int i = 0; i < gtk_notebook_get_n_pages(book()); i++) {
                    Tab *t = at(i);
                    const char *name = webkit_web_view_get_title(t->view);
                    g_autofree char *id = g_strdup_printf("%d", i + 1);
                    if (strstr(uri(t), query) || (name && strstr(name, query)) || strstr(id, query))
                        suggest(id, name ? name : uri(t));
                }
            } else if (g_str_has_prefix(cmd, "session-")) {
                g_autofree char *dir = g_build_filename(browser.dir, "sessions", NULL);
                g_autoptr(GDir) folder = g_dir_open(dir, 0, NULL);
                const char *name;
                while (folder && (name = g_dir_read_name(folder)))
                    if (strstr(name, query)) suggest(name, "session");
            } else if (eq(cmd, "open") || eq(cmd, "o") || eq(cmd, "tabopen") ||
                       g_str_has_prefix(cmd, "bookmark-") || g_str_has_prefix(cmd, "quickmark-"))
                library_complete(cmd, query);
        }
        completion_prefix = NULL;
    }
    render();
}
static void entered(GtkEntry *entry, Window *owner) {
    (void)entry;
    if (owner != win || app.mode != COMMAND) return;
    if (app.index < 0 && enabled("completion.use_best_match") && app.suggestions->len &&
        !g_str_has_prefix(entry_text(), ":app-remove ") && !g_str_has_prefix(entry_text(), ":app-open "))
        replace_entry(((Suggestion *)app.suggestions->pdata[0])->text);
    g_autofree char *line = g_strdup(entry_text());
    if (*line && g_strcmp0(line, g_queue_peek_head(&history))) {
        g_queue_push_head(&history, g_strdup(line));
        while (history.length && (int)history.length > atoi(setting("completion.cmd_history_max_items")))
            g_free(g_queue_pop_tail(&history));
    }
    mode(NORMAL);
    focus_tab(current_tab());
    command(line);
}
void commands_attach(void) {
    app.suggestions = g_ptr_array_new_with_free_func(free_suggestion);
    g_signal_connect(app.entry, "activate", G_CALLBACK(entered), win);
    g_signal_connect(app.entry, "changed", G_CALLBACK(edited), win);
}

static void edit_action(const char *cmd, const char *args) {
    GtkEditable *e = GTK_EDITABLE(app.entry);
    if (eq(cmd, "command-accept")) {
        entered(GTK_ENTRY(e), win);
        return;
    }
    if (eq(cmd, "cmd-edit")) {
        extension_command(cmd, entry_text());
        return;
    }
    if (eq(cmd, "completion-item-focus") && app.suggestions->len &&
        (!strstr(args, "--history") || app.index >= 0)) {
        int n = app.suggestions->len;
        int d = strstr(args, "prev") ? -1 : 1;
        if (strstr(args, "page") || strstr(args, "category")) d *= MIN(n, 6);
        app.index = app.index < 0 ? (d < 0 ? n - 1 : 0) : (app.index + n + d) % n;
        replace_entry(((Suggestion *)app.suggestions->pdata[app.index])->text);
        render();
    } else if (g_str_has_prefix(cmd, "command-history-") || strstr(args, "--history")) {
        if (app.hist_index < 0) {
            g_free(app.draft);
            app.draft = g_strdup(entry_text());
        }
        int d = strstr(cmd, "prev") || strstr(args, "prev") ? 1 : -1;
        app.hist_index = CLAMP(app.hist_index + d, -1, (int)history.length - 1);
        replace_entry(app.hist_index < 0 ? app.draft : g_queue_peek_nth(&history, app.hist_index));
        gtk_widget_hide(app.completion);
    } else if (eq(cmd, "completion-item-yank")) {
        gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), entry_text(), -1);
    } else if (eq(cmd, "completion-item-del") && app.index >= 0) {
        g_ptr_array_remove_index(app.suggestions, app.index);
        app.index = -1;
        render();
    } else if (g_str_has_prefix(cmd, "rl-")) {
        int p = gtk_editable_get_position(e), end = g_utf8_strlen(entry_text(), -1);
        int d = strstr(cmd, "backward") || strstr(cmd, "rubout") ? -1 : 1;
        if (eq(cmd, "rl-yank") && killed) {
            gtk_editable_insert_text(e, killed, -1, &p);
            gtk_editable_set_position(e, p);
        } else if (eq(cmd, "rl-beginning-of-line"))
            gtk_editable_set_position(e, MIN(1, end));
        else if (eq(cmd, "rl-end-of-line"))
            gtk_editable_set_position(e, end);
        else if (eq(cmd, "rl-kill-line") || eq(cmd, "rl-unix-line-discard")) {
            int a = eq(cmd, "rl-kill-line") ? p : MIN(1, p), b = eq(cmd, "rl-kill-line") ? end : p;
            g_free(killed);
            killed = gtk_editable_get_chars(e, a, b);
            gtk_editable_delete_text(e, a, b);
        } else if (strstr(cmd, "char") && !strstr(cmd, "delete"))
            gtk_editable_set_position(e, CLAMP(p + d, 0, end));
        else if (strstr(cmd, "kill") || strstr(cmd, "rubout") || strstr(cmd, "delete"))
            g_signal_emit_by_name(app.entry, "delete-from-cursor",
                                  strstr(cmd, "char") ? GTK_DELETE_CHARS : GTK_DELETE_WORD_ENDS, d);
        else
            g_signal_emit_by_name(app.entry, "move-cursor", GTK_MOVEMENT_WORDS, d, FALSE);
    }
}

static void page(const char *op, const char *arg, int count) {
    g_autoptr(JsonObject) o = json_object_new();
    setstr(o, "cmd", arg);
    setint(o, "count", count);
    if (eq(op, "hint")) {
        setstr(o, "prefix", app.prefix);
        setstr(o, "chars", eq(setting("hints.mode"), "number") ? "0123456789" : setting("hints.chars"));
        setbool(o, "upper", enabled("hints.uppercase"));
        setbool(o, "scatter", enabled("hints.scatter"));
        setint(o, "width", CLAMP(atoi(setting("hints.min_chars")), 1, 6));
        setstr(o, "bg", setting("colors.hints.bg"));
        setstr(o, "fg", setting("colors.hints.fg"));
    }
    g_autofree char *params = encode(o);
    g_autofree char *js = g_strdup_printf("hax('%s',%s)", op, params);
    script(current_tab(), js);
}

static void exit_mode(void) {
    if (app.mode != HINT && app.mode != CARET) script(current_tab(), "hax('clear')");
    mode(NORMAL);
    focus_tab(current_tab());
    webkit_find_controller_search_finish(webkit_web_view_get_find_controller(current_tab()->view));
    refresh();
}

static gboolean reset_keys(gpointer data) {
    Window *w = data;
    w->reset = 0;
    w->prefix[0] = 0;
    w->count = 0;
    if (w == win) refresh();
    return G_SOURCE_REMOVE;
}
static char *key_string(GdkEventKey *event) {
    guint key = event->keyval;
    gboolean ctrl = event->state & GDK_CONTROL_MASK, alt = event->state & GDK_MOD1_MASK;
    gunichar ch = gdk_keyval_to_unicode(key);
    if (ch > 32 && !ctrl && !alt && g_unichar_isprint(ch)) {
        char buf[8] = {0};
        g_unichar_to_utf8(ch, buf);
        return g_strdup(buf);
    }
    const char *name = gdk_keyval_name(key);
    if (key == GDK_KEY_ISO_Left_Tab) name = "Tab";
    if (key == GDK_KEY_Page_Down) name = "PgDown";
    if (key == GDK_KEY_Page_Up) name = "PgUp";
    if (key == GDK_KEY_Insert) name = "Ins";
    return g_strdup_printf("<%s%s%s%s>", ctrl ? "Ctrl-" : "", alt ? "Alt-" : "",
                           (event->state & GDK_SHIFT_MASK) ? "Shift-" : "", name ? name : "");
}

gboolean keypress(GtkWidget *widget, GdkEventKey *event, Window *owner) {
    (void)widget;
    win = owner;
    if (!current_tab() || event->is_modifier || event->state & GDK_SUPER_MASK) return FALSE;
    if (event->keyval == GDK_KEY_F8) {
        toggle_agent();
        return TRUE;
    }
    if (event->keyval == GDK_KEY_Escape && (app.mode != PASS || event->state & GDK_SHIFT_MASK)) {
        if (app.mode == INSERT && event->state & GDK_SHIFT_MASK) return FALSE;
        exit_mode();
        if (app.fullscreen) {
            gtk_window_unfullscreen(GTK_WINDOW(app.window));
            app.fullscreen = FALSE;
        }
        return TRUE;
    }
    g_autofree char *key = key_string(event);
    if (app.mode == REGISTER) {
        g_autofree char *line = g_strconcat(app.reg_action, " ", key, NULL);
        mode(NORMAL);
        command(line);
        return TRUE;
    }
    if (app.mode == HINT && key[0] != '<') {
        if (!g_ascii_isalnum(key[0]) || strlen(app.prefix) + strlen(key) >= sizeof app.prefix)
            mode(NORMAL);
        else {
            g_strlcat(app.prefix, key, sizeof app.prefix);
            page("hint", app.hint, 1);
        }
        return TRUE;
    }
    if (app.reset) {
        g_source_remove(app.reset);
        app.reset = 0;
    }
    if ((app.mode == NORMAL || app.mode == CARET) && !*app.prefix && enabled("input.match_counts") &&
        g_ascii_isdigit(*key) && (*key != '0' || app.count)) {
        app.count = MIN(app.count * 10 + *key - '0', 9999);
        notice("%u", app.count);
        return TRUE;
    }
    gboolean partial = FALSE, had_prefix = *app.prefix != 0;
    g_strlcat(app.prefix, key, sizeof app.prefix);
    const char *cmd = binding(modes[app.mode], app.prefix, &partial);
    if (partial) {
        int delay = atoi(setting("input.partial_timeout"));
        if (delay > 0) app.reset = g_timeout_add(delay, reset_keys, win);
        status(app.prefix);
        return TRUE;
    }
    int count = app.count;
    app.prefix[0] = 0;
    app.count = 0;
    if (!cmd) return had_prefix;
    if (app.mode == COMMAND && eq(cmd, "command-accept"))
        entered(GTK_ENTRY(app.entry), owner);
    else
        run_command(cmd, count);
    return TRUE;
}

static char *expand(const char *line) {
    g_autoptr(GString) result = g_string_new(NULL);
    Tab *t = current_tab();
    const char *url = uri(t);
    g_autoptr(GUri) parsed = g_uri_parse(url, G_URI_FLAGS_ENCODED, NULL);
    for (const char *c = line; *c;) {
        const char *end = *c == '{' ? strchr(c, '}') : NULL;
        if (!end) {
            g_string_append_c(result, *c++);
            continue;
        }
        g_autofree char *key = g_strndup(c + 1, end - c - 1);
        const char *v = NULL;
        g_autofree char *owned = NULL;
        if (eq(key, "url") || eq(key, "url:yank") || eq(key, "url:pretty"))
            v = url;
        else if (eq(key, "title"))
            v = webkit_web_view_get_title(t->view);
        else if (eq(key, "clipboard") || eq(key, "primary")) {
            owned = gtk_clipboard_wait_for_text(gtk_clipboard_get(
                eq(key, "clipboard") ? GDK_SELECTION_CLIPBOARD : GDK_SELECTION_PRIMARY));
            v = owned;
        } else if (parsed && (eq(key, "url:host") || eq(key, "url:domain")))
            v = g_uri_get_host(parsed);
        else if (parsed && eq(key, "url:scheme"))
            v = g_uri_get_scheme(parsed);
        else if (parsed && eq(key, "url:path"))
            v = g_uri_get_path(parsed);
        else if (parsed && eq(key, "url:query"))
            v = g_uri_get_query(parsed);
        else if (parsed && eq(key, "url:port")) {
            owned = g_strdup_printf("%d", g_uri_get_port(parsed));
            v = owned;
        } else {
            g_string_append_len(result, c, end - c + 1);
            c = end + 1;
            continue;
        }
        if (v) {
            if (g_str_has_prefix(line, "spawn ")) {
                g_autofree char *quoted = g_shell_quote(v);
                g_string_append(result, quoted);
            } else
                g_string_append(result, v);
        }
        c = end + 1;
    }
    return g_string_free(g_steal_pointer(&result), FALSE);
}

void command(const char *line) {
    run_command(line, 0);
}
void run_command(const char *line, int count) {
    if (!win || browser.quitting) return;
    if (depth >= 16) {
        notice("Recursive command stopped");
        return;
    }
    if (*line == ':') line++;
    if (*line == '/' || *line == '?') {
        find_text(line);
        return;
    }
    if (!*line) return;
    g_autofree char *copy = g_strdup(line);
    if (!depth && !g_str_has_prefix(line, "macro-") && !g_str_has_prefix(line, "cmd-repeat") &&
        !g_str_has_prefix(line, "cmd-set-text") && app.mode == NORMAL) {
        if (recording) g_string_append_printf(recording, "%s%s", recording->len ? " ;; " : "", line);
        g_free(app.last);
        app.last = g_strdup(copy);
    }
    depth++;
    if (g_str_has_prefix(copy, "bind ") || g_str_has_prefix(copy, "jseval ") ||
        g_str_has_prefix(copy, "spawn ") || g_str_has_prefix(copy, "open ") ||
        g_str_has_prefix(copy, "set aliases."))
        execute(copy, count);
    else {
        g_auto(GStrv) parts = g_strsplit(copy, ";;", -1);
        for (int i = 0; parts[i] && win && !browser.quitting; i++)
            execute(g_strstrip(parts[i]), count);
    }
    depth--;
}

static void cycle(int delta) {
    int n = gtk_notebook_get_n_pages(book());
    int i = gtk_notebook_get_current_page(book());
    if (!enabled("tabs.wrap") && (i + delta < 0 || i + delta >= n)) return;
    focus_tab(at((i + delta % n + n) % n));
}
static void tab_command(const char *cmd, const char *arg, int count) {
    int n = gtk_notebook_get_n_pages(book()), i = gtk_notebook_get_current_page(book());
    Tab *t = current_tab();
    if (eq(cmd, "tab-next"))
        cycle(MAX(1, count));
    else if (eq(cmd, "tab-prev"))
        cycle(-MAX(1, count));
    else if (eq(cmd, "tab-focus") || eq(cmd, "tab-select")) {
        int idx = count ? count : atoi(arg);
        Tab *target = NULL;
        if (eq(arg, "last") || (!idx && !*arg))
            target = find_tab(app.previous);
        else if (idx)
            target = at(idx < 0 ? n + idx : idx - 1);
        else
            for (int j = 0; j < n; j++) {
                const char *title = webkit_web_view_get_title(at(j)->view);
                if (strstr(uri(at(j)), arg) || (title && strstr(title, arg))) {
                    target = at(j);
                    break;
                }
            }
        if (target)
            focus_tab(target);
        else
            notice("Tab not found");
    } else if (eq(cmd, "tab-move")) {
        int to = *arg == '+' || *arg == '-'
                     ? i + (*arg == '+' ? 1 : -1) * MAX(1, count ? count : abs(atoi(arg)))
                     : (count ? count : atoi(arg)) - 1;
        gtk_notebook_reorder_child(book(), GTK_WIDGET(t->view), CLAMP(to, 0, n - 1));
    } else if (eq(cmd, "tab-only")) {
        for (int j = n - 1; j >= 0; j--)
            if (at(j) != t && !at(j)->pinned) close_tab(at(j));
    } else if (eq(cmd, "tab-clone")) {
        g_autoptr(JsonObject) state = save_tab(t, TRUE);
        restore_tab(state);
    } else if (eq(cmd, "tab-give") || eq(cmd, "tab-take")) {
        gboolean take = eq(cmd, "tab-take");
        Window *target = NULL;
        for (GList *it = browser.windows; it; it = it->next) {
            Window *w = it->data;
            if (w != win && (w->id == atoi(arg) || (take && !strchr(arg, '/')))) {
                target = w;
                break;
            }
        }
        if (take && target) {
            const char *sep = strchr(arg, '/');
            int idx = atoi(sep ? sep + 1 : arg);
            GtkWidget *widget = gtk_notebook_get_nth_page(GTK_NOTEBOOK(target->book), idx - 1);
            if (widget)
                move_tab(g_object_get_data(G_OBJECT(widget), "tab"), win);
            else
                notice("Unknown tab");
        } else if (!take && (!*arg || target)) {
            if (!target) {
                new_window();
                target = win;
            }
            move_tab(t, target);
        } else
            notice("Unknown window");
    } else {
        if (count) t = at(count - 1);
        if (!t) {
            notice("Unknown tab");
            return;
        }
        if (eq(cmd, "tab-close")) {
            if (t->pinned && !eq(arg, "-f") && !eq(arg, "--force"))
                notice("Pinned tab · use :tab-close -f");
            else if (n == 1 && eq(setting("tabs.last_close"), "close"))
                gtk_widget_destroy(app.window);
            else
                close_tab(t);
            return;
        }
        if (eq(cmd, "tab-pin"))
            t->pinned = !t->pinned;
        else if (eq(cmd, "tab-mute"))
            webkit_web_view_set_is_muted(t->view, !webkit_web_view_get_is_muted(t->view));
        else {
            notice("Unknown tab command");
            return;
        }
        tab_update(t);
    }
}

static void snapshot_done(GObject *view, GAsyncResult *result, gpointer data) {
    g_autofree char *path = data;
    cairo_surface_t *surface = webkit_web_view_get_snapshot_finish(WEBKIT_WEB_VIEW(view), result, NULL);
    gboolean ok = surface && cairo_surface_write_to_png(surface, path) == CAIRO_STATUS_SUCCESS;
    if (surface) cairo_surface_destroy(surface);
    notice("%s %s", ok ? "Saved" : "Cannot save", path);
}
static void js_done(GObject *view, GAsyncResult *res, gpointer data) {
    g_autoptr(GError) err = NULL;
    g_autoptr(JSCValue) val =
        webkit_web_view_evaluate_javascript_finish(WEBKIT_WEB_VIEW(view), res, &err);
    if (!val) {
        notice("JavaScript error: %s", err->message);
        return;
    }
    g_autofree char *text = jsc_value_to_string(val);
    if (!win) return;
    if (eq((char *)data, "source"))
        show_text("Page source", text);
    else if (eq((char *)data, "edit"))
        extension_command("edit-text", text);
    else
        notice("%s", text);
}
static gboolean later(gpointer data) {
    command(data);
    return G_SOURCE_REMOVE;
}

static void help_page(const char *arg) {
    g_autoptr(GString) lines = g_string_new(NULL);
    if (eq(arg, "bindings")) {
        g_autofree char *keys = resource("/hax/bindings.tsv");
        show_text("Default key bindings", keys);
        return;
    }
    g_string_append(
        lines, "F8   Pause or resume agent access\n:help bindings   Show the default keyboard map\n\n");
    for (int i = 1; help[i]; i++)
        if (*help[i] && strstr(help[i], arg)) g_string_append_printf(lines, ":%s\n", help[i]);
    show_text("Commands", lines->str);
}
static void register_action(const char *cmd, const char *arg, int count) {
    if (eq(cmd, "macro-record") && recording) {
        g_hash_table_replace(macros, reg, g_string_free(recording, FALSE));
        recording = NULL;
        reg = NULL;
        notice("Macro saved");
        return;
    }
    if (!*arg) {
        mode(REGISTER);
        g_free(app.reg_action);
        app.reg_action = g_strdup(cmd);
        notice("Choose register");
        return;
    }
    if (eq(cmd, "macro-record")) {
        reg = g_strdup(arg);
        recording = g_string_new(NULL);
        notice("Recording %s · q to stop", arg);
    } else if (eq(cmd, "macro-run")) {
        const char *body = g_hash_table_lookup(macros, arg);
        if (!body) {
            notice("Empty macro");
            return;
        }
        for (int i = 0; i < MAX(1, count) && win && !browser.quitting; i++)
            command(body);
    } else
        page(eq(cmd, "set-mark") ? "mark" : "jump", arg, 1);
}
static void execute(const char *line, int count) {
    if (!*line || !current_tab()) return;
    g_auto(GStrv) pair = g_strsplit(line, " ", 2);
    const char *cmd = pair[0];
    const char *raw = pair[1] ? pair[1] : "";
    const char *replacement = alias(cmd);
    if (*replacement) {
        g_autofree char *resolved = g_strconcat(replacement, *raw ? " " : "", raw, NULL);
        run_command(resolved, count);
        return;
    }
    if (eq(cmd, "bind") || eq(cmd, "unbind") || eq(cmd, "jseval") || eq(cmd, "spawn")) {
        if (eq(cmd, "jseval"))
            webkit_web_view_evaluate_javascript(current_tab()->view, raw, -1, NULL, NULL, NULL, js_done,
                                                "eval");
        else if (eq(cmd, "spawn")) {
            g_autofree char *expanded = expand(line);
            extension_command(cmd, expanded + MIN(strlen(expanded), 6));
        } else
            configure(cmd, raw);
        return;
    }
    g_autofree char *expanded = expand(raw);
    const char *args = expanded;
    if (eq(cmd, "config-edit")) {
        extension_command(cmd, "");
        return;
    }
    if (eq(cmd, "cmd-edit")) {
        extension_command(cmd, entry_text());
        return;
    }
    if (configure(cmd, args)) return;
    Tab *tab = current_tab();
    WebKitWebView *v = tab->view;
    int times = MAX(1, count);
    if (eq(cmd, "cmd-set-text")) {
        gboolean space = g_str_has_prefix(args, "-s");
        while (*args == '-' && strchr(args, ' '))
            args = strchr(args, ' ') + 1;
        g_autofree char *initial = g_strconcat(args, space ? " " : "", NULL);
        prompt(initial);
        return;
    }
    if (eq(cmd, "cmd-repeat-last")) {
        if (app.last) run_command(app.last, count);
        return;
    }
    if (eq(cmd, "cmd-repeat") || eq(cmd, "cmd-later") || eq(cmd, "cmd-run-with-count")) {
        char *rest = NULL;
        int number = CLAMP(strtol(args, &rest, 10), 0, 10000);
        if (!rest || !*rest) return;
        rest = g_strstrip(rest);
        if (eq(cmd, "cmd-later"))
            g_timeout_add_full(G_PRIORITY_DEFAULT, number, later, g_strdup(rest), g_free);
        else if (eq(cmd, "cmd-run-with-count"))
            run_command(rest, number);
        else
            for (int i = 0; i < number && win && !browser.quitting; i++)
                command(rest);
        return;
    }
    if (app.mode == COMMAND && (g_str_has_prefix(cmd, "command-") || g_str_has_prefix(cmd, "rl-") ||
                                g_str_has_prefix(cmd, "completion-") || eq(cmd, "cmd-edit"))) {
        edit_action(cmd, args);
        return;
    }
    if (g_str_has_prefix(cmd, "tab-")) {
        tab_command(cmd, args, count);
        return;
    }
    if (g_str_has_prefix(cmd, "session-")) {
        gboolean hist = !strstr(args, "--no-history");
        while (*args == '-')
            args = strchr(args, ' ') ? strchr(args, ' ') + 1 : "";
        session(cmd, args, hist);
        return;
    }
    if (g_str_has_prefix(cmd, "download")) {
        download_command(cmd, args);
        return;
    }
    if (eq(cmd, "adblock-update") || eq(cmd, "greasemonkey-reload") || eq(cmd, "process") ||
        eq(cmd, "edit-url")) {
        extension_command(cmd, eq(cmd, "edit-url") ? uri(tab) : args);
        return;
    }
    if (eq(cmd, "edit-text")) {
        webkit_web_view_evaluate_javascript(
            v,
            "(()=>{const e=document.activeElement;if(!e || "
            "e.type==='password'||e.type==='file'||!e.select)"
            "throw Error('Select a text input');e.select();return e.value})()",
            -1, WORLD, NULL, NULL, js_done, "edit");
        return;
    }
    gboolean fresh = eq(cmd, "tabopen"), bg = FALSE, window = FALSE, priv = eq(cmd, "private");
    if (eq(cmd, "open") || eq(cmd, "navigate") || eq(cmd, "back") || eq(cmd, "forward") ||
        eq(cmd, "bookmark-load") || eq(cmd, "quickmark-load") || eq(cmd, "tabopen")) {
        while (*args == '-') {
            const char *end = strchr(args, ' ');
            g_autofree char *flag = end ? g_strndup(args, end - args) : g_strdup(args);
            args = end ? end + 1 : "";
            if (eq(flag, "--")) break;
            if (eq(flag, "-t") || eq(flag, "--tab")) fresh = TRUE;
            if (eq(flag, "-b") || eq(flag, "--bg")) bg = fresh = TRUE;
            if (eq(flag, "-w") || eq(flag, "--window")) window = fresh = TRUE;
            if (eq(flag, "-p") || eq(flag, "--private")) priv = TRUE;
        }
    }
    if (priv) {
        g_autofree char *id = g_strdup_printf("private-%u", g_random_int());
        char *argv[] = {browser.executable, "--private", "--profile",  id,
                        "--paused",         "--",        (char *)args, NULL};
        if (!g_spawn_async(NULL, argv, NULL, 0, NULL, NULL, NULL, NULL))
            notice("Cannot start private window");
        return;
    }
    if (eq(cmd, "apps") || eq(cmd, "app-install") || eq(cmd, "app-open") || eq(cmd, "app-remove"))
        return pwa_command(cmd, args);
    if (library_command(cmd, args, fresh)) return;
    if (eq(cmd, "open") || eq(cmd, "tabopen") || eq(cmd, "home")) {
        if (window) new_window();
        open_input(eq(cmd, "home") ? setting("url.default_page") : args, fresh);
        if (bg || (fresh && !window && enabled("tabs.background"))) focus_tab(tab);
    } else if (eq(cmd, "back") || eq(cmd, "forward")) {
        WebKitBackForwardList *list = webkit_web_view_get_back_forward_list(v);
        WebKitBackForwardListItem *dest =
            webkit_back_forward_list_get_nth_item(list, cmd[0] == 'b' ? -times : times);
        if (!dest)
            notice("No history in that direction");
        else if (!fresh)
            webkit_web_view_go_to_back_forward_list_item(v, dest);
        else {
            if (window) new_window();
            new_tab(webkit_back_forward_list_item_get_uri(dest), NULL);
            if (bg) focus_tab(tab);
        }
    } else if (eq(cmd, "navigate")) {
        g_autofree char *value = g_strconcat(args, fresh ? " tab" : "", NULL);
        page("navigate", value, times);
    } else if (eq(cmd, "stop"))
        webkit_web_view_stop_loading(v);
    else if (eq(cmd, "reload")) {
        if (eq(args, "-f") || eq(args, "--force"))
            webkit_web_view_reload_bypass_cache(v);
        else
            webkit_web_view_reload(v);
    } else if (eq(cmd, "undo")) {
        for (int i = 0; i < times; i++) {
            g_autoptr(JsonObject) state = g_queue_pop_head(&browser.closed);
            if (!state) break;
            restore_tab(state);
        }
    } else if (eq(cmd, "zoom") || eq(cmd, "zoom-in") || eq(cmd, "zoom-out")) {
        double z = eq(cmd, "zoom")
                       ? (count ? count : atoi(*args ? args : setting("zoom.default"))) / 100.
                       : webkit_web_view_get_zoom_level(v) + (eq(cmd, "zoom-in") ? .1 : -.1) * times;
        webkit_web_view_set_zoom_level(v, CLAMP(z, .25, 5));
    } else if (eq(cmd, "hint")) {
        if (strstr(args, "--first"))
            script(tab, "hax('first')");
        else {
            mode(HINT);
            g_free(app.hint);
            app.hint = g_strdup(args);
            page("hint", args, 1);
        }
    } else if (eq(cmd, "hint-follow"))
        script(tab, "hax('follow')");
    else if (eq(cmd, "mode-enter")) {
        if (eq(args, "caret")) {
            mode(CARET);
            page("caret", "enter", 1);
        } else if (eq(args, "insert"))
            mode(INSERT);
        else if (eq(args, "passthrough"))
            mode(PASS);
        else if (eq(args, "normal"))
            exit_mode();
        else if (eq(args, "set_mark") || eq(args, "jump_mark"))
            register_action(args[0] == 's' ? "set-mark" : "jump-mark", "", 1);
        else
            notice("Unsupported mode");
    } else if (eq(cmd, "mode-leave"))
        exit_mode();
    else if (eq(cmd, "set-mark") || eq(cmd, "jump-mark") || g_str_has_prefix(cmd, "macro-"))
        register_action(cmd, args, count);
    else if (g_str_has_prefix(cmd, "move-") || g_str_has_prefix(cmd, "selection-")) {
        g_autofree char *action = g_strconcat(cmd, *args ? " " : "", args, NULL);
        page("caret", action, times);
    } else if (g_str_has_prefix(cmd, "scroll")) {
        g_autofree char *action = g_strconcat(cmd, " ", args, NULL);
        page("motion", action, count);
    } else if (eq(cmd, "search")) {
        g_autofree char *s = g_strconcat("/", args, NULL);
        find_text(s);
    } else if (eq(cmd, "search-next") || eq(cmd, "search-prev")) {
        WebKitFindController *find = webkit_web_view_get_find_controller(v);
        if (webkit_find_controller_get_search_text(find))
            for (int i = 0; i < times; i++) {
                if (eq(cmd, "search-next"))
                    webkit_find_controller_search_next(find);
                else
                    webkit_find_controller_search_previous(find);
            }
    } else if (eq(cmd, "yank")) {
        gboolean primary = strstr(args, "-s") != NULL;
        if (strstr(args, "selection")) {
            page("copy", primary ? "primary" : "yank", 1);
            exit_mode();
            return;
        }
        const char *value = uri(tab);
        g_autoptr(GUri) parsed = g_uri_parse(value, G_URI_FLAGS_NONE, NULL);
        if (strstr(args, "title"))
            value = webkit_web_view_get_title(v);
        else if (strstr(args, "domain") && parsed)
            value = g_uri_get_host(parsed);
        else if (g_str_has_prefix(args, "inline "))
            value = args + 7;
        if (value)
            gtk_clipboard_set_text(
                gtk_clipboard_get(primary ? GDK_SELECTION_PRIMARY : GDK_SELECTION_CLIPBOARD), value, -1);
        notice("Copied");
    } else if (eq(cmd, "insert-text"))
        webkit_web_view_execute_editing_command_with_argument(
            v, "InsertText", g_str_has_prefix(args, "-- ") ? args + 3 : args);
    else if (eq(cmd, "click-element"))
        page("click-selector", args, 1);
    else if (eq(cmd, "fake-key"))
        page("key", args, 1);
    else if (eq(cmd, "view-source"))
        webkit_web_view_evaluate_javascript(v, "document.documentElement.outerHTML", -1, WORLD, NULL,
                                            NULL, js_done, "source");
    else if (eq(cmd, "print")) {
        g_autoptr(WebKitPrintOperation) print = webkit_print_operation_new(v);
        webkit_print_operation_run_dialog(print, GTK_WINDOW(app.window));
    } else if (eq(cmd, "screenshot")) {
        gboolean force = g_str_has_prefix(args, "-f ");
        g_autofree char *file = g_canonicalize_filename(force ? args + 3 : args, NULL);
        if (!*args || (!force && g_file_test(file, G_FILE_TEST_EXISTS)))
            notice("Choose a new file");
        else
            webkit_web_view_get_snapshot(v, WEBKIT_SNAPSHOT_REGION_VISIBLE, WEBKIT_SNAPSHOT_OPTIONS_NONE,
                                         NULL, snapshot_done, g_strdup(file));
    } else if (eq(cmd, "inspector") || eq(cmd, "devtools") || eq(cmd, "devtools-focus"))
        webkit_web_inspector_show(webkit_web_view_get_inspector(v));
    else if (eq(cmd, "fullscreen")) {
        app.fullscreen = !app.fullscreen && !eq(args, "--leave");
        if (app.fullscreen)
            gtk_window_fullscreen(GTK_WINDOW(app.window));
        else
            gtk_window_unfullscreen(GTK_WINDOW(app.window));
    } else if (eq(cmd, "window-only")) {
        g_autoptr(GList) windows = g_list_copy(browser.windows);
        for (GList *it = windows; it; it = it->next)
            if (it->data != win) gtk_widget_destroy(((Window *)it->data)->window);
    } else if (eq(cmd, "close")) {
        if (!browser.windows->next)
            quit_browser(FALSE);
        else
            gtk_widget_destroy(app.window);
    } else if (eq(cmd, "quit"))
        quit_browser(strstr(args, "--save") != NULL);
    else if (eq(cmd, "restart")) {
        if (!session("session-save", "", TRUE)) return;
        char *argv[] = {browser.executable,
                        "--profile",
                        browser.profile,
                        "--restore",
                        browser.paused ? "--paused" : NULL,
                        NULL};
        execv(argv[0], argv);
        notice("Cannot restart");
    } else if (eq(cmd, "help"))
        help_page(*args == ':' ? args + 1 : args);
    else if (eq(cmd, "version") || eq(cmd, "report")) {
        g_autofree char *s =
            g_strdup_printf("Haxbrowser %s\nWebKitGTK %u.%u.%u\nGTK %u.%u\nProfile %s\nWindow %d\n%s",
                            VERSION, webkit_get_major_version(), webkit_get_minor_version(),
                            webkit_get_micro_version(), gtk_get_major_version(), gtk_get_minor_version(),
                            browser.profile, app.id, browser.private_mode ? "Private" : "Persistent");
        show_text(eq(cmd, "report") ? "Diagnostic report" : "Version", s);
    } else if (g_str_has_prefix(cmd, "message-"))
        notice("%s", args);
    else if (eq(cmd, "messages")) {
        g_autoptr(GString) s = g_string_new(NULL);
        for (GList *it = browser.messages.head; it; it = it->next)
            g_string_append_printf(s, "%s\n", (char *)it->data);
        show_text("Messages", s->str);
    } else if (eq(cmd, "clear-messages")) {
        g_queue_clear_full(&browser.messages, g_free);
        refresh();
    } else if (eq(cmd, "clear-keychain")) {
        app.prefix[0] = 0;
        app.count = 0;
    } else if (!eq(cmd, "nop"))
        notice("Unknown command · :help");
}
