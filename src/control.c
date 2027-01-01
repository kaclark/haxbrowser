// SPDX-License-Identifier: GPL-3.0-or-later
#include "browser.h"
#include <glib/gstdio.h>
#include <unistd.h>

typedef struct {
    GSocketConnection *connection;
    GString *input;
    GCancellable *cancel;
    guint timeout, epoch;
    JsonObject *call;
    int tab;
    gint64 deadline;
    char *ready_document;
    char *output;
} Request;

static Request *active;
static gboolean suspended, eval_enabled;
static guint epoch, clients;
static GSocketService *service;

static void release(Request *r) {
    if (r->timeout) g_source_remove(r->timeout);
    g_object_unref(r->connection);
    g_object_unref(r->cancel);
    g_string_free(r->input, TRUE);
    g_free(r->output);
    g_free(r->ready_document);
    g_clear_pointer(&r->call, json_object_unref);
    g_free(r);
    clients--;
}

static gboolean expire(gpointer data) {
    Request *r = data;
    r->timeout = 0;
    g_cancellable_cancel(r->cancel);
    return G_SOURCE_REMOVE;
}

static void written(GObject *stream, GAsyncResult *res, gpointer data) {
    g_output_stream_write_all_finish(G_OUTPUT_STREAM(stream), res, NULL, NULL);
    release(data);
}

// The pending async callback owns r until it returns a reply or schedules the next callback.
static void reply(Request *r, JsonObject *result) {
    if (active == r) active = NULL;
    if (r->timeout) g_source_remove(r->timeout);
    g_clear_object(&r->cancel);
    r->cancel = g_cancellable_new();
    r->timeout = g_timeout_add_seconds(5, expire, r);
    g_autofree char *text = encode(result);
    json_object_unref(result);
    if (strlen(text) >= RESPONSE_LIMIT) text[0] = 0;
    r->output = g_strconcat(*text ? text : "{\"error\":\"Response too large\"}", "\n", NULL);
    GOutputStream *out = g_io_stream_get_output_stream(G_IO_STREAM(r->connection));
    g_output_stream_write_all_async(out, r->output, strlen(r->output), G_PRIORITY_DEFAULT, r->cancel,
                                    written, r);
}

static void fail(Request *r, const char *message) {
    reply(r, failure(message));
}

void control_pause(gboolean paused) {
    suspended = paused;
    epoch++;
    if (active) g_cancellable_cancel(active->cancel);
}

void control_closed(int id) {
    if (active && active->tab == id) g_cancellable_cancel(active->cancel);
}

static gboolean interrupted(Request *r) {
    if (suspended || r->epoch != epoch)
        fail(r, "Agent control paused by user");
    else if (g_cancellable_is_cancelled(r->cancel))
        fail(r, "Operation timed out or tab closed");
    else if (find_tab(r->tab) != current_tab())
        fail(r, "Foreground tab changed. Check tabs.");
    else
        return FALSE;
    return TRUE;
}

static cairo_status_t png_write(void *data, const unsigned char *bytes, unsigned int len) {
    GByteArray *png = data;
    if (png->len + len > 16 * 1024 * 1024) return CAIRO_STATUS_WRITE_ERROR;
    g_byte_array_append(png, bytes, len);
    return CAIRO_STATUS_SUCCESS;
}

static void captured(GObject *source, GAsyncResult *res, gpointer data) {
    Request *r = data;
    g_autoptr(GError) err = NULL;
    cairo_surface_t *surface = webkit_web_view_get_snapshot_finish(WEBKIT_WEB_VIEW(source), res, &err);
    if (interrupted(r)) {
        if (surface) cairo_surface_destroy(surface);
        return;
    }
    if (!surface) return fail(r, err ? err->message : "No image");
    g_autoptr(GByteArray) bytes = g_byte_array_new();
    cairo_status_t status = cairo_surface_write_to_png_stream(surface, png_write, bytes);
    cairo_surface_destroy(surface);
    if (status != CAIRO_STATUS_SUCCESS) return fail(r, "Cannot encode PNG or image exceeds 16 MiB");
    g_autofree char *base64 = g_base64_encode(bytes->data, bytes->len);
    JsonObject *out = json_object_new();
    setstr(out, "png", base64);
    reply(r, out);
}

static void press(WebKitWebView *view, const char *name) {
    GtkWidget *w = GTK_WIDGET(view);
    GdkWindow *window = gtk_widget_get_window(w);
    GdkDisplay *display = gtk_widget_get_display(w);
    guint val = eq(name, "Enter") ? GDK_KEY_Return : gdk_keyval_from_name(name);
    GdkKeymapKey *keys = NULL;
    int n = 0;
    gdk_keymap_get_entries_for_keyval(gdk_keymap_get_for_display(display), val, &keys, &n);
    gtk_widget_grab_focus(w);
    for (int i = 0; i < 2; i++) {
        GdkEvent *e = gdk_event_new(i ? GDK_KEY_RELEASE : GDK_KEY_PRESS);
        e->key.window = g_object_ref(window);
        e->key.keyval = val;
        e->key.time = GDK_CURRENT_TIME;
        if (n) e->key.hardware_keycode = keys[0].keycode;
        gdk_event_set_device(e, gdk_seat_get_keyboard(gdk_display_get_default_seat(display)));
        gtk_widget_event(w, e);
        gdk_event_free(e);
    }
    g_free(keys);
}

// Dispatch to WebKit directly. Coordinates cannot address the browser controls
// or another application, and the user's system pointer stays in place.
static gboolean pointer_event(WebKitWebView *view, JsonObject *args) {
    GtkWidget *w = GTK_WIDGET(view);
    int x = getint(args, "x", -1), y = getint(args, "y", -1);
    if (!gtk_widget_get_mapped(w) || x < 0 || y < 0 || x >= gtk_widget_get_allocated_width(w) ||
        y >= gtk_widget_get_allocated_height(w))
        return FALSE;
    GdkWindow *window = gtk_widget_get_window(w);
    GdkSeat *seat = gdk_display_get_default_seat(gtk_widget_get_display(w));
    GdkEventType types[] = {GDK_MOTION_NOTIFY, GDK_BUTTON_PRESS, GDK_BUTTON_RELEASE};
    int count = eq(str(args, "action"), "click") ? 3 : 1;
    for (int i = 0; i < count; i++) {
        GdkEvent *e = gdk_event_new(types[i]);
        e->any.window = g_object_ref(window);
        if (i == 0) {
            e->motion.x = x;
            e->motion.y = y;
        } else {
            e->button.x = x;
            e->button.y = y;
            e->button.button = 1;
            if (i == 2) e->button.state = GDK_BUTTON1_MASK;
        }
        gdk_event_set_device(e, gdk_seat_get_pointer(seat));
        gtk_widget_event(w, e);
        gdk_event_free(e);
    }
    return TRUE;
}

static gboolean run_page(gpointer data);

static void evaluated(GObject *source, GAsyncResult *res, gpointer data) {
    Request *r = data;
    const char *method = str(r->call, "method");
    g_autoptr(GError) err = NULL;
    g_autoptr(JSCValue) value =
        webkit_web_view_evaluate_javascript_finish(WEBKIT_WEB_VIEW(source), res, &err);
    if (interrupted(r)) return;
    g_autofree char *json = value ? jsc_value_to_json(value, 0) : NULL;
    g_autoptr(JsonObject) result = json ? parse_object(json) : NULL;
    if (eq(method, "wait")) {
        // WebKit can acknowledge a click before it starts the resulting load.
        // Require two matching observations in the same complete document.
        gboolean loading = webkit_web_view_is_loading(WEBKIT_WEB_VIEW(source));
        const char *doc = str(result, "document");
        if (loading || (result && (!*doc || g_strcmp0(doc, r->ready_document)))) {
            g_free(r->ready_document);
            r->ready_document = loading ? NULL : g_strdup(doc);
            g_timeout_add(75, run_page, r);
            return;
        }
        if (result) json_object_remove_member(result, "document");
    }
    if (!result) return fail(r, err ? err->message : "Page unavailable. Wait for loading and retry.");
    if (eq(method, "click") && has(result, "launchApp")) {
        if (!current_tab()->app_menu || !eq(uri(current_tab()), "about:blank"))
            return fail(r, "Web app menu closed");
        return reply(r, pwa_manage("pwa_launch", str(result, "launchApp")));
    }
    if (eq(method, "press")) press(WEBKIT_WEB_VIEW(source), str(obj(r->call, "params"), "key"));
    if (eq(method, "wait")) setobj(result, "tab", tab_info(current_tab()));
    reply(r, json_object_ref(result));
}

static gboolean run_page(gpointer data) {
    Request *r = data;
    if (interrupted(r)) return G_SOURCE_REMOVE;
    WebKitWebView *view = current_tab()->view;
    const char *method = str(r->call, "method");
    JsonObject *params = obj(r->call, "params");
    if (eq(method, "wait")) {
        if (g_get_monotonic_time() >= r->deadline) {
            fail(r, "Wait timed out");
            return G_SOURCE_REMOVE;
        }
        if (webkit_web_view_is_loading(view)) {
            g_clear_pointer(&r->ready_document, g_free);
            g_timeout_add(50, run_page, r);
            return G_SOURCE_REMOVE;
        }
        if (current_tab()->load_error) {
            fail(r, current_tab()->load_error);
            return G_SOURCE_REMOVE;
        }
    }
    g_autofree char *args = encode(params);
    gboolean eval = eq(method, "evaluate");
    // Only the explicit, gated evaluate method executes supplied source.
    g_autofree char *script =
        eval ? g_strdup_printf("({value:(%s\n) ?? null})", str(params, "expression"))
             : g_strdup_printf("hax('%s',%s)", method, args);
    webkit_web_view_evaluate_javascript(view, script, -1, eval ? NULL : WORLD, NULL, r->cancel,
                                        evaluated, r);
    return G_SOURCE_REMOVE;
}

static void manifest_ready(GObject *source, GAsyncResult *res, gpointer data) {
    Request *r = data;
    g_autoptr(JsonObject) info = pwa_finish(source, res);
    if (interrupted(r)) return;
    if (user_busy()) return fail(r, "User is interacting with the browser");
    if (!has(info, "error") && eq(str(r->call, "method"), "pwa_install"))
        return reply(r, pwa_install(info));
    json_object_remove_member(info, "icon");
    reply(r, g_steal_pointer(&info));
}

static void dispatch(Request *r) {
    if (suspended || r->epoch != epoch) return fail(r, "Agent control paused by user");
    if (user_busy()) return fail(r, "User is interacting with the browser");
    if (active) return fail(r, "Browser busy. Retry after the current action.");
    r->call = parse_object(r->input->str);
    if (!r->call) return fail(r, "Invalid JSON object");
    const char *method = str(r->call, "method");
    JsonObject *args = obj(r->call, "params");
    g_autofree char *invalid = validate(method, args);
    if (invalid) return fail(r, invalid);
    if (eq(method, "evaluate") && !eval_enabled) return fail(r, "Browser started without --allow-eval");
    const char *url = str(args, "url");
    if (*url && !web_url(url)) return fail(r, "Expected an HTTP(S) URL without embedded credentials");
    if (eq(method, "handoff")) {
        handoff();
        JsonObject *result = json_object_new();
        setbool(result, "paused", TRUE);
        return reply(r, result);
    }
    if (g_str_has_prefix(method, "pwa_") && browser.private_mode)
        return fail(r, "Web apps disabled in private mode");
    if (eq(method, "pwa_list") || eq(method, "pwa_launch") || eq(method, "pwa_uninstall")) {
        JsonObject *out = pwa_manage(method, str(args, has(args, "keyword") ? "keyword" : "app_id"));
        show_action(method, getint(out, "id", 0));
        return reply(r, out);
    }
    if (eq(method, "undo_close")) {
        g_autoptr(JsonObject) state = g_queue_pop_head(&browser.closed);
        if (!state) return fail(r, "No closed tab");
        Tab *restored = restore_tab(state);
        show_action(method, restored->id);
        return reply(r, tab_info(restored));
    }
    if (eq(method, "cancel_download")) {
        show_action(method, 0);
        if (!cancel_download(getint(args, "transfer", 0)))
            return fail(r, "No matching running download");
        return reply(r, downloads());
    }
    if (eq(method, "downloads")) {
        show_action(method, 0);
        return reply(r, downloads());
    }
    if (eq(method, "bookmarks") || eq(method, "history") || eq(method, "quickmarks")) {
        show_action(method, 0);
        return reply(r, library_query(method, str(args, "text"), getint(args, "offset", 0)));
    }
    if (eq(method, "tabs")) {
        show_action(method, 0);
        return reply(r, list_tabs());
    }
    Tab *tab = has(args, "tab") ? find_tab(getint(args, "tab", 0)) : current_tab();
    if (!tab) return fail(r, "Tab no longer exists");
    if (eq(method, "new_tab")) tab = new_tab(url, NULL);
    show_action(method, tab->id);
    if (eq(method, "close")) {
        if (tab->pinned) return fail(r, "Tab is pinned");
        close_tab(tab);
        return reply(r, list_tabs());
    }
    focus_tab(tab);
    if (eq(method, "clone_tab")) {
        g_autoptr(JsonObject) state = save_tab(tab, TRUE);
        Tab *copy = restore_tab(state);
        return reply(r, tab_info(copy));
    }
    if (eq(method, "download")) {
        download_url(url);
        JsonObject *result = json_object_new();
        setbool(result, "requested", TRUE);
        return reply(r, result);
    }
    if (eq(method, "events")) {
        JsonObject *out = json_object_new();
        JsonArray *events = json_array_new();
        for (GList *it = tab->events.head; it; it = it->next) {
            JsonObject *item = it->data;
            if (getint(item, "seq", 0) > getint(args, "since", 0))
                json_array_add_object_element(events, json_object_ref(item));
        }
        setarr(out, "events", events);
        setint(out, "latest", tab->seq);
        return reply(r, out);
    }
    if (eq(method, "pointer")) {
        if (!pointer_event(tab->view, args)) return fail(r, "Point outside visible web viewport");
    } else if (eq(method, "stop"))
        webkit_web_view_stop_loading(tab->view);
    else if (eq(method, "zoom"))
        webkit_web_view_set_zoom_level(tab->view, getint(args, "percent", 100) / 100.);
    else if (eq(method, "navigate"))
        load_url(tab, url);
    else if (eq(method, "reload"))
        webkit_web_view_reload(tab->view);
    else if (eq(method, "back")) {
        if (!webkit_web_view_can_go_back(tab->view)) return fail(r, "No previous page");
        webkit_web_view_go_back(tab->view);
    } else if (eq(method, "forward")) {
        if (!webkit_web_view_can_go_forward(tab->view)) return fail(r, "No next page");
        webkit_web_view_go_forward(tab->view);
    } else if (!eq(method, "focus") && !eq(method, "new_tab")) {
        active = r;
        r->tab = tab->id;
        r->deadline = g_get_monotonic_time() + 1000 * getint(args, "timeout", 5000);
        if (eq(method, "pwa_info") || eq(method, "pwa_install"))
            pwa_query(tab, eq(method, "pwa_install"), r->cancel, manifest_ready, r);
        else if (eq(method, "screenshot"))
            webkit_web_view_get_snapshot(tab->view, WEBKIT_SNAPSHOT_REGION_VISIBLE,
                                         WEBKIT_SNAPSHOT_OPTIONS_NONE, r->cancel, captured, r);
        else
            run_page(r);
        return;
    }
    reply(r, tab_info(tab));
}

static void read_more(Request *r);
static void received(GObject *stream, GAsyncResult *res, gpointer data) {
    Request *r = data;
    g_autoptr(GBytes) bytes = g_input_stream_read_bytes_finish(G_INPUT_STREAM(stream), res, NULL);
    if (!bytes || !g_bytes_get_size(bytes)) return release(r);
    gsize len;
    const char *chunk = g_bytes_get_data(bytes, &len);
    const char *end = memchr(chunk, '\n', len);
    if (end) len = end - chunk;
    if (memchr(chunk, 0, len) || r->input->len + len >= REQUEST_LIMIT)
        return fail(r, "Invalid or oversized request");
    g_string_append_len(r->input, chunk, len);
    if (!end) return read_more(r);
    g_source_remove(r->timeout);
    r->timeout = g_timeout_add_seconds(24, expire, r);
    dispatch(r);
}

static void read_more(Request *r) {
    GInputStream *in = g_io_stream_get_input_stream(G_IO_STREAM(r->connection));
    g_input_stream_read_bytes_async(in, 4096, G_PRIORITY_DEFAULT, r->cancel, received, r);
}

static gboolean incoming(GSocketService *listener, GSocketConnection *connection, GObject *source,
                         gpointer data) {
    (void)listener;
    (void)source;
    (void)data;
    g_autoptr(GCredentials) peer =
        g_socket_get_credentials(g_socket_connection_get_socket(connection), NULL);
    if (!peer || g_credentials_get_unix_user(peer, NULL) != getuid() || clients >= 32) return TRUE;
    Request *r = g_new0(Request, 1);
    clients++;
    r->connection = g_object_ref(connection);
    r->input = g_string_new(NULL);
    r->cancel = g_cancellable_new();
    r->timeout = g_timeout_add_seconds(5, expire, r);
    r->epoch = epoch;
    read_more(r);
    return TRUE;
}

void control_start(const char *path, gboolean paused, gboolean allow_eval) {
    suspended = paused;
    eval_enabled = allow_eval;
    g_autoptr(GSocketAddress) addr = g_unix_socket_address_new(path);
    g_autoptr(GError) err = NULL;
    service = g_socket_service_new();
    g_unlink(path); // profile lock held by browser
    if (!g_socket_listener_add_address(G_SOCKET_LISTENER(service), addr, G_SOCKET_TYPE_STREAM,
                                       G_SOCKET_PROTOCOL_DEFAULT, NULL, NULL, &err))
        g_error("Cannot bind control socket: %s", err->message);
    g_signal_connect(service, "incoming", G_CALLBACK(incoming), NULL);
    g_socket_service_start(service);
}
