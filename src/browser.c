// SPDX-License-Identifier: GPL-3.0-or-later
// Modal commands and bindings adapted from qutebrowser's config/configdata.yml.
#define _GNU_SOURCE
#include "browser.h"
#include <fcntl.h>
#include <glib/gstdio.h>
#include <signal.h>
#include <sys/file.h>
#include <unistd.h>

typedef enum { NORMAL, INSERT, COMMAND, HINT } Mode;
static struct {
    GtkWidget *window, *book, *entry, *bar, *status, *mode_label, *action, *agent;
    WebKitWebContext *context;
    Mode mode;
    gboolean paused, hint_tab, fullscreen, quitting;
    char prefix[16], *dir, *home, *script, *profile;
    guint count;
    int last_id;
    GQueue closed;
} app;

static void mode(Mode next);
static void refresh(void);
static void command(const char *line);

static char *resource(const char *path) {
    g_autoptr(GBytes) bytes = g_resources_lookup_data(path, G_RESOURCE_LOOKUP_FLAGS_NONE, NULL);
    g_assert(bytes);
    return g_strndup(g_bytes_get_data(bytes, NULL), g_bytes_get_size(bytes));
}

static GtkNotebook *book(void) { return GTK_NOTEBOOK(app.book); }
static Tab *at(int n) {
    GtkWidget *w = gtk_notebook_get_nth_page(book(), n);
    return w ? g_object_get_data(G_OBJECT(w), "tab") : NULL;
}
Tab *current_tab(void) { return at(gtk_notebook_get_current_page(book())); }
Tab *find_tab(int id) {
    for (int i = 0; i < gtk_notebook_get_n_pages(book()); i++)
        if (at(i)->id == id) return at(i);
    return NULL;
}
static const char *uri(Tab *t) {
    const char *url = webkit_web_view_get_uri(t->view);
    return url ? url : "";
}

gboolean web_url(const char *url) {
    g_autoptr(GUri) u = g_uri_parse(url, G_URI_FLAGS_NONE, NULL);
    return u && g_uri_get_host(u) && *g_uri_get_host(u) && !g_uri_get_userinfo(u)
        && (eq(g_uri_get_scheme(u), "http") || eq(g_uri_get_scheme(u), "https"));
}

JsonObject *tab_info(Tab *t) {
    JsonObject *o = json_object_new();
    setint(o, "id", t->id);
    setstr(o, "url", uri(t));
    const char *title = webkit_web_view_get_title(t->view);
    setstr(o, "title", title ? title : "");
    setbool(o, "active", t == current_tab());
    if (t == current_tab()) {
        setint(o, "width", gtk_widget_get_allocated_width(GTK_WIDGET(t->view)));
        setint(o, "height", gtk_widget_get_allocated_height(GTK_WIDGET(t->view)));
        setint(o, "scale", gtk_widget_get_scale_factor(GTK_WIDGET(t->view)));
    }
    setbool(o, "loading", webkit_web_view_is_loading(t->view));
    setbool(o, "back", webkit_web_view_can_go_back(t->view));
    setbool(o, "forward", webkit_web_view_can_go_forward(t->view));
    if (t->load_error) setstr(o, "loadError", t->load_error);
    return o;
}

JsonObject *list_tabs(void) {
    JsonObject *o = json_object_new();
    JsonArray *tabs = json_array_new();
    for (int i = 0; i < gtk_notebook_get_n_pages(book()); i++)
        json_array_add_object_element(tabs, tab_info(at(i)));
    setarr(o, "tabs", tabs);
    setstr(o, "profile", app.profile);
    return o;
}

static void record(Tab *tab, const char *type, const char *detail, int status) {
    JsonObject *item = json_object_new();
    setint(item, "seq", ++tab->seq);
    setint(item, "time", g_get_real_time() / 1000);
    setstr(item, "type", type);
    g_autofree char *shortened = g_utf8_substring(detail, 0, MIN(1000, g_utf8_strlen(detail, -1)));
    setstr(item, "detail", shortened);
    if (status) setint(item, "status", status);
    g_queue_push_tail(&tab->events, item);
    if (tab->events.length > 150) json_object_unref(g_queue_pop_head(&tab->events));
}

static void response(WebKitWebResource *res, GParamSpec *spec, gpointer data) {
    (void)spec;
    Tab *tab = find_tab(GPOINTER_TO_INT(data));
    WebKitURIResponse *resp = webkit_web_resource_get_response(res);
    if (!tab || !resp) return;
    const char *url = webkit_uri_response_get_uri(resp);
    g_autofree char *clean = g_strndup(url, strcspn(url, "?#"));
    record(tab, "response", clean, webkit_uri_response_get_status_code(resp));
}

static void resource_started(WebKitWebView *view, WebKitWebResource *res,
                             WebKitURIRequest *req, Tab *tab) {
    (void)view; (void)req;
    g_signal_connect(res, "notify::response", G_CALLBACK(response), GINT_TO_POINTER(tab->id));
}

static void status(const char *s) { gtk_label_set_text(GTK_LABEL(app.status), s); }
gboolean user_busy(void) { return app.mode == COMMAND || app.mode == HINT; }
void show_action(const char *method, int id) {
    g_autofree char *label = id ? g_strdup_printf("Agent · %s  #%d", method, id)
                                : g_strdup_printf("Agent · %s", method);
    gtk_label_set_text(GTK_LABEL(app.action), label);
}

static void refresh(void) {
    Tab *tab = current_tab();
    if (!tab || app.quitting) return;
    const char *title = webkit_web_view_get_title(tab->view);
    g_autofree char *text = g_strdup_printf("%s  —  Haxbrowser [%s]",
        title && *title ? title : "New tab", app.profile);
    gtk_window_set_title(GTK_WINDOW(app.window), text);
    g_autofree char *progress = webkit_web_view_is_loading(tab->view)
        ? g_strdup_printf("%d%%  ", (int)(webkit_web_view_get_estimated_load_progress(tab->view)*100))
        : g_strdup("");
    g_autofree char *s = g_strdup_printf("%s%s", progress, eq(uri(tab),"about:blank") ? "New tab" : uri(tab));
    status(s);
}

static void changed(WebKitWebView *view, GParamSpec *spec, Tab *tab) {
    (void)spec;
    if (app.quitting) return;
    const char *title = webkit_web_view_get_title(view);
    g_autofree char *label = g_strdup_printf("%d   %s", tab->id, title && *title ? title : "New tab");
    gtk_label_set_text(GTK_LABEL(tab->label), label);
    if (current_tab() == tab) refresh();
}

static void script(Tab *tab, const char *js) {
    webkit_web_view_evaluate_javascript(tab->view, js, -1, WORLD, NULL, NULL, NULL, NULL);
}

static void mode(Mode next) {
    static const char *names[] = { "NORMAL", "INSERT", "COMMAND", "HINT" };
    if (app.mode == HINT && next != HINT && current_tab())
        script(current_tab(), "hax('unhint')");
    app.mode = next;
    app.prefix[0] = 0;
    app.count = 0;
    gtk_label_set_text(GTK_LABEL(app.mode_label), names[next]);
    GtkStyleContext *ctx = gtk_widget_get_style_context(app.mode_label);
    if (next == NORMAL) gtk_style_context_remove_class(ctx, "input");
    else gtk_style_context_add_class(ctx, "input");
    gtk_widget_set_visible(app.bar, next != COMMAND);
    gtk_widget_set_visible(app.entry, next == COMMAND);
}

static void toggle_agent(void) {
    app.paused = !app.paused;
    control_pause(app.paused);
    GtkStyleContext *ctx = gtk_widget_get_style_context(app.agent);
    if (app.paused) gtk_style_context_add_class(ctx, "paused");
    else gtk_style_context_remove_class(ctx, "paused");
    gtk_button_set_label(GTK_BUTTON(app.agent), app.paused ? "Ⅱ  Paused   ·   Resume  F8" : "●  Agent on   ·   Pause  F8");
    gtk_label_set_text(GTK_LABEL(app.action), app.paused ? "User control" : "Agent ready");
}

void handoff(void) {
    if (!app.paused) toggle_agent();
    gtk_label_set_text(GTK_LABEL(app.action), "Your turn · F8 to return control");
}

static void message(WebKitUserContentManager *manager, WebKitJavascriptResult *result, Tab *tab) {
    (void)manager;
    g_autofree char *json = jsc_value_to_json(webkit_javascript_result_get_js_value(result), 0);
    g_autoptr(JsonObject) msg = json ? parse_object(json) : NULL;
    const char *type = str(msg, "type"), *detail = str(msg, "detail");
    if (eq(type, "error")) record(tab, type, detail, 0);
    if (tab != current_tab() || app.mode == COMMAND) return;
    if (eq(type, "insert")) mode(INSERT);
    if (eq(type, "normal")) mode(NORMAL);
    if (eq(type, "new") && web_url(detail)) new_tab(detail, NULL);
}

static void loaded(WebKitWebView *view, WebKitLoadEvent event, Tab *tab) {
    (void)view;
    if (event == WEBKIT_LOAD_STARTED) {
        g_clear_pointer(&tab->load_error, g_free);
        if (current_tab() == tab && app.mode != COMMAND) mode(NORMAL);
    }
    if (event == WEBKIT_LOAD_COMMITTED || event == WEBKIT_LOAD_FINISHED) {
        g_autofree char *url = g_strndup(uri(tab), strcspn(uri(tab), "?#"));
        record(tab, event == WEBKIT_LOAD_COMMITTED ? "navigation" : "finished", url, 0);
    }
    if (current_tab() == tab) refresh();
}

static gboolean load_failed(WebKitWebView *view, WebKitLoadEvent event, const char *url,
                            GError *error, Tab *tab) {
    (void)view; (void)event; (void)url;
    if (!g_error_matches(error, WEBKIT_NETWORK_ERROR, WEBKIT_NETWORK_ERROR_CANCELLED)) {
        g_free(tab->load_error);
        tab->load_error = g_strdup(error->message);
        record(tab, "load-error", error->message, 0);
    }
    return FALSE;
}

void load_url(Tab *tab, const char *url) {
    if (url && *url) webkit_web_view_load_uri(tab->view, url);
    else webkit_web_view_load_html(tab->view, app.home, "about:blank");
}

void focus_tab(Tab *tab) {
    gtk_notebook_set_current_page(book(), gtk_notebook_page_num(book(), GTK_WIDGET(tab->view)));
    gtk_widget_grab_focus(GTK_WIDGET(tab->view));
}

static void switched(GtkNotebook *nb, GtkWidget *page, guint index, gpointer data) {
    (void)nb; (void)index; (void)data;
    if (app.quitting) return;
    mode(NORMAL);
    gtk_widget_grab_focus(page);
    refresh();
}

static WebKitWebView *popup(WebKitWebView *view, WebKitNavigationAction *action, gpointer data) {
    (void)data;
    if (!webkit_navigation_action_is_user_gesture(action)) return NULL;
    return new_tab(NULL, view)->view;
}

static gboolean policy(WebKitWebView *view, WebKitPolicyDecision *decision,
                       WebKitPolicyDecisionType kind, gpointer data) {
    (void)view; (void)data;
    if (kind != WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION) return FALSE;
    WebKitNavigationAction *a = webkit_navigation_policy_decision_get_navigation_action(
        WEBKIT_NAVIGATION_POLICY_DECISION(decision));
    const char *url = webkit_uri_request_get_uri(webkit_navigation_action_get_request(a));
    if (webkit_navigation_action_get_mouse_button(a) == 2 && web_url(url)) {
        webkit_policy_decision_ignore(decision);
        new_tab(url, NULL);
        return TRUE;
    }
    return FALSE;
}

static void free_tab(gpointer data) {
    Tab *t = data;
    g_queue_clear_full(&t->events, (GDestroyNotify)json_object_unref);
    g_free(t->load_error);
    g_free(t);
}

void close_tab(Tab *tab) {
    control_closed(tab->id);
    if (web_url(uri(tab))) {
        g_queue_push_head(&app.closed, g_strdup(uri(tab)));
        if (app.closed.length > 50) g_free(g_queue_pop_tail(&app.closed));
    }
    if (tab == current_tab()) mode(NORMAL);
    if (gtk_notebook_get_n_pages(book()) == 1) new_tab("", NULL);
    gtk_widget_destroy(GTK_WIDGET(tab->view));
}

static void page_closed(WebKitWebView *view, Tab *tab) {
    (void)view;
    close_tab(tab);
}

static GtkWidget *button(const char *label, const char *tip, GCallback callback, gpointer data) {
    GtkWidget *w = gtk_button_new_with_label(label);
    gtk_widget_set_tooltip_text(w, tip);
    gtk_widget_set_focus_on_click(w, FALSE);
    g_signal_connect_swapped(w, "clicked", callback, data);
    return w;
}

Tab *new_tab(const char *url, WebKitWebView *related) {
    Tab *tab = g_new0(Tab, 1);
    tab->id = ++app.last_id;
    g_autoptr(WebKitUserContentManager) manager = webkit_user_content_manager_new();
    WebKitUserScript *injected = webkit_user_script_new_for_world(app.script,
        WEBKIT_USER_CONTENT_INJECT_TOP_FRAME, WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START,
        WORLD, NULL, NULL);
    webkit_user_content_manager_add_script(manager, injected);
    webkit_user_script_unref(injected);
    g_signal_connect(manager, "script-message-received::hax", G_CALLBACK(message), tab);
    webkit_user_content_manager_register_script_message_handler_in_world(manager, "hax", WORLD);
    tab->view = related
        ? g_object_new(WEBKIT_TYPE_WEB_VIEW, "user-content-manager", manager, "related-view", related, NULL)
        : g_object_new(WEBKIT_TYPE_WEB_VIEW, "user-content-manager", manager, "web-context", app.context, NULL);
    GtkWidget *w = GTK_WIDGET(tab->view);
    g_object_set_data_full(G_OBJECT(w), "tab", tab, free_tab);
    webkit_settings_set_enable_developer_extras(webkit_web_view_get_settings(tab->view), TRUE);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    tab->label = gtk_label_new("New tab");
    gtk_label_set_ellipsize(GTK_LABEL(tab->label), PANGO_ELLIPSIZE_END);
    gtk_label_set_width_chars(GTK_LABEL(tab->label), 17);
    gtk_label_set_max_width_chars(GTK_LABEL(tab->label), 22);
    gtk_label_set_xalign(GTK_LABEL(tab->label), 0);
    gtk_container_add(GTK_CONTAINER(box), tab->label);
    gtk_container_add(GTK_CONTAINER(box), button("×", "Close tab (d)", G_CALLBACK(close_tab), tab));
    gtk_widget_show_all(box);
    gtk_widget_show(w);
    gtk_notebook_append_page(book(), w, box);
    gtk_notebook_set_tab_reorderable(book(), w, TRUE);
    g_signal_connect(w, "notify::title", G_CALLBACK(changed), tab);
    g_signal_connect(w, "notify::uri", G_CALLBACK(changed), tab);
    g_signal_connect(w, "notify::estimated-load-progress", G_CALLBACK(changed), tab);
    g_signal_connect(w, "load-changed", G_CALLBACK(loaded), tab);
    g_signal_connect(w, "load-failed", G_CALLBACK(load_failed), tab);
    g_signal_connect(w, "resource-load-started", G_CALLBACK(resource_started), tab);
    g_signal_connect(w, "create", G_CALLBACK(popup), NULL);
    g_signal_connect(w, "decide-policy", G_CALLBACK(policy), NULL);
    g_signal_connect(w, "close", G_CALLBACK(page_closed), tab);
    focus_tab(tab);
    if (!related) load_url(tab, url);
    return tab;
}

static void prompt(const char *initial) {
    mode(COMMAND);
    gtk_entry_set_text(GTK_ENTRY(app.entry), initial);
    gtk_widget_grab_focus(app.entry);
    gtk_editable_set_position(GTK_EDITABLE(app.entry), -1);
}

static void open_input(const char *input, gboolean fresh) {
    g_autofree char *url = NULL;
    if (*input && !web_url(input)) {
        if (!strpbrk(input, " \t") && (strchr(input, '.') || g_str_has_prefix(input, "localhost"))) {
            url = g_strconcat("https://", input, NULL);
            if (!web_url(url)) { status("Invalid address"); return; }
        } else {
            g_autofree char *q = g_uri_escape_string(input, NULL, FALSE);
            url = g_strconcat("https://duckduckgo.com/?q=", q, NULL);
        }
        input = url;
    }
    if (fresh) new_tab(input, NULL);
    else load_url(current_tab(), input);
}

static void save_or_restore(gboolean save) {
    g_autofree char *path = g_build_filename(app.dir, "session", NULL);
    if (save) {
        g_autoptr(GString) text = g_string_new(NULL);
        for (int i = 0; i < gtk_notebook_get_n_pages(book()); i++) {
            const char *url = uri(at(i));
            if (web_url(url)) g_string_append_printf(text, "%s\n", url);
        }
        status(g_file_set_contents(path, text->str, text->len, NULL) ? "Session saved" : "Cannot save session");
    } else {
        g_autofree char *text = NULL;
        if (!g_file_get_contents(path, &text, NULL, NULL)) { status("No saved session"); return; }
        g_auto(GStrv) urls = g_strsplit(text, "\n", -1);
        for (int i = 0; urls[i]; i++) if (web_url(urls[i])) new_tab(urls[i], NULL);
    }
}

static void quickmark(const char *name, gboolean save, gboolean fresh) {
    if (!*name || strpbrk(name, "=\n[]")) { status("Choose a quickmark name"); return; }
    g_autofree char *path = g_build_filename(app.dir, "quickmarks", NULL);
    g_autoptr(GKeyFile) marks = g_key_file_new();
    g_key_file_load_from_file(marks, path, G_KEY_FILE_NONE, NULL);
    if (save) {
        if (!web_url(uri(current_tab()))) { status("Open a site first"); return; }
        g_key_file_set_string(marks, "marks", name, uri(current_tab()));
        status(g_key_file_save_to_file(marks, path, NULL) ? "Quickmark saved" : "Cannot save mark");
    } else {
        g_autofree char *url = g_key_file_get_string(marks, "marks", name, NULL);
        if (url && web_url(url)) open_input(url, fresh);
        else status("Quickmark not found");
    }
}

static void cycle(int delta) {
    int n = gtk_notebook_get_n_pages(book());
    focus_tab(at((gtk_notebook_get_current_page(book()) + delta % n + n) % n));
}

static void command(const char *line) {
    Tab *t = current_tab();
    WebKitWebView *v = t->view;
    WebKitFindController *find = webkit_web_view_get_find_controller(v);
    if (line[0] == '/' || line[0] == '?') {
        if (!line[1]) webkit_find_controller_search_finish(find);
        else webkit_find_controller_search(find, line+1, WEBKIT_FIND_OPTIONS_CASE_INSENSITIVE |
            WEBKIT_FIND_OPTIONS_WRAP_AROUND | (*line == '?' ? WEBKIT_FIND_OPTIONS_BACKWARDS : 0), 10000);
        return;
    }
    if (*line == ':') line++;
    g_auto(GStrv) parts = g_strsplit(line, " ", 2);
    const char *cmd = parts[0] ? parts[0] : "";
    char *args = *cmd && parts[1] ? g_strstrip(parts[1]) : NULL;
    gboolean fresh = args && (eq(args, "-t") || g_str_has_prefix(args, "-t "));
    const char *arg = args ? (fresh ? g_strstrip(args+2) : args) : "";
    if (eq(cmd, "open") || eq(cmd, "o") || eq(cmd, "tabopen")) open_input(arg, fresh || eq(cmd, "tabopen"));
    else if (eq(cmd, "back")) webkit_web_view_go_back(v);
    else if (eq(cmd, "forward")) webkit_web_view_go_forward(v);
    else if (eq(cmd, "stop")) webkit_web_view_stop_loading(v);
    else if (eq(cmd, "reload")) {
        if (eq(arg, "-f")) webkit_web_view_reload_bypass_cache(v);
        else webkit_web_view_reload(v);
    } else if (eq(cmd, "tab-close")) close_tab(t);
    else if (eq(cmd, "tab-next")) cycle(1);
    else if (eq(cmd, "tab-prev")) cycle(-1);
    else if (eq(cmd, "tab-focus")) {
        Tab *target = find_tab(atoi(arg));
        if (target) focus_tab(target);
        else status("Unknown tab id");
    } else if (eq(cmd, "undo")) {
        g_autofree char *url = g_queue_pop_head(&app.closed);
        if (url) new_tab(url, NULL);
    } else if (eq(cmd, "zoom")) webkit_web_view_set_zoom_level(v, *arg ? CLAMP(atoi(arg), 25, 500)/100.0 : 1);
    else if (eq(cmd, "quickmark-save")) quickmark(arg, TRUE, FALSE);
    else if (eq(cmd, "quickmark-load")) quickmark(arg, FALSE, fresh);
    else if (eq(cmd, "session-save") || eq(cmd, "w")) save_or_restore(TRUE);
    else if (eq(cmd, "session-load")) save_or_restore(FALSE);
    else if (eq(cmd, "yank")) {
        gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), uri(t), -1);
        status("Copied URL");
    } else if (eq(cmd, "inspector")) webkit_web_inspector_show(webkit_web_view_get_inspector(v));
    else if (eq(cmd, "q") || eq(cmd, "quit") || eq(cmd, "qa") || eq(cmd, "wq")) {
        if (eq(cmd, "wq")) save_or_restore(TRUE);
        gtk_widget_destroy(app.window);
    } else if (eq(cmd, "help")) status("o open · O new tab · J/K switch · f hints · i insert · Esc normal · / find · F8 pause · :q quit");
    else status("Unknown command. Try :help");
}

static void entered(GtkEntry *entry, gpointer data) {
    (void)data;
    g_autofree char *line = g_strdup(gtk_entry_get_text(entry));
    mode(NORMAL);
    focus_tab(current_tab());
    command(line);
}

static void hint(void) {
    g_autofree char *js = g_strdup_printf("hax('hint',{prefix:'%s',tab:%s})",
        app.prefix, app.hint_tab ? "true" : "false");
    script(current_tab(), js);
}

static void blank(void) { new_tab("", NULL); }

static gboolean keypress(GtkWidget *window, GdkEventKey *event, gpointer data) {
    (void)window; (void)data;
    guint key = event->keyval;
    gboolean ctrl = event->state & GDK_CONTROL_MASK;
    Tab *tab = current_tab();
    if (!tab) return FALSE;
    WebKitWebView *v = tab->view;
    WebKitFindController *find = webkit_web_view_get_find_controller(v);
    if (key == GDK_KEY_F8) { toggle_agent(); return TRUE; }
    if (key == GDK_KEY_Escape) {
        if (app.mode != HINT) script(tab, "hax('clear')");
        mode(NORMAL);
        focus_tab(tab);
        webkit_find_controller_search_finish(find);
        refresh();
        return TRUE;
    }
    if (ctrl) {
        switch (key) {
        case 'l': prompt(":open "); return TRUE;
        case 'w': close_tab(tab); return TRUE;
        case 't': blank(); return TRUE;
        case 'T': command("undo"); return TRUE;
        case GDK_KEY_Page_Down: cycle(1); return TRUE;
        case GDK_KEY_Page_Up: cycle(-1); return TRUE;
        default: break;
        }
    }
    if (app.mode == COMMAND || app.mode == INSERT || event->is_modifier) return FALSE;
    if (event->state & (GDK_MOD1_MASK | GDK_SUPER_MASK)) return FALSE;
    if (ctrl) {
        if (key == 'd' || key == 'u') {
            script(tab, key == 'd' ? "scrollBy(0,innerHeight/2)" : "scrollBy(0,-innerHeight/2)");
            return TRUE;
        }
        return FALSE;
    }
    if (app.mode == HINT) {
        size_t n = strlen(app.prefix);
        if (key < 128 && key && strchr("asdfghjkl", key) && n+1 < sizeof app.prefix) {
            app.prefix[n] = key;
            app.prefix[n+1] = 0;
            hint();
        } else mode(NORMAL);
        return TRUE;
    }
    if (key >= '0' && key <= '9' && (app.count || key != '0')) {
        app.count = MIN(app.count*10 + key-'0', 9999);
        return TRUE;
    }
    int count = app.count ? (int)app.count : 1;
    char first = app.prefix[0];
    app.prefix[0] = 0;
    if (first) {
        app.count = 0;
        if (first == 'g' && key == 'g') script(tab, "scrollTo(0,0)");
        else if (first == 'g' && key == 'i') script(tab, "hax('first')");
        else if (first == 'g' && (key == 'o' || key == 'O')) {
            g_autofree char *line = g_strconcat(key == 'O' ? ":open -t " : ":open ", uri(tab), NULL);
            prompt(line);
        } else if (first == 'g' && key == 'a') blank();
        else if (first == 'y' && key == 'y') command("yank");
        else if ((first == 'p' || first == 'P') && key == 'p') {
            g_autofree char *clip = gtk_clipboard_wait_for_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD));
            if (clip) open_input(clip, first == 'P');
        }
        return TRUE;
    }
    if (key && key < 128 && strchr("gypP", key)) { app.prefix[0] = key; app.prefix[1] = 0; return TRUE; }
    app.count = 0;
    switch (key) {
    case ':': prompt(":"); break;
    case '/': prompt("/"); break;
    case '?': prompt("?"); break;
    case 'o': prompt(":open "); break;
    case 'O': prompt(":open -t "); break;
    case 'm': prompt(":quickmark-save "); break;
    case 'b': prompt(":quickmark-load "); break;
    case 'B': prompt(":quickmark-load -t "); break;
    case 'T': prompt(":tab-focus "); break;
    case 'i': mode(INSERT); break;
    case 'f': case 'F': mode(HINT); app.hint_tab = key == 'F'; hint(); break;
    case 'J': cycle(count); break;
    case 'K': cycle(-count); break;
    case 'd': close_tab(tab); break;
    case 'u': command("undo"); break;
    case 'H': command("back"); break;
    case 'L': command("forward"); break;
    case 'r': case GDK_KEY_F5: command("reload"); break;
    case 'R': command("reload -f"); break;
    case 'G': script(tab, "scrollTo(0,document.documentElement.scrollHeight)"); break;
    case 'h': case 'j': case 'k': case 'l': {
        int distance = 64 * count;
        g_autofree char *js = g_strdup_printf("scrollBy(%d,%d)",
            key == 'l' ? distance : key == 'h' ? -distance : 0,
            key == 'j' ? distance : key == 'k' ? -distance : 0);
        script(tab, js);
        break;
    }
    case 'n': webkit_find_controller_search_next(find); break;
    case 'N': webkit_find_controller_search_previous(find); break;
    case '+': case '-': {
        double zoom = webkit_web_view_get_zoom_level(v) + (key == '+' ? .1 : -.1)*count;
        webkit_web_view_set_zoom_level(v, CLAMP(zoom,.25,5));
        break;
    }
    case '=': command("zoom"); break;
    case GDK_KEY_F11:
        app.fullscreen = !app.fullscreen;
        if (app.fullscreen) gtk_window_fullscreen(GTK_WINDOW(app.window));
        else gtk_window_unfullscreen(GTK_WINDOW(app.window));
        break;
    default: return FALSE;
    }
    return TRUE;
}

static void shutdown_window(void) {
    app.quitting = TRUE;
    gtk_main_quit();
}

static void window_init(void) {
    app.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_default_size(GTK_WINDOW(app.window), 1160, 780);
    gtk_widget_set_name(app.window, "shell");
    g_signal_connect(app.window, "destroy", G_CALLBACK(shutdown_window), NULL);
    g_signal_connect(app.window, "key-press-event", G_CALLBACK(keypress), NULL);
    g_autoptr(GtkCssProvider) css = gtk_css_provider_new();
    gtk_css_provider_load_from_resource(css, "/hax/chrome.css");
    gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add(GTK_CONTAINER(app.window), box);
    app.book = gtk_notebook_new();
    gtk_notebook_set_scrollable(book(), TRUE);
    gtk_notebook_set_show_border(book(), FALSE);
    gtk_box_pack_start(GTK_BOX(box), app.book, TRUE, TRUE, 0);
    g_signal_connect_after(app.book, "switch-page", G_CALLBACK(switched), NULL);
    GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    GtkWidget *add = button("+", "New tab (Ctrl+T)", G_CALLBACK(blank), NULL);
    gtk_widget_set_name(add, "plus");
    gtk_container_add(GTK_CONTAINER(actions), add);
    app.agent = button("", "Pause or resume external control (F8)", G_CALLBACK(toggle_agent), NULL);
    gtk_widget_set_name(app.agent, "agent");
    gtk_container_add(GTK_CONTAINER(actions), app.agent);
    gtk_notebook_set_action_widget(book(), actions, GTK_PACK_END);
    gtk_widget_show_all(actions);
    app.bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_set_name(app.bar, "bar");
    app.mode_label = gtk_label_new("");
    gtk_widget_set_name(app.mode_label, "mode");
    app.status = gtk_label_new("");
    gtk_label_set_ellipsize(GTK_LABEL(app.status), PANGO_ELLIPSIZE_END);
    gtk_label_set_xalign(GTK_LABEL(app.status), 0);
    app.action = gtk_label_new("");
    gtk_widget_set_name(app.action, "action");
    gtk_container_add(GTK_CONTAINER(app.bar), app.mode_label);
    gtk_box_pack_start(GTK_BOX(app.bar), app.status, TRUE, TRUE, 0);
    gtk_container_add(GTK_CONTAINER(app.bar), app.action);
    gtk_container_add(GTK_CONTAINER(box), app.bar);
    app.entry = gtk_entry_new();
    gtk_widget_set_name(app.entry, "cmd");
    g_signal_connect(app.entry, "activate", G_CALLBACK(entered), NULL);
    gtk_container_add(GTK_CONTAINER(box), app.entry);
    gtk_widget_show_all(app.window);
    mode(NORMAL);
}

int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN);
    umask(0077);
    gboolean paused = FALSE, allow_eval = FALSE, restore = FALSE;
    GOptionEntry options[] = {
        {"profile", 0, 0, G_OPTION_ARG_STRING, &app.profile, "Isolated persistent profile", "NAME"},
        {"restore", 0, 0, G_OPTION_ARG_NONE, &restore, "Reopen URLs saved with :session-save", NULL},
        {"paused", 0, 0, G_OPTION_ARG_NONE, &paused, "Initially deny all external actions", NULL},
        {"allow-eval", 0, 0, G_OPTION_ARG_NONE, &allow_eval, "Allow trusted clients to execute page JavaScript", NULL},
        {NULL}
    };
    g_autoptr(GOptionContext) parser = g_option_context_new("[URL ...]");
    g_option_context_add_main_entries(parser, options, NULL);
    g_autoptr(GError) err = NULL;
    if (!g_option_context_parse(parser, &argc, &argv, &err)) { g_printerr("%s\n", err->message); return 2; }
    if (!app.profile) app.profile = g_strdup("default");
    g_autofree char *path = socket_path(app.profile);
    if (!path) { g_printerr("Invalid profile name or private runtime directory\n"); return 2; }
    app.dir = g_build_filename(g_get_user_data_dir(), "haxbrowser", app.profile, NULL);
    g_autofree char *cache = g_build_filename(g_get_user_cache_dir(), "haxbrowser", app.profile, NULL);
    g_autofree char *lock = g_build_filename(app.dir, "lock", NULL);
    g_autofree char *cookies = g_build_filename(app.dir, "cookies.sqlite", NULL);
    if (g_mkdir_with_parents(app.dir, 0700)) { g_printerr("Cannot create profile\n"); return 1; }
    int fd = open(lock, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (fd < 0 || flock(fd, LOCK_EX | LOCK_NB)) {
        g_printerr("Profile busy or unavailable. Use haxctl or another --profile.\n");
        return 1;
    }
    g_autofree char *socket_lock = g_strconcat(path, ".lock", NULL);
    int runtime_fd = open(socket_lock, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (runtime_fd < 0 || flock(runtime_fd, LOCK_EX | LOCK_NB)) {
        g_printerr("Control socket is in use. Choose another --profile.\n");
        return 1;
    }
    gtk_init(&argc, &argv);
    app.home = resource("/hax/home.html");
    app.script = resource("/hax/page.js");
    g_autoptr(WebKitWebsiteDataManager) store = webkit_website_data_manager_new(
        "base-data-directory", app.dir, "base-cache-directory", cache, NULL);
    app.context = webkit_web_context_new_with_website_data_manager(store);
    webkit_cookie_manager_set_persistent_storage(webkit_web_context_get_cookie_manager(app.context),
        cookies, WEBKIT_COOKIE_PERSISTENT_STORAGE_SQLITE);
    window_init();
    app.paused = !paused;
    toggle_agent();
    control_start(path, paused, allow_eval);
    if (restore) save_or_restore(FALSE);
    for (int i = 1; i < argc; i++) open_input(argv[i], TRUE);
    if (!current_tab()) blank();
    gtk_main();
    g_unlink(path);
    close(runtime_fd);
    close(fd);
    return 0;
}
