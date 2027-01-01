// SPDX-License-Identifier: GPL-3.0-or-later
#include "platform.h"
#include <errno.h>
#include <glib/gstdio.h>

static GUri *app_url(const char *url) {
    g_autoptr(GUri) u = g_uri_parse(url, G_URI_FLAGS_ENCODED | G_URI_FLAGS_SCHEME_NORMALIZE, NULL);
    if (!u || !g_uri_get_host(u) || !*g_uri_get_host(u) || g_uri_get_userinfo(u)) return NULL;
    const char *host = g_uri_get_host(u);
    if (eq(g_uri_get_scheme(u), "https")) return g_steal_pointer(&u);
    if (!eq(g_uri_get_scheme(u), "http")) return NULL;
    g_autoptr(GInetAddress) ip = g_inet_address_new_from_string(host);
    if (eq(host, "localhost") || g_str_has_suffix(host, ".localhost") ||
        (ip && g_inet_address_get_is_loopback(ip)))
        return g_steal_pointer(&u);
    return NULL;
}

static gboolean same_origin(GUri *a, GUri *b) {
    return a && b && eq(g_uri_get_scheme(a), g_uri_get_scheme(b)) &&
           !g_ascii_strcasecmp(g_uri_get_host(a), g_uri_get_host(b)) &&
           g_uri_get_port(a) == g_uri_get_port(b);
}

static gboolean in_scope(JsonObject *info, const char *url) {
    g_autoptr(GUri) scope = app_url(str(info, "scope"));
    g_autoptr(GUri) target = app_url(url);
    return same_origin(scope, target) && g_str_has_prefix(g_uri_get_path(target), g_uri_get_path(scope));
}

gboolean pwa_in_scope(Tab *tab) {
    return tab->pwa && in_scope(tab->pwa, uri(tab));
}

gboolean pwa_available(Tab *tab) {
    if (browser.private_mode || !tab->manifest || pwa_in_scope(tab)) return FALSE;
    g_autoptr(GUri) page = app_url(uri(tab));
    return page != NULL;
}

// Only a locally derived id can appear in a filename or desktop command.
static char *identity(JsonObject *info) {
    g_autoptr(GUri) id = app_url(str(info, "manifest_id"));
    g_autoptr(GUri) start = app_url(str(info, "start_url"));
    if (!same_origin(id, start) || !in_scope(info, str(info, "start_url")) || !*str(info, "name"))
        return NULL;
    g_autofree char *key = g_strconcat(browser.profile, "\n", str(info, "manifest_id"), NULL);
    return g_compute_checksum_for_string(G_CHECKSUM_SHA256, key, -1);
}

gboolean pwa_valid_id(const char *id) {
    return strlen(id) == 64 && strspn(id, "0123456789abcdef") == 64;
}

char *pwa_record_path(const char *id, const char *ext) {
    g_assert(pwa_valid_id(id));
    return g_strdup_printf("%s/webapps/%s.%s", browser.dir, id, ext);
}

static JsonObject *lookup(const char *id) {
    if (!pwa_valid_id(id)) return NULL;
    g_autofree char *path = pwa_record_path(id, "json");
    g_autofree char *data = NULL;
    if (!g_file_get_contents(path, &data, NULL, NULL)) return NULL;
    g_autoptr(JsonObject) info = parse_object(data);
    if (!info || !eq(id, str(info, "app_id"))) return NULL;
    g_autofree char *key = identity(info);
    return key && eq(key, id) ? g_steal_pointer(&info) : NULL;
}

// Keywords are safe to insert into the command line, including for untrusted manifest names.
static gboolean valid_keyword(const char *word) {
    return *word && strlen(word) <= 48 && g_ascii_isalnum(*word) &&
           strspn(word, "abcdefghijklmnopqrstuvwxyz0123456789-") == strlen(word);
}

static char *first_word(const char *name) {
    g_autofree char *ascii = g_str_to_ascii(name, "C");
    const char *start = ascii;
    while (*start && !g_ascii_isalnum(*start))
        start++;
    const char *end = start;
    while (g_ascii_isalnum(*end) && end - start < 32)
        end++;
    return g_ascii_strdown(start, end - start);
}

static void choose_keyword(JsonObject *info, GHashTable *used) {
    g_autofree char *base = first_word(str(info, "name"));
    if (!*base) {
        g_autoptr(GUri) url = app_url(str(info, "start_url"));
        g_free(base);
        base = first_word(g_uri_get_host(url));
    }
    if (!*base) {
        g_free(base);
        base = g_strdup("app");
    }
    g_autofree char *word = g_strdup(base);
    for (guint n = 2; g_hash_table_contains(used, word); n++) {
        g_free(word);
        word = g_strdup_printf("%s-%u", base, n);
    }
    setstr(info, "keyword", word);
}

static gint by_keyword(gconstpointer a, gconstpointer b) {
    JsonObject *left = (JsonObject *)a, *right = (JsonObject *)b;
    int order = strcmp(str(left, "keyword"), str(right, "keyword"));
    return order ? order : strcmp(str(left, "app_id"), str(right, "app_id"));
}

static JsonArray *installed(void) {
    g_autofree char *dir = g_build_filename(browser.dir, "webapps", NULL);
    g_autoptr(GDir) folder = g_dir_open(dir, 0, NULL);
    g_autoptr(GList) records = NULL;
    const char *name;
    while (folder && (name = g_dir_read_name(folder))) {
        if (strlen(name) != 69 || !g_str_has_suffix(name, ".json")) continue;
        g_autofree char *id = g_strndup(name, 64);
        JsonObject *info = lookup(id);
        if (info) records = g_list_prepend(records, info);
    }

    // Reserve existing keywords first. Backfill old profiles once, keeping shortcuts stable.
    g_autoptr(GHashTable) used = g_hash_table_new(g_str_hash, g_str_equal);
    records = g_list_sort(records, by_keyword);
    for (GList *it = records; it; it = it->next) {
        JsonObject *info = it->data;
        const char *word = str(info, "keyword");
        if (valid_keyword(word) && !g_hash_table_contains(used, word))
            g_hash_table_add(used, (gpointer)word);
        else
            json_object_remove_member(info, "keyword");
    }
    for (GList *it = records; it; it = it->next) {
        JsonObject *info = it->data;
        if (has(info, "keyword")) continue;
        choose_keyword(info, used);
        g_hash_table_add(used, (gpointer)str(info, "keyword"));
        g_autofree char *path = pwa_record_path(str(info, "app_id"), "json");
        g_autofree char *data = encode(info);
        if (!g_file_set_contents(path, data, -1, NULL))
            notice("Could not save keyword for %s", str(info, "name"));
    }
    JsonArray *items = json_array_new();
    records = g_list_sort(records, by_keyword);
    for (GList *it = records; it; it = it->next)
        json_array_add_object_element(items, it->data);
    return items;
}

static gboolean assign_keyword(JsonObject *info) {
    g_autoptr(JsonArray) items = installed();
    g_autoptr(GHashTable) used = g_hash_table_new(g_str_hash, g_str_equal);
    for (guint i = 0; i < json_array_get_length(items); i++) {
        JsonObject *item = json_array_get_object_element(items, i);
        if (eq(str(item, "app_id"), str(info, "app_id"))) {
            setstr(info, "keyword", str(item, "keyword"));
            return TRUE;
        }
        g_hash_table_add(used, (gpointer)str(item, "keyword"));
    }
    choose_keyword(info, used);
    return FALSE;
}

static JsonObject *resolve(const char *query, gboolean removing) {
    g_autofree char *key = g_utf8_casefold(query, -1);
    g_strstrip(key);
    if (!*key) return failure("Choose an app keyword from :apps");
    g_autoptr(JsonArray) items = installed();
    JsonObject *match = NULL;
    gboolean ambiguous = FALSE;
    gboolean legacy = strlen(key) >= 8;
    gboolean full_id = pwa_valid_id(key);
    for (guint i = 0; i < json_array_get_length(items); i++) {
        JsonObject *item = json_array_get_object_element(items, i);
        const char *word = str(item, "keyword"), *id = str(item, "app_id");
        if (eq(key, id) || eq(key, word)) return json_object_ref(item);
        if (full_id) continue;
        g_autofree char *name = g_utf8_casefold(str(item, "name"), -1);
        // A repeated removal of "notes" must never remove "notes-2".
        gboolean prefix = g_str_has_prefix(word, key) || g_str_has_prefix(name, key);
        if (!(eq(key, name) || (legacy && g_str_has_prefix(id, key)) || (!removing && prefix))) continue;
        if (match) ambiguous = TRUE;
        match = item;
    }
    if (ambiguous) return failure("Ambiguous app name. Choose a keyword from :apps");
    return match ? json_object_ref(match) : failure("Unknown web app. See :apps for keywords");
}

JsonObject *pwa_validate(JsonObject *result, gboolean same_view) {
    g_autoptr(JsonObject) info = result;
    if (!info) return failure("Invalid manifest response");
    if (has(info, "error")) return g_steal_pointer(&info);
    Tab *tab = current_tab();
    if (!tab || !same_view || !eq(str(info, "page"), uri(tab)))
        return failure("Page changed while reading manifest");
    g_autoptr(GUri) page = app_url(uri(tab));
    g_autoptr(GUri) start = app_url(str(info, "start_url"));
    g_autofree char *id = identity(info);
    if (!id || !same_origin(page, start)) return failure("Invalid web app origin or scope");
    json_object_remove_member(info, "page");
    setstr(info, "app_id", id);
    setbool(info, "installed", assign_keyword(info));
    return g_steal_pointer(&info);
}

JsonObject *pwa_install(JsonObject *info) {
    if (browser.private_mode || !browser.executable) return failure("Web app installation unavailable");
    const char *id = str(info, "app_id");
    g_autofree char *record = pwa_record_path(id, "json");
    g_autofree char *icon = pwa_record_path(id, "png");
    g_autofree char *dir = g_path_get_dirname(record);
    if (g_mkdir_with_parents(dir, 0700))
        return failure("Cannot create web app directories");
    gsize size;
    g_autofree guchar *png = g_base64_decode(str(info, "icon"), &size);
    json_object_remove_member(info, "icon");
    setbool(info, "installed", TRUE);
    assign_keyword(info);
    g_autofree char *data = encode(info);
    g_autofree char *old = NULL;
    g_file_get_contents(record, &old, NULL, NULL);
    g_autoptr(GError) err = NULL;
    if (!g_file_set_contents(record, data, -1, &err)) return failure(err->message);
    gboolean saved =
        png && size && size <= 512 * 1024 && g_file_set_contents(icon, (char *)png, size, NULL);
    if (!launcher_save(info, saved ? icon : NULL, &err)) {
        if (old)
            g_file_set_contents(record, old, -1, NULL);
        else {
            g_unlink(record);
            if (saved) g_unlink(icon);
        }
        return failure(err->message);
    }
    if (!saved) g_unlink(icon);
    notice("Installed %s · :app-open %s", str(info, "name"), str(info, "keyword"));
    return json_object_ref(info);
}

static gboolean remove_file(const char *path) {
    return !g_unlink(path) || errno == ENOENT;
}

JsonObject *pwa_manage(const char *method, const char *query) {
    if (browser.private_mode) return failure("Web apps disabled in private mode");
    if (eq(method, "pwa_list")) {
        JsonObject *out = json_object_new();
        setarr(out, "apps", installed());
        return out;
    }
    gboolean removing = eq(method, "pwa_uninstall");
    g_autoptr(JsonObject) info = resolve(query, removing);
    if (has(info, "error")) return g_steal_pointer(&info);
    const char *id = str(info, "app_id");
    g_autofree char *icon = pwa_record_path(id, "png");
    if (removing) {
        g_autofree char *record = pwa_record_path(id, "json");
        if (!launcher_remove(info) || !remove_file(icon) || !remove_file(record))
            return failure("Cannot remove web app files");
        setbool(info, "installed", FALSE);
        notice("Removed %s · site data retained", str(info, "name"));
        return g_steal_pointer(&info);
    }
    return tab_info(launcher_open(info, icon));
}

void pwa_prompt(void) {
    if (current_tab() && pwa_available(current_tab()))
        pwa_query(current_tab(), TRUE, NULL, install_ready, GINT_TO_POINTER(1));
}

void pwa_complete(const char *query) {
    if (browser.private_mode) return;
    g_autoptr(JsonArray) items = installed();
    g_autofree char *key = g_utf8_casefold(query, -1);
    for (guint i = 0; i < json_array_get_length(items); i++) {
        JsonObject *info = json_array_get_object_element(items, i);
        const char *word = str(info, "keyword");
        g_autofree char *name = g_utf8_casefold(str(info, "name"), -1);
        if (g_str_has_prefix(word, key) || strstr(name, key)) {
            g_autofree char *detail = g_strdup_printf("%s · %s", str(info, "name"), str(info, "scope"));
            suggest(word, detail);
        }
    }
}

static void show_apps(void) {
    g_autoptr(JsonArray) items = installed();
    if (!json_array_get_length(items))
        return show_text("Web apps", "No apps installed. Use :app-install on a web app's page.");
    g_autoptr(GString) html = g_string_new(
        "<style>body{font-family:sans-serif}h1{margin-bottom:8px;letter-spacing:-1px}"
        "header{color:#aab9c7;font-size:15px}code{color:#71e8bf}"
        "main{display:grid;grid-template-columns:repeat(auto-fill,minmax(min(140px,100%),1fr));"
        "gap:16px;margin:32px 0}button{display:flex;flex-direction:column;align-items:center;"
        "gap:14px;padding:22px 8px 18px;min-width:0;background:#191f26;color:inherit;"
        "border:1px solid #2b3540;border-radius:18px;cursor:pointer;font:600 15px monospace}"
        "button:hover,button:focus-visible{border-color:#71e8bf;background:#20322f;color:#71e8bf}"
        ".logo{width:72px;height:72px;border-radius:16px;display:grid;place-items:center;"
        "background:#263a40;color:#71e8bf;font:600 32px sans-serif;text-transform:uppercase}"
        "button span{max-width:100%;overflow-wrap:anywhere}</style>"
        "<header>Choose an app or type <code>:app-open</code> followed by its keyword.</header><main>");
    for (guint i = 0; i < json_array_get_length(items); i++) {
        JsonObject *info = json_array_get_object_element(items, i);
        const char *id = str(info, "app_id"), *name = str(info, "name");
        g_autofree char *logo = app_logo(id, name);
        g_autofree char *title = g_markup_printf_escaped("%s · %s", name, str(info, "start_url"));
        g_string_append_printf(html, "<button data-app='%s' title='%s'>%s<span>%s</span></button>", id,
                               title, logo, str(info, "keyword"));
    }
    g_string_append(html, "</main>");
    show_page("Web apps", html->str);
    current_tab()->app_menu = TRUE;
}

void pwa_command(const char *cmd, const char *args) {
    if (browser.private_mode) return notice("Web apps disabled in private mode");
    if (eq(cmd, "app-install")) return pwa_query(current_tab(), TRUE, NULL, install_ready, NULL);
    if (eq(cmd, "apps")) return show_apps();
    g_autoptr(JsonObject) out = pwa_manage(eq(cmd, "app-open") ? "pwa_launch" : "pwa_uninstall", args);
    if (has(out, "error")) notice("%s", str(out, "error"));
}
