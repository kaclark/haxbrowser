// SPDX-License-Identifier: GPL-3.0-or-later
#include "browser.h"

const char *tab_title(Tab *tab) {
    return webkit_web_view_get_title(tab->view);
}
gboolean view_loading(Tab *tab) {
    return webkit_web_view_is_loading(tab->view);
}
void view_stop(Tab *tab) {
    webkit_web_view_stop_loading(tab->view);
}
void view_reload(Tab *tab) {
    webkit_web_view_reload(tab->view);
}
void view_zoom(Tab *tab, double level) {
    webkit_web_view_set_zoom_level(tab->view, level);
}
gboolean view_back(Tab *tab) {
    if (!webkit_web_view_can_go_back(tab->view)) return FALSE;
    webkit_web_view_go_back(tab->view);
    return TRUE;
}
gboolean view_forward(Tab *tab) {
    if (!webkit_web_view_can_go_forward(tab->view)) return FALSE;
    webkit_web_view_go_forward(tab->view);
    return TRUE;
}

typedef struct {
    ViewReply done;
    gpointer data;
} Capture;

static void evaluated(GObject *source, GAsyncResult *res, gpointer data) {
    g_autofree Capture *request = data;
    g_autoptr(GError) err = NULL;
    g_autoptr(JSCValue) value =
        webkit_web_view_evaluate_javascript_finish(WEBKIT_WEB_VIEW(source), res, &err);
    g_autofree char *json = value ? jsc_value_to_json(value, 0) : NULL;
    request->done(json ? parse_object(json) : NULL, err ? err->message : NULL, request->data);
}

void view_evaluate(Tab *tab, const char *script, gboolean page_world, GCancellable *cancel,
                   ViewReply done, gpointer data) {
    Capture *request = g_new(Capture, 1);
    *request = (Capture){done, data};
    webkit_web_view_evaluate_javascript(tab->view, script, -1, page_world ? NULL : WORLD, NULL, cancel,
                                        evaluated, request);
}

static cairo_status_t png_write(void *data, const unsigned char *bytes, unsigned int len) {
    GByteArray *png = data;
    if (png->len + len > 16 * 1024 * 1024) return CAIRO_STATUS_WRITE_ERROR;
    g_byte_array_append(png, bytes, len);
    return CAIRO_STATUS_SUCCESS;
}

static void captured(GObject *source, GAsyncResult *res, gpointer data) {
    Capture *request = data;
    ViewReply done = request->done;
    data = request->data;
    g_free(request);
    g_autoptr(GError) err = NULL;
    cairo_surface_t *surface = webkit_web_view_get_snapshot_finish(WEBKIT_WEB_VIEW(source), res, &err);
    if (!surface) return done(NULL, err ? err->message : "No image", data);
    g_autoptr(GByteArray) bytes = g_byte_array_new();
    cairo_status_t status = cairo_surface_write_to_png_stream(surface, png_write, bytes);
    cairo_surface_destroy(surface);
    if (status != CAIRO_STATUS_SUCCESS)
        return done(NULL, "Cannot encode PNG or image exceeds 16 MiB", data);
    g_autofree char *base64 = g_base64_encode(bytes->data, bytes->len);
    JsonObject *out = json_object_new();
    setstr(out, "png", base64);
    done(out, NULL, data);
}

void view_press(Tab *tab, const char *name) {
    GtkWidget *w = GTK_WIDGET(tab->view);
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
gboolean view_pointer(Tab *tab, JsonObject *args) {
    GtkWidget *w = GTK_WIDGET(tab->view);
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

void view_capture(Tab *tab, GCancellable *cancel, ViewReply done, gpointer data) {
    Capture *request = g_new(Capture, 1);
    *request = (Capture){done, data};
    webkit_web_view_get_snapshot(tab->view, WEBKIT_SNAPSHOT_REGION_VISIBLE, WEBKIT_SNAPSHOT_OPTIONS_NONE,
                                 cancel, captured, request);
}
