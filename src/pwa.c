// SPDX-License-Identifier: GPL-3.0-or-later
#include "browser.h"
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

static gboolean valid_id(const char *id) {
    return strlen(id) == 64 && strspn(id, "0123456789abcdef") == 64;
}

static char *record_path(const char *id, const char *ext) {
    g_assert(valid_id(id));
    return g_strdup_printf("%s/webapps/%s.%s", browser.dir, id, ext);
}

static char *launcher_path(const char *id) {
    g_assert(valid_id(id));
    return g_strdup_printf("%s/applications/haxbrowser-%s.desktop", g_get_user_data_dir(), id);
}

static JsonObject *lookup(const char *id) {
    if (!valid_id(id)) return NULL;
    g_autofree char *path = record_path(id, "json");
    g_autofree char *data = NULL;
    if (!g_file_get_contents(path, &data, NULL, NULL)) return NULL;
    g_autoptr(JsonObject) info = parse_object(data);
    if (!info || !eq(id, str(info, "app_id"))) return NULL;
    g_autofree char *key = identity(info);
    return key && eq(key, id) ? g_steal_pointer(&info) : NULL;
}

static JsonArray *installed(void) {
    JsonArray *items = json_array_new();
    g_autofree char *dir = g_build_filename(browser.dir, "webapps", NULL);
    g_autoptr(GDir) folder = g_dir_open(dir, 0, NULL);
    const char *name;
    while (folder && (name = g_dir_read_name(folder))) {
        if (strlen(name) != 69 || !g_str_has_suffix(name, ".json")) continue;
        g_autofree char *id = g_strndup(name, 64);
        JsonObject *info = lookup(id);
        if (info) json_array_add_object_element(items, info);
    }
    return items;
}

void pwa_query(Tab *tab, gboolean with_icon, GCancellable *cancel, GAsyncReadyCallback callback,
               gpointer data) {
    g_autofree char *body = resource("/hax/pwa.js");
    GVariantDict options;
    g_variant_dict_init(&options, NULL);
    g_variant_dict_insert(&options, "withIcon", "i", with_icon);
    g_autoptr(GVariant) args = g_variant_ref_sink(g_variant_dict_end(&options));
    webkit_web_view_call_async_javascript_function(tab->view, body, -1, args, WORLD, NULL, cancel,
                                                   callback, data);
}

JsonObject *pwa_finish(GObject *source, GAsyncResult *res) {
    g_autoptr(GError) err = NULL;
    g_autoptr(JSCValue) value =
        webkit_web_view_call_async_javascript_function_finish(WEBKIT_WEB_VIEW(source), res, &err);
    if (!value) return failure(err ? err->message : "Cannot inspect web app");
    g_autofree char *json = jsc_value_to_json(value, 0);
    g_autoptr(JsonObject) info = json ? parse_object(json) : NULL;
    if (!info) return failure("Invalid manifest response");
    if (has(info, "error")) return g_steal_pointer(&info);
    Tab *tab = current_tab();
    if (!tab || tab->view != WEBKIT_WEB_VIEW(source) || !eq(str(info, "page"), uri(tab)))
        return failure("Page changed while reading manifest");
    g_autoptr(GUri) page = app_url(uri(tab));
    g_autoptr(GUri) start = app_url(str(info, "start_url"));
    g_autofree char *id = identity(info);
    if (!id || !same_origin(page, start)) return failure("Invalid web app origin or scope");
    json_object_remove_member(info, "page");
    setstr(info, "app_id", id);
    g_autoptr(JsonObject) previous = lookup(id);
    setbool(info, "installed", previous != NULL);
    return g_steal_pointer(&info);
}

static char *desktop_entry(JsonObject *info, const char *icon) {
    // Exec has its own quoting rules. GKeyFile handles the additional key-file escaping.
    g_autoptr(GString) command = g_string_new("\"");
    for (const char *p = browser.executable; *p; p++) {
        if (strchr("\"\\$`", *p)) g_string_append_c(command, '\\');
        if (*p == '%') g_string_append_c(command, '%');
        g_string_append_c(command, *p);
    }
    g_string_append_printf(command, "\" --profile %s --app %s", browser.profile, str(info, "app_id"));
    g_autoptr(GKeyFile) entry = g_key_file_new();
    g_key_file_set_string(entry, "Desktop Entry", "Type", "Application");
    g_key_file_set_string(entry, "Desktop Entry", "Name", str(info, "name"));
    g_key_file_set_string(entry, "Desktop Entry", "Comment", str(info, "scope"));
    g_key_file_set_string(entry, "Desktop Entry", "Exec", command->str);
    g_key_file_set_string(entry, "Desktop Entry", "Icon", icon);
    g_key_file_set_string(entry, "Desktop Entry", "Categories", "Network;");
    return g_key_file_to_data(entry, NULL, NULL);
}

JsonObject *pwa_install(JsonObject *info) {
    if (browser.private_mode || !browser.executable) return failure("Web app installation unavailable");
    const char *id = str(info, "app_id");
    g_autofree char *record = record_path(id, "json");
    g_autofree char *icon = record_path(id, "png");
    g_autofree char *launcher = launcher_path(id);
    g_autofree char *dir = g_path_get_dirname(record);
    g_autofree char *apps = g_path_get_dirname(launcher);
    if (g_mkdir_with_parents(dir, 0700) || g_mkdir_with_parents(apps, 0700))
        return failure("Cannot create web app directories");
    gsize size;
    g_autofree guchar *png = g_base64_decode(str(info, "icon"), &size);
    json_object_remove_member(info, "icon");
    setbool(info, "installed", TRUE);
    g_autofree char *data = encode(info);
    g_autofree char *old = NULL;
    g_file_get_contents(record, &old, NULL, NULL);
    g_autoptr(GError) err = NULL;
    if (!g_file_set_contents(record, data, -1, &err)) return failure(err->message);
    gboolean saved =
        png && size && size <= 512 * 1024 && g_file_set_contents(icon, (char *)png, size, NULL);
    g_autofree char *entry = desktop_entry(info, saved ? icon : "web-browser");
    if (!g_file_set_contents(launcher, entry, -1, &err)) {
        if (old)
            g_file_set_contents(record, old, -1, NULL);
        else {
            g_unlink(record);
            if (saved) g_unlink(icon);
        }
        return failure(err->message);
    }
    if (!saved) g_unlink(icon);
    notice("Installed %s · :apps to manage", str(info, "name"));
    return json_object_ref(info);
}

static gboolean remove_file(const char *path) {
    return !g_unlink(path) || errno == ENOENT;
}

JsonObject *pwa_manage(const char *method, const char *id) {
    if (browser.private_mode) return failure("Web apps disabled in private mode");
    if (eq(method, "pwa_list")) {
        JsonObject *out = json_object_new();
        setarr(out, "apps", installed());
        return out;
    }
    g_autoptr(JsonObject) info = lookup(id);
    if (!info) return failure("Unknown web app id");
    g_autofree char *icon = record_path(id, "png");
    if (eq(method, "pwa_uninstall")) {
        g_autofree char *launcher = launcher_path(id);
        g_autofree char *record = record_path(id, "json");
        if (!remove_file(launcher) || !remove_file(icon) || !remove_file(record))
            return failure("Cannot remove web app files");
        setbool(info, "installed", FALSE);
        notice("Removed %s · site data retained", str(info, "name"));
        return g_steal_pointer(&info);
    }
    if (current_tab()) new_window();
    Tab *tab = new_tab(str(info, "start_url"), NULL);
    tab->pwa = g_steal_pointer(&info);
    if (g_file_test(icon, G_FILE_TEST_IS_REGULAR))
        gtk_window_set_icon_from_file(GTK_WINDOW(app.window), icon, NULL);
    refresh();
    gtk_window_present(GTK_WINDOW(app.window));
    return tab_info(tab);
}

static void install_ready(GObject *source, GAsyncResult *res, gpointer prompt_user) {
    g_autoptr(JsonObject) info = pwa_finish(source, res);
    if (has(info, "error")) return notice("%s", str(info, "error"));
    if (prompt_user) {
        gboolean update = json_object_get_boolean_member(info, "installed");
        GtkWidget *dialog = gtk_message_dialog_new(GTK_WINDOW(app.window), GTK_DIALOG_MODAL,
                                                   GTK_MESSAGE_QUESTION, GTK_BUTTONS_CANCEL, "%s %s?",
                                                   update ? "Update" : "Install", str(info, "name"));
        gtk_message_dialog_format_secondary_text(
            GTK_MESSAGE_DIALOG(dialog),
            "%s\n\nAdds a desktop launcher and shares sign-ins and agent control with profile %s.",
            str(info, "start_url"), browser.profile);
        gtk_dialog_add_button(GTK_DIALOG(dialog), update ? "Update and open" : "Install and open",
                              GTK_RESPONSE_ACCEPT);
        browser.dialog = TRUE;
        int result = gtk_dialog_run(GTK_DIALOG(dialog));
        browser.dialog = FALSE;
        gtk_widget_destroy(dialog);
        if (result != GTK_RESPONSE_ACCEPT) return;
        if (!current_tab() || current_tab()->view != WEBKIT_WEB_VIEW(source))
            return notice("Page changed while installing");
    }
    g_autoptr(JsonObject) result = pwa_install(info);
    if (has(result, "error")) return notice("%s", str(result, "error"));
    if (prompt_user) {
        g_autoptr(JsonObject) launched = pwa_manage("pwa_launch", str(info, "app_id"));
        if (has(launched, "error")) notice("%s", str(launched, "error"));
    }
}

void pwa_prompt(void) {
    if (current_tab() && pwa_available(current_tab()))
        pwa_query(current_tab(), TRUE, NULL, install_ready, GINT_TO_POINTER(1));
}

void pwa_complete(const char *query) {
    if (browser.private_mode) return;
    g_autoptr(JsonArray) items = installed();
    for (guint i = 0; i < json_array_get_length(items); i++) {
        JsonObject *info = json_array_get_object_element(items, i);
        const char *id = str(info, "app_id");
        if (g_str_has_prefix(id, query) || strstr(str(info, "name"), query)) {
            g_autofree char *detail = g_strdup_printf("%s · %s", str(info, "name"), str(info, "scope"));
            suggest(id, detail);
        }
    }
}

static char *app_logo(const char *id, const char *name) {
    g_autofree char *path = record_path(id, "png");
    g_autoptr(GdkPixbuf) image = gdk_pixbuf_new_from_file_at_scale(path, 144, 144, TRUE, NULL);
    g_autofree char *png = NULL;
    gsize size;
    if (image && gdk_pixbuf_save_to_buffer(image, &png, &size, "png", NULL, NULL)) {
        g_autofree char *data = g_base64_encode((const guchar *)png, size);
        return g_strdup_printf("<img class=logo alt=\"\" src=\"data:image/png;base64,%s\">", data);
    }
    g_autofree char *initial = g_utf8_substring(name, 0, 1);
    return g_markup_printf_escaped("<span class=logo aria-hidden=true>%s</span>", initial);
}

static void show_apps(JsonArray *items) {
    if (!json_array_get_length(items))
        return show_text("Web apps", "No apps installed. Use :app-install on a web app's page.");
    g_autoptr(GString) html = g_string_new(
        "<style>article{display:flex;align-items:center;gap:20px;padding:20px;"
        "margin:16px 0;background:#191f26;border:1px solid #2b3540;border-radius:16px}"
        ".logo{flex:none;width:72px;height:72px;border-radius:16px;display:grid;place-items:center;"
        "background:#263a40;color:#71e8bf;font-size:32px;font-weight:600;text-transform:uppercase}"
        "article div{min-width:0}strong{font-size:19px}small{display:block;margin:4px 0 10px}"
        "code{color:#71e8bf}article code{color:#96a6b7;font-size:13px}b{color:#71e8bf}</style>"
        "Use <code>:app-open</code> or <code>:app-remove</code> with a unique ID prefix.");
    for (guint i = 0; i < json_array_get_length(items); i++) {
        JsonObject *info = json_array_get_object_element(items, i);
        const char *id = str(info, "app_id"), *name = str(info, "name");
        g_autofree char *logo = app_logo(id, name);
        g_autofree char *details = g_markup_printf_escaped(
            "<div><strong>%s</strong><small>%s</small><code><b>%.8s</b>%s</code></div>", name,
            str(info, "start_url"), id, id + 8);
        g_string_append_printf(html, "<article>%s%s</article>", logo, details);
    }
    show_page("Web apps", html->str);
}

void pwa_command(const char *cmd, const char *args) {
    if (browser.private_mode) return notice("Web apps disabled in private mode");
    if (eq(cmd, "app-install")) return pwa_query(current_tab(), TRUE, NULL, install_ready, NULL);
    g_autoptr(JsonArray) items = installed();
    if (eq(cmd, "apps")) return show_apps(items);
    const char *match = NULL;
    for (guint i = 0; i < json_array_get_length(items); i++) {
        JsonObject *info = json_array_get_object_element(items, i);
        const char *id = str(info, "app_id");
        if (*args && g_str_has_prefix(id, args)) {
            if (match) return notice("Ambiguous app id");
            match = id;
        }
    }
    if (!match) return notice("Specify an installed app id from :apps");
    g_autoptr(JsonObject) out = pwa_manage(eq(cmd, "app-open") ? "pwa_launch" : "pwa_uninstall", match);
    if (has(out, "error")) notice("%s", str(out, "error"));
}
