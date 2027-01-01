// SPDX-License-Identifier: GPL-3.0-or-later
#include "platform.h"

Browser browser;

char *resource(const char *path) {
    g_autoptr(GBytes) bytes = g_resources_lookup_data(path, G_RESOURCE_LOOKUP_FLAGS_NONE, NULL);
    g_assert(bytes);
    return g_strndup(g_bytes_get_data(bytes, NULL), g_bytes_get_size(bytes));
}

gboolean web_url(const char *url) {
    g_autoptr(GUri) u = g_uri_parse(url, G_URI_FLAGS_NONE, NULL);
    return u && g_uri_get_host(u) && *g_uri_get_host(u) && !g_uri_get_userinfo(u) &&
           (eq(g_uri_get_scheme(u), "http") || eq(g_uri_get_scheme(u), "https"));
}

void record(Tab *tab, const char *type, const char *detail, int status) {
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
