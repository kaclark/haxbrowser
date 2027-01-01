// SPDX-License-Identifier: GPL-3.0-or-later
#include "browser.h"
#include <glib/gstdio.h>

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

void session_collect(JsonObject *state, JsonArray *tabs, gboolean history) {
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
}
