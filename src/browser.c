// SPDX-License-Identifier: GPL-3.0-or-later
// Modal commands and bindings adapted from qutebrowser's config/configdata.yml.
#define _GNU_SOURCE
#include "browser.h"
#include <errno.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <signal.h>
#include <sys/file.h>
#include <unistd.h>

Browser browser;
Window *win;
static void blank(void) {
    new_tab("", NULL);
}
char *resource(const char *path) {
    g_autoptr(GBytes) bytes = g_resources_lookup_data(path, G_RESOURCE_LOOKUP_FLAGS_NONE, NULL);
    g_assert(bytes);
    return g_strndup(g_bytes_get_data(bytes, NULL), g_bytes_get_size(bytes));
}

GtkNotebook *book(void) {
    return GTK_NOTEBOOK(app.book);
}
Tab *at(int n) {
    GtkWidget *w = gtk_notebook_get_nth_page(book(), n);
    return w ? g_object_get_data(G_OBJECT(w), "tab") : NULL;
}
Tab *current_tab(void) {
    if (!win) return NULL;
    return at(gtk_notebook_get_current_page(book()));
}
static Window *owner(Tab *tab) {
    return g_object_get_data(G_OBJECT(tab->view), "owner");
}
Tab *find_tab(int id) {
    for (GList *it = browser.windows; it; it = it->next) {
        Window *w = it->data;
        GtkNotebook *nb = GTK_NOTEBOOK(w->book);
        for (int i = 0; i < gtk_notebook_get_n_pages(nb); i++) {
            Tab *t = g_object_get_data(G_OBJECT(gtk_notebook_get_nth_page(nb, i)), "tab");
            if (t->id == id) return t;
        }
    }
    return NULL;
}
const char *uri(Tab *t) {
    const char *url = webkit_web_view_get_uri(t->view);
    return url ? url : "";
}

gboolean web_url(const char *url) {
    g_autoptr(GUri) u = g_uri_parse(url, G_URI_FLAGS_NONE, NULL);
    return u && g_uri_get_host(u) && *g_uri_get_host(u) && !g_uri_get_userinfo(u) &&
           (eq(g_uri_get_scheme(u), "http") || eq(g_uri_get_scheme(u), "https"));
}

JsonObject *tab_info(Tab *t) {
    JsonObject *o = json_object_new();
    setint(o, "id", t->id);
    setint(o, "window", owner(t)->id);
    setbool(o, "pinned", t->pinned);
    if (t->manifest) setbool(o, "manifest", TRUE);
    if (t->pwa) {
        setstr(o, "app_id", str(t->pwa, "app_id"));
        setstr(o, "keyword", str(t->pwa, "keyword"));
        setbool(o, "in_scope", pwa_in_scope(t));
    }
    setbool(o, "muted", webkit_web_view_get_is_muted(t->view));
    json_object_set_double_member(o, "zoom", webkit_web_view_get_zoom_level(t->view));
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
    for (GList *it = browser.windows; it; it = it->next) {
        Window *w = it->data;
        GtkNotebook *nb = GTK_NOTEBOOK(w->book);
        for (int i = 0; i < gtk_notebook_get_n_pages(nb); i++)
            json_array_add_object_element(
                tabs, tab_info(g_object_get_data(G_OBJECT(gtk_notebook_get_nth_page(nb, i)), "tab")));
    }
    setbool(o, "private", browser.private_mode);
    setarr(o, "tabs", tabs);
    setstr(o, "profile", browser.profile);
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

static void resource_started(WebKitWebView *view, WebKitWebResource *res, WebKitURIRequest *req,
                             Tab *tab) {
    (void)view;
    (void)req;
    g_signal_connect(res, "notify::response", G_CALLBACK(response), GINT_TO_POINTER(tab->id));
}

void status(const char *s) {
    if (win && !browser.quitting) gtk_label_set_text(GTK_LABEL(app.status), s);
}
void notice(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    char *line = g_strdup_vprintf(fmt, args);
    va_end(args);
    g_queue_push_tail(&browser.messages, line);
    if (browser.messages.length > 100) g_free(g_queue_pop_head(&browser.messages));
    if (win)
        status(line);
    else
        g_printerr("%s\n", line);
}
gboolean user_busy(void) {
    return !win || browser.dialog || app.mode == COMMAND || app.mode == HINT || app.mode == REGISTER;
}
void show_action(const char *method, int id) {
    g_autofree char *label =
        id ? g_strdup_printf("Agent · %s  #%d", method, id) : g_strdup_printf("Agent · %s", method);
    for (GList *it = browser.windows; it; it = it->next) {
        Window *w = it->data;
        gtk_label_set_text(GTK_LABEL(w->action), label);
    }
}

// Keep the URL, agent activity and takeover control accessible without a tab strip.
static void chrome(Tab *tab) {
    if (!gtk_widget_get_parent(GTK_WIDGET(tab->view))) return;
    Window *w = owner(tab);
    GtkNotebook *nb = GTK_NOTEBOOK(w->book);
    if (gtk_notebook_get_nth_page(nb, gtk_notebook_get_current_page(nb)) != GTK_WIDGET(tab->view))
        return;
    gboolean standalone = gtk_notebook_get_n_pages(nb) == 1 && pwa_in_scope(tab);
    gtk_widget_set_visible(w->install, pwa_available(tab));
    gboolean tabs_visible = gtk_notebook_get_show_tabs(nb);
    if (tabs_visible == !standalone) return;
    GtkWidget *actions = gtk_notebook_get_action_widget(nb, GTK_PACK_END);
    g_object_ref(w->agent);
    gtk_container_remove(GTK_CONTAINER(gtk_widget_get_parent(w->agent)), w->agent);
    gtk_container_add(GTK_CONTAINER(standalone ? w->bar : actions), w->agent);
    g_object_unref(w->agent);
    gtk_notebook_set_show_tabs(nb, !standalone);
}

void refresh(void) {
    Tab *tab = current_tab();
    if (!tab || browser.quitting) return;
    chrome(tab);
    const char *title = pwa_in_scope(tab) ? str(tab->pwa, "name") : webkit_web_view_get_title(tab->view);
    g_autofree char *text =
        g_strdup_printf("%s  —  Haxbrowser [%s]", title && *title ? title : "New tab", browser.profile);
    gtk_window_set_title(GTK_WINDOW(app.window), text);
    g_autofree char *progress =
        webkit_web_view_is_loading(tab->view)
            ? g_strdup_printf("%d%%  ",
                              (int)(webkit_web_view_get_estimated_load_progress(tab->view) * 100))
            : g_strdup("");
    g_autofree char *s =
        g_strdup_printf("%s%s", progress, eq(uri(tab), "about:blank") ? "New tab" : uri(tab));
    status(s);
}

void tab_update(Tab *tab) {
    WebKitWebView *view = tab->view;
    if (browser.quitting) return;
    const char *title = webkit_web_view_get_title(view);
    g_autofree char *label = g_strdup_printf("%d  %s%s%s", tab->id, tab->pinned ? "◆ " : "",
                                             webkit_web_view_get_is_muted(view) ? "⊘ " : "",
                                             title && *title ? title : "New tab");
    cairo_surface_t *surface = webkit_web_view_get_favicon(view);
    gboolean show = surface && !eq(setting("tabs.favicons.show"), "never");
    if (show && cairo_surface_get_type(surface) == CAIRO_SURFACE_TYPE_IMAGE) {
        int width = cairo_image_surface_get_width(surface),
            height = cairo_image_surface_get_height(surface);
        g_autoptr(GdkPixbuf) pixbuf = gdk_pixbuf_get_from_surface(surface, 0, 0, width, height);
        if (pixbuf) {
            g_autoptr(GdkPixbuf) scaled = gdk_pixbuf_scale_simple(pixbuf, 16, 16, GDK_INTERP_BILINEAR);
            gtk_image_set_from_pixbuf(GTK_IMAGE(tab->icon), scaled);
        }
    }
    gtk_widget_set_visible(tab->icon, show);
    gtk_widget_set_visible(tab->close, !tab->pinned);
    gboolean small = tab->pinned && enabled("tabs.pinned.shrink");
    gtk_label_set_width_chars(GTK_LABEL(tab->label), small ? 6 : 17);
    gtk_label_set_max_width_chars(GTK_LABEL(tab->label), small ? 6 : 22);
    gtk_label_set_xalign(GTK_LABEL(tab->label), eq(setting("tabs.title.alignment"), "left") ? 0 : 0.5);
    gtk_widget_set_tooltip_text(tab->label, enabled("tabs.tooltips") ? uri(tab) : NULL);
    gtk_label_set_text(GTK_LABEL(tab->label), label);
    if (current_tab() == tab)
        refresh();
    else
        chrome(tab);
}

static void changed(WebKitWebView *view, GParamSpec *spec, Tab *t) {
    (void)view;
    (void)spec;
    if (gtk_widget_get_parent(GTK_WIDGET(t->view))) tab_update(t);
}
void script(Tab *tab, const char *js) {
    webkit_web_view_evaluate_javascript(tab->view, js, -1, WORLD, NULL, NULL, NULL, NULL);
}

void mode(Mode next) {
    static const char *names[] = {"NORMAL", "INSERT", "COMMAND", "HINT", "CARET", "PASS", "REGISTER"};
    if (app.mode == HINT && next != HINT && current_tab()) script(current_tab(), "hax('unhint')");
    if (app.mode == CARET && next != CARET && current_tab())
        script(current_tab(), "hax('caret',{cmd:'leave'})");
    if (app.reset) {
        g_source_remove(app.reset);
        app.reset = 0;
    }
    if (next != COMMAND) gtk_widget_hide(app.completion);
    app.mode = next;
    app.prefix[0] = 0;
    app.count = 0;
    gtk_label_set_text(GTK_LABEL(app.mode_label), names[next]);
    GtkStyleContext *ctx = gtk_widget_get_style_context(app.mode_label);
    gtk_style_context_remove_class(ctx, "insert");
    gtk_style_context_remove_class(ctx, "caret");
    gtk_style_context_remove_class(ctx, "passthrough");
    if (next == INSERT) gtk_style_context_add_class(ctx, "insert");
    if (next == CARET) gtk_style_context_add_class(ctx, "caret");
    if (next == PASS) gtk_style_context_add_class(ctx, "passthrough");
    if (next == NORMAL)
        gtk_style_context_remove_class(ctx, "input");
    else
        gtk_style_context_add_class(ctx, "input");
    gtk_widget_set_visible(app.bar, next != COMMAND);
    gtk_widget_set_visible(app.entry, next == COMMAND);
}

void toggle_agent(void) {
    browser.paused = !browser.paused;
    control_pause(browser.paused);
    for (GList *it = browser.windows; it; it = it->next) {
        Window *w = it->data;
        GtkStyleContext *ctx = gtk_widget_get_style_context(w->agent);
        if (browser.paused)
            gtk_style_context_add_class(ctx, "paused");
        else
            gtk_style_context_remove_class(ctx, "paused");
        gtk_button_set_label(GTK_BUTTON(w->agent), browser.paused ? "Ⅱ  Paused   ·   Resume  F8"
                                                                  : "●  Agent on   ·   Pause  F8");
        gtk_label_set_text(GTK_LABEL(w->action), browser.paused ? "User control" : "Agent ready");
    }
}

void handoff(void) {
    if (!browser.paused) toggle_agent();
    gtk_label_set_text(GTK_LABEL(app.action), "Your turn · F8 to return control");
}

static void message(WebKitUserContentManager *manager, WebKitJavascriptResult *result, Tab *tab) {
    (void)manager;
    g_autofree char *json = jsc_value_to_json(webkit_javascript_result_get_js_value(result), 0);
    g_autoptr(JsonObject) msg = json ? parse_object(json) : NULL;
    const char *type = str(msg, "type"), *detail = str(msg, "detail");
    if (eq(type, "manifest")) {
        tab->manifest = eq(detail, "yes");
        chrome(tab);
    }
    if (eq(type, "error")) record(tab, type, detail, 0);
    if (eq(type, "notice")) notice("%s", detail);
    if (tab != current_tab() || app.mode == COMMAND) return;
    if (eq(type, "launch") && tab->app_menu && eq(uri(tab), "about:blank"))
        return pwa_command("app-open", detail);
    if (eq(type, "insert") && enabled("input.insert_mode.auto_enter") && app.mode != PASS) mode(INSERT);
    if (eq(type, "normal") &&
        (app.mode == HINT || (app.mode == INSERT && enabled("input.insert_mode.auto_leave"))))
        mode(NORMAL);
    if (eq(type, "yank") || eq(type, "primary")) {
        gtk_clipboard_set_text(
            gtk_clipboard_get(eq(type, "yank") ? GDK_SELECTION_CLIPBOARD : GDK_SELECTION_PRIMARY),
            detail, -1);
        notice("Copied selection");
    }
    if (eq(type, "download") && web_url(detail)) download_url(detail);
    if (eq(type, "background") && web_url(detail)) {
        new_tab(detail, NULL);
        focus_tab(tab);
    }
    if (eq(type, "window") && web_url(detail)) {
        new_window();
        new_tab(detail, NULL);
    }
    if (eq(type, "fill") && web_url(detail)) {
        g_autofree char *line = g_strconcat(":open ", detail, NULL);
        prompt(line);
    }
    if (eq(type, "new") && web_url(detail)) new_tab(detail, NULL);
}

static void loaded(WebKitWebView *view, WebKitLoadEvent event, Tab *tab) {
    (void)view;
    if (event == WEBKIT_LOAD_STARTED) {
        g_clear_pointer(&tab->load_error, g_free);
        if (current_tab() == tab && app.mode != COMMAND && enabled("input.insert_mode.leave_on_load"))
            mode(NORMAL);
    }
    if (event == WEBKIT_LOAD_COMMITTED) {
        tab->manifest = FALSE;
        if (!eq(uri(tab), "about:blank")) tab->app_menu = FALSE;
    }
    if (event == WEBKIT_LOAD_FINISHED) visit(tab);
    if (event == WEBKIT_LOAD_COMMITTED || event == WEBKIT_LOAD_FINISHED) {
        g_autofree char *url = g_strndup(uri(tab), strcspn(uri(tab), "?#"));
        record(tab, event == WEBKIT_LOAD_COMMITTED ? "navigation" : "finished", url, 0);
    }
    if (current_tab() == tab) refresh();
}

static gboolean load_failed(WebKitWebView *view, WebKitLoadEvent event, const char *url, GError *error,
                            Tab *tab) {
    (void)view;
    (void)event;
    (void)url;
    if (!g_error_matches(error, WEBKIT_NETWORK_ERROR, WEBKIT_NETWORK_ERROR_CANCELLED)) {
        g_free(tab->load_error);
        tab->load_error = g_strdup(error->message);
        record(tab, "load-error", error->message, 0);
    }
    return FALSE;
}

void load_url(Tab *tab, const char *url) {
    if (url && *url && !eq(url, "about:blank"))
        webkit_web_view_load_uri(tab->view, url);
    else
        webkit_web_view_load_html(tab->view, browser.home, "about:blank");
}

void focus_tab(Tab *tab) {
    if (win != owner(tab)) {
        win = owner(tab);
        gtk_window_present(GTK_WINDOW(app.window));
    }
    gtk_notebook_set_current_page(book(), gtk_notebook_page_num(book(), GTK_WIDGET(tab->view)));
    gtk_widget_grab_focus(GTK_WIDGET(tab->view));
}

static void switched(GtkNotebook *nb, GtkWidget *page, guint index, gpointer data) {
    (void)nb;
    (void)index;
    (void)data;
    if (browser.quitting || !win || nb != book()) return;
    Tab *t = g_object_get_data(G_OBJECT(page), "tab");
    app.previous = app.selected;
    app.selected = t->id;
    mode(NORMAL);
    gtk_widget_grab_focus(page);
    refresh();
}

static WebKitWebView *popup(WebKitWebView *view, WebKitNavigationAction *action, gpointer data) {
    (void)data;
    if (!webkit_navigation_action_is_user_gesture(action) &&
        !webkit_settings_get_javascript_can_open_windows_automatically(
            webkit_web_view_get_settings(view)))
        return NULL;
    return new_tab(NULL, view)->view;
}

static gboolean policy(WebKitWebView *view, WebKitPolicyDecision *decision,
                       WebKitPolicyDecisionType kind, gpointer data) {
    (void)view;
    (void)data;
    if (kind == WEBKIT_POLICY_DECISION_TYPE_RESPONSE) {
        WebKitResponsePolicyDecision *response_policy = WEBKIT_RESPONSE_POLICY_DECISION(decision);
        if (!webkit_response_policy_decision_is_mime_type_supported(response_policy)) {
            webkit_policy_decision_download(decision);
            return TRUE;
        }
    }
    if (kind != WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION) return FALSE;
    WebKitNavigationAction *a = webkit_navigation_policy_decision_get_navigation_action(
        WEBKIT_NAVIGATION_POLICY_DECISION(decision));
    const char *url = webkit_uri_request_get_uri(webkit_navigation_action_get_request(a));
    Tab *t = g_object_get_data(G_OBJECT(view), "tab");
    if (url && web_url(url)) settings_apply(t, url);
    if (webkit_navigation_action_get_mouse_button(a) == 2 && web_url(url)) {
        webkit_policy_decision_ignore(decision);
        new_tab(url, NULL);
        return TRUE;
    }
    return FALSE;
}

static gboolean script_dialog(WebKitWebView *view, WebKitScriptDialog *dialog, Tab *t) {
    (void)view;
    WebKitScriptDialogType type = webkit_script_dialog_get_dialog_type(dialog);
    if (type == WEBKIT_SCRIPT_DIALOG_ALERT && eq(scoped("content.javascript.alert", uri(t)), "false"))
        return TRUE;
    if (type == WEBKIT_SCRIPT_DIALOG_PROMPT && eq(scoped("content.javascript.prompt", uri(t)), "false"))
        return TRUE;
    return FALSE;
}

static gboolean permission(WebKitWebView *view, WebKitPermissionRequest *request, Tab *t) {
    (void)view;
    const char *option = NULL, *what = NULL;
    if (WEBKIT_IS_GEOLOCATION_PERMISSION_REQUEST(request)) {
        option = "content.geolocation";
        what = "location";
    } else if (WEBKIT_IS_NOTIFICATION_PERMISSION_REQUEST(request)) {
        option = "content.notifications.enabled";
        what = "notifications";
    } else if (WEBKIT_IS_USER_MEDIA_PERMISSION_REQUEST(request)) {
        WebKitUserMediaPermissionRequest *media = WEBKIT_USER_MEDIA_PERMISSION_REQUEST(request);
        gboolean audio = webkit_user_media_permission_is_for_audio_device(media);
        gboolean video = webkit_user_media_permission_is_for_video_device(media);
        if (webkit_user_media_permission_is_for_display_device(media)) {
            option = "content.desktop_capture";
            what = "screen sharing";
        } else if (audio && video) {
            option = "content.media.audio_video_capture";
            what = "camera and microphone";
        } else if (audio) {
            option = "content.media.audio_capture";
            what = "microphone";
        } else {
            option = "content.media.video_capture";
            what = "camera";
        }
    }
    if (!option) return FALSE;
    const char *choice = scoped(option, uri(t));
    gboolean allow = eq(choice, "true");
    if (eq(choice, "ask") && !browser.dialog && t == current_tab()) {
        browser.dialog = TRUE;
        GtkWidget *dialog = gtk_message_dialog_new(
            GTK_WINDOW(app.window), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
            GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE, "Allow %s for this page?", what);
        gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog), "%s", uri(t));
        gtk_dialog_add_buttons(GTK_DIALOG(dialog), "Deny", GTK_RESPONSE_CANCEL, "Allow once",
                               GTK_RESPONSE_OK, NULL);
        gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_CANCEL);
        allow = gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_OK;
        gtk_widget_destroy(dialog);
        browser.dialog = FALSE;
    }
    if (allow)
        webkit_permission_request_allow(request);
    else
        webkit_permission_request_deny(request);
    return TRUE;
}

static void free_tab(gpointer data) {
    Tab *t = data;
    g_queue_clear_full(&t->events, (GDestroyNotify)json_object_unref);
    g_clear_pointer(&t->pwa, json_object_unref);
    g_free(t->load_error);
    g_free(t);
}

void close_tab(Tab *tab) {
    control_closed(tab->id);
    if (web_url(uri(tab))) {
        g_queue_push_head(&browser.closed, save_tab(tab, TRUE));
        if ((int)browser.closed.length > atoi(setting("tabs.undo_stack_size")))
            json_object_unref(g_queue_pop_tail(&browser.closed));
    }
    if (tab == current_tab()) mode(NORMAL);
    if (gtk_notebook_get_n_pages(GTK_NOTEBOOK(owner(tab)->book)) == 1) {
        if (browser.windows->next) {
            gtk_widget_destroy(owner(tab)->window);
            return;
        }
        new_tab("", NULL);
    }
    gtk_widget_destroy(GTK_WIDGET(tab->view));
    refresh();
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
    tab->id = ++browser.last_id;
    g_autoptr(WebKitUserContentManager) manager = webkit_user_content_manager_new();
    g_signal_connect(manager, "script-message-received::hax", G_CALLBACK(message), tab);
    webkit_user_content_manager_register_script_message_handler_in_world(manager, "hax", WORLD);
    tab->view = related ? g_object_new(WEBKIT_TYPE_WEB_VIEW, "user-content-manager", manager,
                                       "related-view", related, NULL)
                        : g_object_new(WEBKIT_TYPE_WEB_VIEW, "user-content-manager", manager,
                                       "web-context", browser.context, NULL);
    GtkWidget *w = GTK_WIDGET(tab->view);
    g_object_set_data_full(G_OBJECT(w), "tab", tab, free_tab);
    g_object_set_data(G_OBJECT(w), "owner", win);
    settings_apply(tab, url ? url : "");
    extensions_attach(tab);
    webkit_web_view_set_zoom_level(tab->view, CLAMP(atoi(setting("zoom.default")), 25, 500) / 100.);
    webkit_web_view_set_is_muted(tab->view, enabled("content.mute"));
    webkit_settings_set_enable_developer_extras(webkit_web_view_get_settings(tab->view), TRUE);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    tab->icon = gtk_image_new();
    gtk_container_add(GTK_CONTAINER(box), tab->icon);
    tab->label = gtk_label_new("New tab");
    gtk_label_set_ellipsize(GTK_LABEL(tab->label), PANGO_ELLIPSIZE_END);
    gtk_label_set_width_chars(GTK_LABEL(tab->label), 17);
    gtk_label_set_max_width_chars(GTK_LABEL(tab->label), 22);
    gtk_label_set_xalign(GTK_LABEL(tab->label), 0);
    gtk_container_add(GTK_CONTAINER(box), tab->label);
    tab->close = button("×", "Close tab (d)", G_CALLBACK(close_tab), tab);
    gtk_container_add(GTK_CONTAINER(box), tab->close);
    gtk_widget_show_all(box);
    gtk_widget_show(w);
    const char *position =
        setting(related ? "tabs.new_position.related" : "tabs.new_position.unrelated");
    int index = eq(position, "next")    ? gtk_notebook_get_current_page(book()) + 1
                : eq(position, "first") ? 0
                                        : -1;
    gtk_notebook_insert_page(book(), w, box, index);
    tab_update(tab);
    gtk_notebook_set_tab_reorderable(book(), w, TRUE);
    g_signal_connect(w, "notify::favicon", G_CALLBACK(changed), tab);
    g_signal_connect(w, "notify::title", G_CALLBACK(changed), tab);
    g_signal_connect(w, "notify::uri", G_CALLBACK(changed), tab);
    g_signal_connect(w, "notify::estimated-load-progress", G_CALLBACK(changed), tab);
    g_signal_connect(w, "load-changed", G_CALLBACK(loaded), tab);
    g_signal_connect(w, "load-failed", G_CALLBACK(load_failed), tab);
    g_signal_connect(w, "resource-load-started", G_CALLBACK(resource_started), tab);
    g_signal_connect(w, "create", G_CALLBACK(popup), NULL);
    g_signal_connect(w, "permission-request", G_CALLBACK(permission), tab);
    g_signal_connect(w, "script-dialog", G_CALLBACK(script_dialog), tab);
    g_signal_connect(w, "decide-policy", G_CALLBACK(policy), NULL);
    g_signal_connect(w, "close", G_CALLBACK(page_closed), tab);
    focus_tab(tab);
    if (!related && url) {
        const char *target = *url ? url : setting("url.default_page");
        load_url(tab, web_url(target) ? target : "");
    }
    return tab;
}

void prompt(const char *initial) {
    mode(COMMAND);
    app.hist_index = -1;
    gtk_entry_set_text(GTK_ENTRY(app.entry), initial);
    gtk_widget_grab_focus(app.entry);
    gtk_editable_set_position(GTK_EDITABLE(app.entry), -1);
}

void open_input(const char *input, gboolean fresh) {
    g_autofree char *url = NULL;
    if (*input && !web_url(input) && !eq(input, "about:blank")) {
        if (g_str_has_prefix(input, "qute://")) {
            const char *name = input + 7;
            if (eq(name, "history"))
                command("history");
            else if (eq(name, "bookmarks"))
                command("bookmark-list");
            else if (eq(name, "settings"))
                command("set");
            else if (eq(name, "downloads"))
                command("downloads");
            else if (eq(name, "version"))
                command("version");
            else
                command("help");
            return;
        }
        if (strstr(input, "://") && !strpbrk(input, " \t")) {
            notice("Invalid or unsupported URL");
            return;
        }
        if (!strpbrk(input, " \t") && (strchr(input, '.') || g_str_has_prefix(input, "localhost")))
            url = g_strconcat("https://", input, NULL);
        else if (!eq(setting("url.auto_search"), "never"))
            url = search_url(input);
        if (!url || !web_url(url)) {
            notice("Invalid address");
            return;
        }
        input = url;
    }
    if (fresh || !current_tab())
        new_tab(input, NULL);
    else
        load_url(current_tab(), input);
}

void show_page(const char *title, const char *html) {
    g_autofree char *safe = g_markup_escape_text(title, -1);
    g_autofree char *page = g_strdup_printf(
        "<!doctype html><meta charset=utf-8>"
        "<meta http-equiv=Content-Security-Policy content=\"default-src 'none'; img-src data:; style-src "
        "'unsafe-inline'\">"
        "<title>%s</title><style>body{font:16px system-ui;background:#101419;color:#dde6ee;"
        "max-width:860px;margin:60px auto;padding:0 25px;overflow-wrap:anywhere}a{color:#71e8bf}"
        "small{color:#93a4b5}pre{white-space:pre-wrap;line-height:1.65}p{padding:8px "
        "0;border-bottom:1px solid #26333d}"
        "h2{text-transform:capitalize}</style><h1>%s</h1>%s",
        safe, safe, html);
    Tab *t = new_tab(NULL, NULL);
    webkit_web_view_load_html(t->view, page, "about:blank");
}
void show_text(const char *title, const char *content) {
    g_autofree char *html = g_markup_printf_escaped("<pre>%s</pre>", content);
    show_page(title, html);
}

void move_tab(Tab *t, Window *target) {
    Window *from = owner(t);
    if (from == target) return;
    GtkWidget *page = g_object_ref(GTK_WIDGET(t->view));
    GtkWidget *label = g_object_ref(gtk_notebook_get_tab_label(GTK_NOTEBOOK(from->book), page));
    gtk_container_remove(GTK_CONTAINER(from->book), page);
    win = target;
    g_object_set_data(G_OBJECT(page), "owner", target);
    gtk_notebook_append_page(book(), page, label);
    gtk_notebook_set_tab_reorderable(book(), page, TRUE);
    g_object_unref(label);
    g_object_unref(page);
    if (!gtk_notebook_get_n_pages(GTK_NOTEBOOK(from->book))) gtk_widget_destroy(from->window);
    focus_tab(t);
    gtk_window_present(GTK_WINDOW(target->window));
}

void quit_browser(gboolean save) {
    if (save || enabled("auto_save.session")) session("session-save", "", TRUE);
    browser.quitting = TRUE;
    if (gtk_main_level()) gtk_main_quit();
}

static gboolean take_focus(GtkWidget *widget, GdkEvent *event, Window *w) {
    (void)widget;
    (void)event;
    win = w;
    if (app.mode == NORMAL) refresh();
    return FALSE;
}

static gboolean before_close(GtkWidget *widget, GdkEvent *event, gpointer data) {
    (void)widget;
    (void)event;
    (void)data;
    if (!browser.windows->next && enabled("auto_save.session")) session("session-save", "", TRUE);
    return FALSE;
}

static void shutdown_window(GtkWidget *widget, Window *w) {
    (void)widget;
    browser.windows = g_list_remove(browser.windows, w);
    if (win == w) win = browser.windows ? browser.windows->data : NULL;
    if (w->reset) g_source_remove(w->reset);
    g_clear_pointer(&w->suggestions, g_ptr_array_unref);
    g_free(w->last);
    g_free(w->hint);
    g_free(w->reg_action);
    g_free(w->draft);
    g_free(w);
    if (win) refresh();
    if (!win) {
        browser.quitting = TRUE;
        if (gtk_main_level()) gtk_main_quit();
    }
}

void new_window(void) {
    win = g_new0(Window, 1);
    app.id = ++browser.last_window;
    browser.windows = g_list_append(browser.windows, win);
    app.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_default_size(GTK_WINDOW(app.window), 1160, 780);
    gtk_widget_set_name(app.window, "shell");
    g_signal_connect(app.window, "delete-event", G_CALLBACK(before_close), NULL);
    g_signal_connect(app.window, "destroy", G_CALLBACK(shutdown_window), win);
    g_signal_connect(app.window, "key-press-event", G_CALLBACK(keypress), win);
    g_signal_connect(app.window, "focus-in-event", G_CALLBACK(take_focus), win);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add(GTK_CONTAINER(app.window), box);
    app.book = gtk_notebook_new();
    gtk_notebook_set_scrollable(book(), TRUE);
    gtk_notebook_set_show_border(book(), FALSE);
    gtk_box_pack_start(GTK_BOX(box), app.book, TRUE, TRUE, 0);
    g_signal_connect_after(app.book, "switch-page", G_CALLBACK(switched), NULL);
    GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    app.install = button("Install app", "Install this web app", G_CALLBACK(pwa_prompt), NULL);
    gtk_widget_set_no_show_all(app.install, TRUE);
    gtk_container_add(GTK_CONTAINER(actions), app.install);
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
    if (browser.private_mode)
        gtk_style_context_add_class(gtk_widget_get_style_context(app.bar), "private");
    app.status = gtk_label_new("");
    gtk_widget_set_name(app.status, "status");
    gtk_label_set_ellipsize(GTK_LABEL(app.status), PANGO_ELLIPSIZE_END);
    gtk_label_set_xalign(GTK_LABEL(app.status), 0);
    app.action = gtk_label_new("");
    gtk_widget_set_name(app.action, "action");
    gtk_container_add(GTK_CONTAINER(app.bar), app.mode_label);
    gtk_box_pack_start(GTK_BOX(app.bar), app.status, TRUE, TRUE, 0);
    gtk_container_add(GTK_CONTAINER(app.bar), app.action);
    gtk_container_add(GTK_CONTAINER(box), app.bar);
    app.completion = gtk_label_new("");
    gtk_widget_set_name(app.completion, "completion");
    gtk_label_set_xalign(GTK_LABEL(app.completion), 0);
    gtk_label_set_ellipsize(GTK_LABEL(app.completion), PANGO_ELLIPSIZE_END);
    gtk_container_add(GTK_CONTAINER(box), app.completion);
    app.entry = gtk_entry_new();
    gtk_widget_set_name(app.entry, "cmd");
    commands_attach();
    gtk_container_add(GTK_CONTAINER(box), app.entry);
    settings_window(win);
    gtk_button_set_label(GTK_BUTTON(app.agent),
                         browser.paused ? "Ⅱ  Paused   ·   Resume  F8" : "●  Agent on   ·   Pause  F8");
    if (browser.paused) gtk_style_context_add_class(gtk_widget_get_style_context(app.agent), "paused");
    gtk_widget_show_all(app.window);
    mode(NORMAL);
}

int main(int argc, char **argv) {
    browser.executable = g_file_read_link("/proc/self/exe", NULL);
    signal(SIGPIPE, SIG_IGN);
    umask(0077);
    gboolean paused = FALSE, allow_eval = FALSE, restore = FALSE, version = FALSE;
    g_autofree char *session_name = NULL, *app_id = NULL;
    GOptionEntry options[] = {
        {"version", 0, 0, G_OPTION_ARG_NONE, &version, "Print browser version", NULL},
        {"app", 0, 0, G_OPTION_ARG_STRING, &app_id, "Launch an installed web app", "KEYWORD"},
        {"session", 0, 0, G_OPTION_ARG_STRING, &session_name, "Load a named session", "NAME"},
        {"private", 0, 0, G_OPTION_ARG_NONE, &browser.private_mode,
         "Use ephemeral site data and history", NULL},
        {"profile", 0, 0, G_OPTION_ARG_STRING, &browser.profile, "Isolated persistent profile", "NAME"},
        {"restore", 0, 0, G_OPTION_ARG_NONE, &restore, "Reopen URLs saved with :session-save", NULL},
        {"paused", 0, 0, G_OPTION_ARG_NONE, &paused, "Initially deny all external actions", NULL},
        {"allow-eval", 0, 0, G_OPTION_ARG_NONE, &allow_eval,
         "Allow trusted clients to execute page JavaScript", NULL},
        {NULL}};
    g_autoptr(GOptionContext) parser = g_option_context_new("[URL ...]");
    g_option_context_add_main_entries(parser, options, NULL);
    g_autoptr(GError) err = NULL;
    if (!g_option_context_parse(parser, &argc, &argv, &err)) {
        g_printerr("%s\n", err->message);
        return 2;
    }
    if (version) {
        g_print("Haxbrowser %s\n", VERSION);
        return 0;
    }
    if (app_id && (browser.private_mode || session_name || restore || argc != 1)) {
        g_printerr("--app requires a persistent profile without session or URL arguments\n");
        return 2;
    }
    if (!browser.profile) browser.profile = g_strdup("default");
    g_autofree char *path = socket_path(browser.profile);
    if (!path) {
        g_printerr("Invalid profile name or private runtime directory\n");
        return 2;
    }
    browser.dir = g_build_filename(g_get_user_data_dir(), "haxbrowser", browser.profile, NULL);
    g_autofree char *cache =
        g_build_filename(g_get_user_cache_dir(), "haxbrowser", browser.profile, NULL);
    g_autofree char *lock = g_build_filename(browser.dir, "lock", NULL);
    g_autofree char *cookies = g_build_filename(browser.dir, "cookies.sqlite", NULL);
    if (g_mkdir_with_parents(browser.dir, 0700)) {
        g_printerr("Cannot create profile\n");
        return 1;
    }
    int fd = open(lock, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (fd < 0 || flock(fd, LOCK_EX | LOCK_NB)) {
        if (app_id && fd >= 0 && errno == EWOULDBLOCK && !paused && !allow_eval) {
            g_autoptr(JsonObject) args = json_object_new();
            setstr(args, "app_id", app_id);
            g_autoptr(JsonObject) response = profile_request(path, "pwa_launch", args);
            if (!has(response, "error")) return 0;
            g_printerr("%s\n", str(response, "error"));
            return 1;
        }
        g_printerr("Profile busy or unavailable. Use haxctl or another --profile.\n");
        return 1;
    }
    g_autofree char *socket_lock = g_strconcat(path, ".lock", NULL);
    int runtime_fd = open(socket_lock, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (runtime_fd < 0 || flock(runtime_fd, LOCK_EX | LOCK_NB)) {
        g_printerr("Control socket is in use. Choose another --profile.\n");
        return 1;
    }
    g_set_prgname("haxbrowser");
    g_set_application_name("Haxbrowser");
    gtk_init(&argc, &argv);
    gtk_icon_theme_add_resource_path(gtk_icon_theme_get_default(), "/hax/icons");
    gtk_window_set_default_icon_name("haxbrowser");
    browser.config = g_build_filename(g_get_user_config_dir(), "haxbrowser", browser.profile, NULL);
    g_mkdir_with_parents(browser.config, 0700);
    settings_init();
    library_init();
    commands_init();
    g_autofree char *home = resource("/hax/home.html");
    g_autofree char *logo = resource("/hax/icons/scalable/apps/haxbrowser.svg");
    GString *page = g_string_new(home);
    g_string_replace(page, "<!-- logo -->", logo, 1);
    browser.home = g_string_free(page, FALSE);
    browser.script = resource("/hax/page.js");
    g_autoptr(WebKitWebsiteDataManager) store =
        browser.private_mode ? webkit_website_data_manager_new_ephemeral()
                             : webkit_website_data_manager_new("base-data-directory", browser.dir,
                                                               "base-cache-directory", cache, NULL);
    browser.context = webkit_web_context_new_with_website_data_manager(store);
    if (!browser.private_mode && enabled("content.cookies.store"))
        webkit_cookie_manager_set_persistent_storage(
            webkit_web_context_get_cookie_manager(browser.context), cookies,
            WEBKIT_COOKIE_PERSISTENT_STORAGE_SQLITE);
    if (!browser.private_mode) {
        g_autofree char *icons = g_build_filename(browser.dir, "icons", NULL);
        webkit_web_context_set_favicon_database_directory(browser.context, icons);
    }
    settings_context();
    download_init();
    extensions_init();
    new_window();
    browser.paused = !paused;
    toggle_agent();
    control_start(path, paused, allow_eval);
    if (app_id) {
        g_autoptr(JsonObject) result = pwa_manage("pwa_launch", app_id);
        if (has(result, "error")) {
            g_printerr("%s\n", str(result, "error"));
            g_unlink(path);
            return 1;
        }
    } else if (session_name || restore || enabled("auto_save.session"))
        session("session-load", session_name ? session_name : "", TRUE);
    if (argc == 1 && !current_tab() && *setting("url.start_pages")) {
        g_auto(GStrv) pages = g_strsplit(setting("url.start_pages"), " ", -1);
        for (int j = 0; pages[j]; j++)
            open_input(pages[j], TRUE);
    }
    for (int i = 1; i < argc; i++) {
        if (argv[i][0] == ':' && !browser.private_mode) {
            if (!current_tab()) blank();
            command(argv[i]);
        } else
            open_input(argv[i], TRUE);
    }
    if (!current_tab() && !browser.quitting) blank();
    if (!browser.quitting) gtk_main();
    g_unlink(path);
    close(runtime_fd);
    close(fd);
    return 0;
}
