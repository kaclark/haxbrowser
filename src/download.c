// SPDX-License-Identifier: GPL-3.0-or-later
#include "browser.h"
#include <glib/gstdio.h>

typedef struct {
    int id;
    WebKitDownload *download;
    char *url, *file, *error;
    gboolean done;
} Transfer;
static GList *transfers;
static int serial;

static char *destination(const char *suggestion) {
    const char *dir = setting("downloads.location.directory");
    if (!*dir) dir = g_get_user_special_dir(G_USER_DIRECTORY_DOWNLOAD);
    g_autofree char *fallback = g_build_filename(g_get_home_dir(), "Downloads", NULL);
    if (!dir) dir = fallback;
    g_autofree char *expanded = g_str_has_prefix(dir, "~/")
                                    ? g_build_filename(g_get_home_dir(), dir + 2, NULL)
                                    : g_canonicalize_filename(dir, NULL);
    if (g_mkdir_with_parents(expanded, 0700)) return NULL;
    g_autofree char *name = g_path_get_basename(suggestion);
    if (!*name || name[0] == '.' || eq(name, "/")) return NULL;
    for (int i = 0; i < 10000; i++) {
        g_autofree char *candidate = i ? g_strdup_printf("%d-%s", i, name) : g_strdup(name);
        g_autofree char *path = g_build_filename(expanded, candidate, NULL);
        if (g_file_test(path, G_FILE_TEST_EXISTS | G_FILE_TEST_IS_SYMLINK)) continue;
        GList *it = transfers;
        while (it && g_strcmp0(((Transfer *)it->data)->file, path))
            it = it->next;
        if (!it) return g_steal_pointer(&path);
    }
    return NULL;
}

static gboolean decide(WebKitDownload *dl, const char *suggested, Transfer *t) {
    const char *requested = g_object_get_data(G_OBJECT(dl), "target");
    if (requested) t->file = g_strdup(requested);
    if (!t->file) t->file = destination(suggested);
    if (t->file && enabled("downloads.location.prompt")) {
        GtkWidget *dialog = gtk_file_chooser_dialog_new(
            "Save download", GTK_WINDOW(app.window), GTK_FILE_CHOOSER_ACTION_SAVE, "Cancel",
            GTK_RESPONSE_CANCEL, "Save", GTK_RESPONSE_ACCEPT, NULL);
        g_autofree char *dir = g_path_get_dirname(t->file);
        g_autofree char *file = g_path_get_basename(t->file);
        gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(dialog), dir);
        gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(dialog), file);
        g_clear_pointer(&t->file, g_free);
        browser.dialog = TRUE;
        if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT)
            t->file = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog));
        gtk_widget_destroy(dialog);
        browser.dialog = FALSE;
    }
    g_autofree char *url = t->file ? g_filename_to_uri(t->file, NULL, NULL) : NULL;
    if (!url || g_file_test(t->file, G_FILE_TEST_EXISTS | G_FILE_TEST_IS_SYMLINK))
        webkit_download_cancel(dl);
    else {
        webkit_download_set_allow_overwrite(dl, FALSE);
        webkit_download_set_destination(dl, url);
    }
    return TRUE;
}
static void failed(WebKitDownload *dl, GError *err, Transfer *t) {
    (void)dl;
    t->error = g_strdup(err->message);
}
static void finished(WebKitDownload *dl, Transfer *t) {
    (void)dl;
    t->done = TRUE;
    notice("Download %d · %s", t->id, t->error ? t->error : t->file);
}
static void started(WebKitWebContext *ctx, WebKitDownload *dl, gpointer data) {
    (void)ctx;
    (void)data;
    Transfer *t = g_new0(Transfer, 1);
    t->id = ++serial;
    t->download = g_object_ref(dl);
    t->url = g_strdup(webkit_uri_request_get_uri(webkit_download_get_request(dl)));
    transfers = g_list_prepend(transfers, t);
    g_signal_connect(dl, "decide-destination", G_CALLBACK(decide), t);
    g_signal_connect(dl, "failed", G_CALLBACK(failed), t);
    g_signal_connect(dl, "finished", G_CALLBACK(finished), t);
    notice("Download %d started · :downloads for progress", t->id);
}

void download_init(void) {
    g_signal_connect(browser.context, "download-started", G_CALLBACK(started), NULL);
}

JsonObject *downloads(void) {
    JsonObject *out = json_object_new();
    JsonArray *items = json_array_new();
    setarr(out, "items", items);
    for (GList *it = transfers; it; it = it->next) {
        Transfer *t = it->data;
        JsonObject *item = json_object_new();
        setint(item, "id", t->id);
        setstr(item, "state", t->error ? "failed" : t->done ? "finished" : "running");
        if (t->file) setstr(item, "path", t->file);
        if (t->error) setstr(item, "error", t->error);
        setint(item, "bytes", webkit_download_get_received_data_length(t->download));
        setint(item, "percent", webkit_download_get_estimated_progress(t->download) * 100);
        json_array_add_object_element(items, item);
    }
    return out;
}
gboolean cancel_download(int id) {
    for (GList *it = transfers; it; it = it->next) {
        Transfer *t = it->data;
        if (t->id == id && !t->done) {
            webkit_download_cancel(t->download);
            return TRUE;
        }
    }
    return FALSE;
}
static void save_download(const char *url, const char *target) {
    if (!web_url(url)) {
        notice("Download requires HTTP(S)");
        return;
    }
    WebKitDownload *dl = webkit_web_view_download_uri(current_tab()->view, url);
    if (target)
        g_object_set_data_full(G_OBJECT(dl), "target", g_canonicalize_filename(target, NULL), g_free);
    g_object_unref(dl);
}
void download_url(const char *url) {
    save_download(url, NULL);
}

static void archive_ready(GObject *view, GAsyncResult *result, gpointer data) {
    g_autofree char *path = data;
    g_autoptr(GError) err = NULL;
    if (webkit_web_view_save_to_file_finish(WEBKIT_WEB_VIEW(view), result, &err))
        notice("Saved %s", path);
    else
        notice("Archive failed: %s", err->message);
}
static void forget(Transfer *t) {
    transfers = g_list_remove(transfers, t);
    g_signal_handlers_disconnect_by_data(t->download, t);
    g_object_unref(t->download);
    g_free(t->url);
    g_free(t->file);
    g_free(t->error);
    g_free(t);
}

void download_command(const char *cmd, const char *args) {
    if (eq(cmd, "download")) {
        g_auto(GStrv) words = NULL;
        int argc = 0;
        if (*args && !g_shell_parse_argv(args, &argc, &words, NULL)) {
            notice("Invalid download arguments");
            return;
        }
        const char *dest = NULL, *url = uri(current_tab());
        gboolean archive = FALSE;
        for (int i = 0; i < argc; i++) {
            if (eq(words[i], "--mhtml") || eq(words[i], "-m"))
                archive = TRUE;
            else if ((eq(words[i], "--dest") || eq(words[i], "-d")) && i + 1 < argc) {
                i++;
                dest = words[i];
            } else
                url = words[i];
        }
        if (archive) {
            g_autofree char *path =
                dest ? g_canonicalize_filename(dest, NULL) : destination("page.mhtml");
            if (!path || g_file_test(path, G_FILE_TEST_EXISTS | G_FILE_TEST_IS_SYMLINK)) {
                notice("Cannot create archive");
                return;
            }
            g_autoptr(GFile) file = g_file_new_for_path(path);
            webkit_web_view_save_to_file(current_tab()->view, file, WEBKIT_SAVE_MODE_MHTML, NULL,
                                         archive_ready, g_strdup(path));
            notice("Saving %s", path);
        } else
            save_download(url, dest);
        return;
    }
    if (eq(cmd, "downloads")) {
        g_autoptr(GString) text = g_string_new(NULL);
        for (GList *it = transfers; it; it = it->next) {
            Transfer *t = it->data;
            g_string_append_printf(text, "#%d   %3.0f%%   %s\n%s\n\n", t->id,
                                   webkit_download_get_estimated_progress(t->download) * 100,
                                   t->error  ? t->error
                                   : t->done ? "Finished"
                                             : "Running",
                                   t->file ? t->file : t->url);
        }
        show_text("Downloads", text->len ? text->str : "No downloads");
        return;
    }
    if (eq(cmd, "download-clear")) {
        for (GList *it = transfers, *next; it; it = next) {
            next = it->next;
            Transfer *t = it->data;
            if (t->done) forget(t);
        }
        return;
    }
    for (GList *it = transfers; it; it = it->next) {
        Transfer *t = it->data;
        if (*args && atoi(args) != t->id) continue;
        if (eq(cmd, "download-cancel")) {
            if (t->done) continue;
            webkit_download_cancel(t->download);
        } else if (!t->done)
            notice("Cancel the transfer first");
        else if (eq(cmd, "download-retry"))
            download_url(t->url);
        else if (eq(cmd, "download-remove"))
            forget(t);
        else if (t->error || !t->file)
            notice("Download unavailable");
        else if (eq(cmd, "download-delete")) {
            if (!g_unlink(t->file))
                forget(t);
            else
                notice("Could not delete file");
        } else if (eq(cmd, "download-open")) {
            g_autofree char *url = g_filename_to_uri(t->file, NULL, NULL);
            if (!url || !g_app_info_launch_default_for_uri(url, NULL, NULL)) notice("Cannot open file");
        }
        return;
    }
    notice("No matching download");
}
