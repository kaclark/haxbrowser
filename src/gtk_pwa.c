// SPDX-License-Identifier: GPL-3.0-or-later
#include "browser.h"
#include <glib/gstdio.h>
#include <errno.h>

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
    return pwa_validate(g_steal_pointer(&info),
                        source == G_OBJECT(current_tab() ? current_tab()->view : NULL));
}

#ifndef __APPLE__
static char *launcher_path(const char *id) {
    g_assert(pwa_valid_id(id));
    return g_strdup_printf("%s/applications/haxbrowser-%s.desktop", g_get_user_data_dir(), id);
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

gboolean launcher_save(JsonObject *info, const char *icon, GError **error) {
    g_autofree char *launcher = launcher_path(str(info, "app_id"));
    g_autofree char *apps = g_path_get_dirname(launcher);
    if (g_mkdir_with_parents(apps, 0700)) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "Cannot create web app directory");
        return FALSE;
    }
    g_autofree char *entry = desktop_entry(info, icon ? icon : "web-browser");
    return g_file_set_contents(launcher, entry, -1, error);
}

gboolean launcher_remove(JsonObject *info) {
    g_autofree char *launcher = launcher_path(str(info, "app_id"));
    return !g_unlink(launcher) || errno == ENOENT;
}
#endif

Tab *launcher_open(JsonObject *info, const char *icon) {
    if (current_tab()) new_window();
    Tab *tab = new_tab(str(info, "start_url"), NULL);
    tab->pwa = json_object_ref(info);
    if (g_file_test(icon, G_FILE_TEST_IS_REGULAR))
        gtk_window_set_icon_from_file(GTK_WINDOW(app.window), icon, NULL);
    refresh();
    gtk_window_present(GTK_WINDOW(app.window));
    return tab;
}

void install_ready(GObject *source, GAsyncResult *res, gpointer prompt_user) {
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

char *app_logo(const char *id, const char *name) {
    g_autofree char *path = pwa_record_path(id, "png");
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
