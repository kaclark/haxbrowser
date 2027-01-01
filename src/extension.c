// SPDX-License-Identifier: GPL-3.0-or-later
#define _GNU_SOURCE
#include "browser.h"
#include <glib/gstdio.h>
#include <glib-unix.h>
#include <libsoup/soup.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>

static WebKitUserContentFilter *filter;
static GPtrArray *scripts;
static GList *jobs;
static guint generation;
static gboolean compiling;

static void rule(JsonArray *rules, const char *host, gboolean allow) {
    if (!*host || !g_ascii_isalnum(host[0]) || strpbrk(host, " /?#[]*") || eq(host, "0.0.0.0")) return;
    JsonObject *obj_rule = json_object_new(), *trigger = json_object_new(), *action = json_object_new();
    setobj(obj_rule, "trigger", trigger);
    setobj(obj_rule, "action", action);
    setstr(action, "type", allow ? "ignore-previous-rules" : "block");
    if (allow) {
        JsonArray *domains = json_array_new();
        json_array_add_string_element(domains, host);
        setarr(trigger, "if-domain", domains);
        setstr(trigger, "url-filter", ".*");
    } else {
        g_autofree char *escaped = g_regex_escape_string(host, -1);
        g_autofree char *pattern = g_strdup_printf(
            "^https?://%s%s[/:]",
            enabled("content.blocking.hosts.block_subdomains") ? "([^/]+\\.)?" : "", escaped);
        setstr(trigger, "url-filter", pattern);
    }
    json_array_add_object_element(rules, obj_rule);
}

static void parse_list(JsonArray *rules, char *text) {
    if (*g_strstrip(text) == '[') {
        g_autoptr(JsonNode) node = json_from_string(text, NULL);
        if (!node || !JSON_NODE_HOLDS_ARRAY(node)) return;
        JsonArray *arr = json_node_get_array(node);
        for (guint i = 0; i < json_array_get_length(arr); i++)
            json_array_add_element(rules, json_node_copy(json_array_get_element(arr, i)));
        return;
    }
    g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
    for (int i = 0; lines[i]; i++) {
        char *line = g_strstrip(lines[i]);
        if (g_str_has_prefix(line, "||")) line += 2;
        if (g_str_has_prefix(line, "0.0.0.0") || g_str_has_prefix(line, "127.0.0.1") ||
            g_str_has_prefix(line, "::1"))
            line = g_strstrip(line + strcspn(line, " \t"));
        line[strcspn(line, "#^ \t")] = 0;
        if (*line && *line != '!' && *line != '@') rule(rules, line, FALSE);
    }
}

static char *list_path(const char *source) {
    if (web_url(source)) {
        g_autofree char *name = g_compute_checksum_for_string(G_CHECKSUM_SHA256, source, -1);
        return g_build_filename(browser.dir, name, NULL);
    }
    if (g_str_has_prefix(source, "file://")) return g_filename_from_uri(source, NULL, NULL);
    return g_canonicalize_filename(source, browser.config);
}

static void refresh_views(void) {
    for (GList *it = browser.windows; it; it = it->next) {
        GtkNotebook *nb = GTK_NOTEBOOK(((Window *)it->data)->book);
        for (int i = 0; i < gtk_notebook_get_n_pages(nb); i++) {
            Tab *t = g_object_get_data(G_OBJECT(gtk_notebook_get_nth_page(nb, i)), "tab");
            extensions_attach(t);
        }
    }
}

static void compiled(GObject *store, GAsyncResult *result, gpointer data) {
    g_autoptr(GError) err = NULL;
    WebKitUserContentFilter *next = webkit_user_content_filter_store_save_finish(
        WEBKIT_USER_CONTENT_FILTER_STORE(store), result, &err);
    if (GPOINTER_TO_UINT(data) != generation) {
        if (next) webkit_user_content_filter_unref(next);
        return;
    }
    compiling = FALSE;
    if (!next) {
        notice("Block list: %s", err->message);
        return;
    }
    if (filter) webkit_user_content_filter_unref(filter);
    filter = next;
    refresh_views();
}

static char **sources(void) {
    g_autofree char *s = g_strjoin(" ", "blocked-hosts", setting("content.blocking.hosts.lists"),
                                   setting("content.blocking.adblock.lists"), NULL);
    return g_strsplit(s, " ", -1);
}
static void filters_reload(void) {
    generation++;
    compiling = FALSE;
    g_autoptr(JsonArray) rules = json_array_new();
    if (enabled("content.blocking.enabled")) {
        rule(rules, "doubleclick.net", FALSE);
        rule(rules, "googlesyndication.com", FALSE);
        rule(rules, "googleadservices.com", FALSE);
        g_auto(GStrv) paths = sources();
        for (int i = 0; paths[i]; i++) {
            if (!*paths[i]) continue;
            g_autofree char *file = list_path(paths[i]), *text = NULL;
            if (file && g_file_get_contents(file, &text, NULL, NULL)) parse_list(rules, text);
        }
        g_auto(GStrv) white = g_strsplit(setting("content.blocking.whitelist"), " ", -1);
        for (int i = 0; white[i]; i++)
            rule(rules, white[i], TRUE);
    }
    if (!json_array_get_length(rules)) {
        if (filter) webkit_user_content_filter_unref(filter);
        filter = NULL;
        refresh_views();
        return;
    }
    g_autoptr(JsonNode) node = json_node_init_array(json_node_alloc(), rules);
    char *json = json_to_string(node, FALSE);
    g_autoptr(GBytes) bytes = g_bytes_new_take(json, strlen(json));
    g_autofree char *directory = g_build_filename(browser.dir, "filters", NULL);
    g_autoptr(WebKitUserContentFilterStore) store = webkit_user_content_filter_store_new(directory);
    compiling = TRUE;
    webkit_user_content_filter_store_save(store, "hosts", bytes, NULL, compiled,
                                          GUINT_TO_POINTER(generation));
}
static void fetched(GObject *session_obj, GAsyncResult *result, gpointer data) {
    g_autoptr(SoupMessage) message = data;
    g_autoptr(GBytes) bytes = soup_session_send_and_read_finish(SOUP_SESSION(session_obj), result, NULL);
    if (!bytes || !SOUP_STATUS_IS_SUCCESSFUL(soup_message_get_status(message))) {
        notice("Block list download failed");
        return;
    }
    const char *file = g_object_get_data(G_OBJECT(message), "path");
    if (g_file_set_contents(file, g_bytes_get_data(bytes, NULL), g_bytes_get_size(bytes), NULL))
        filters_reload();
}

static void load_script(const char *file) {
    g_autofree char *body = NULL;
    if (!g_file_get_contents(file, &body, NULL, NULL)) return;
    g_auto(GStrv) lines = g_strsplit(body, "\n", -1);
    g_autoptr(GPtrArray) include = g_ptr_array_new(), exclude = g_ptr_array_new();
    gboolean start = FALSE, top = FALSE;
    for (int i = 0; lines[i]; i++) {
        char *s = g_strstrip(lines[i]);
        if (!g_str_has_prefix(s, "//")) continue;
        s = g_strstrip(s + 2);
        if (eq(s, "==/UserScript==")) break;
        char *value = g_strstrip(s + strcspn(s, " \t"));
        if (g_str_has_prefix(s, "@match") || g_str_has_prefix(s, "@include"))
            g_ptr_array_add(include, value);
        if (g_str_has_prefix(s, "@exclude")) g_ptr_array_add(exclude, value);
        if (g_str_has_prefix(s, "@run-at")) start = eq(value, "document-start");
        if (g_str_has_prefix(s, "@noframes")) top = TRUE;
    }
    if (!include->len) {
        g_ptr_array_add(include, "https://*/*");
        g_ptr_array_add(include, "http://*/*");
    }
    g_ptr_array_add(include, NULL);
    g_ptr_array_add(exclude, NULL);
    g_autofree char *source =
        g_strconcat("(()=>{const GM_addStyle=css=>{let s=document.createElement('style');"
                    "s.textContent=css;document.documentElement.append(s);};\n",
                    body, "\n})();", NULL);
    WebKitUserScript *user = webkit_user_script_new(
        source, top ? WEBKIT_USER_CONTENT_INJECT_TOP_FRAME : WEBKIT_USER_CONTENT_INJECT_ALL_FRAMES,
        start ? WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START : WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_END,
        (const char *const *)include->pdata, (const char *const *)exclude->pdata);
    g_ptr_array_add(scripts, user);
}

void extensions_attach(Tab *t) {
    WebKitUserContentManager *manager = webkit_web_view_get_user_content_manager(t->view);
    webkit_user_content_manager_remove_all_filters(manager);
    if (filter) webkit_user_content_manager_add_filter(manager, filter);
    webkit_user_content_manager_remove_all_scripts(manager);
    WebKitUserScript *injected =
        webkit_user_script_new_for_world(browser.script, WEBKIT_USER_CONTENT_INJECT_TOP_FRAME,
                                         WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START, WORLD, NULL, NULL);
    webkit_user_content_manager_add_script(manager, injected);
    webkit_user_script_unref(injected);
    for (guint i = 0; i < scripts->len; i++)
        webkit_user_content_manager_add_script(manager, scripts->pdata[i]);
    webkit_user_content_manager_remove_all_style_sheets(manager);
    if (enabled("content.autolinks")) {
        g_autofree char *source = resource("/hax/autolinks.js");
        WebKitUserScript *links = webkit_user_script_new_for_world(
            source, WEBKIT_USER_CONTENT_INJECT_TOP_FRAME, WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_END,
            WORLD, NULL, NULL);
        webkit_user_content_manager_add_script(manager, links);
        webkit_user_script_unref(links);
        WebKitUserStyleSheet *style = webkit_user_style_sheet_new(
            "a.hax-autolink{color:color-mix(in srgb,currentColor 36%,#5585ff)!important;"
            "text-decoration:underline!important;text-underline-offset:0.15em!important;"
            "overflow-wrap:anywhere}a.hax-autolink:is(:hover,:focus-visible){"
            "text-decoration-thickness:2px!important}",
            WEBKIT_USER_CONTENT_INJECT_TOP_FRAME, WEBKIT_USER_STYLE_LEVEL_USER, NULL, NULL);
        webkit_user_content_manager_add_style_sheet(manager, style);
        webkit_user_style_sheet_unref(style);
    }
    if (eq(setting("scrolling.bar"), "never")) {
        WebKitUserStyleSheet *style = webkit_user_style_sheet_new(
            "::-webkit-scrollbar{display:none!important}", WEBKIT_USER_CONTENT_INJECT_ALL_FRAMES,
            WEBKIT_USER_STYLE_LEVEL_USER, NULL, NULL);
        webkit_user_content_manager_add_style_sheet(manager, style);
        webkit_user_style_sheet_unref(style);
    }
    g_auto(GStrv) paths = g_strsplit(setting("content.user_stylesheets"), " ", -1);
    for (int i = 0; paths[i]; i++) {
        g_autofree char *file = g_canonicalize_filename(paths[i], browser.config), *css = NULL;
        if (!g_file_get_contents(file, &css, NULL, NULL)) continue;
        WebKitUserStyleSheet *sheet = webkit_user_style_sheet_new(
            css, WEBKIT_USER_CONTENT_INJECT_ALL_FRAMES, WEBKIT_USER_STYLE_LEVEL_USER, NULL, NULL);
        webkit_user_content_manager_add_style_sheet(manager, sheet);
        webkit_user_style_sheet_unref(sheet);
    }
}

void extensions_reload(void) {
    g_ptr_array_set_size(scripts, 0);
    g_autofree char *dir = g_build_filename(browser.config, "greasemonkey", NULL);
    g_autoptr(GDir) folder = g_dir_open(dir, 0, NULL);
    const char *name;
    while (folder && (name = g_dir_read_name(folder))) {
        if (!g_str_has_suffix(name, ".js")) continue;
        g_autofree char *path = g_build_filename(dir, name, NULL);
        load_script(path);
    }
    filters_reload();
    refresh_views();
}
void extensions_init(void) {
    scripts = g_ptr_array_new_with_free_func((GDestroyNotify)webkit_user_script_unref);
    extensions_reload();
    // Make the compiled filter available before the first view starts loading.
    while (compiling)
        g_main_context_iteration(NULL, TRUE);
}

typedef struct {
    char *dir, *file, *action;
    int tab, fd;
    guint watcher;
    GString *commands;
} Job;

static gboolean fifo_read(gint fd, GIOCondition condition, gpointer data) {
    (void)condition;
    Job *job = data;
    char buf[4096];
    ssize_t n;
    while ((n = read(fd, buf, sizeof buf)) > 0) {
        g_string_append_len(job->commands, buf, n);
        if (job->commands->len > 1024 * 1024) {
            g_string_truncate(job->commands, 0);
            notice("Userscript command buffer full");
        }
    }
    return G_SOURCE_CONTINUE;
}

static void complete(GObject *source, GAsyncResult *result, gpointer data) {
    Job *job = data;
    g_autoptr(GError) err = NULL;
    gboolean ok = g_subprocess_wait_check_finish(G_SUBPROCESS(source), result, &err);
    jobs = g_list_remove(jobs, source);
    if (!ok) notice("Process: %s", err->message);
    if (job->fd >= 0) {
        g_source_remove(job->watcher);
        fifo_read(job->fd, G_IO_IN, job);
        g_autoptr(GString) commands = job->commands;
        close(job->fd);
        if (ok && find_tab(job->tab)) {
            focus_tab(find_tab(job->tab));
            g_auto(GStrv) lines = g_strsplit(commands->str, "\n", -1);
            for (int i = 0; lines[i] && win && !browser.quitting; i++)
                if (*lines[i]) command(lines[i]);
        }
    } else if (ok && job->file && find_tab(job->tab)) {
        g_autofree char *text = NULL;
        if (g_file_get_contents(job->file, &text, NULL, NULL)) {
            Tab *t = find_tab(job->tab);
            if (eq(job->action, "edit-text"))
                webkit_web_view_execute_editing_command_with_argument(t->view, "InsertText", text);
            else if (eq(job->action, "edit-url"))
                open_input(g_strstrip(text), FALSE);
            else if (eq(job->action, "cmd-edit"))
                prompt(g_strstrip(text));
            else
                configure("config-source", job->file);
        }
    }
    if (job->dir) {
        g_unlink(job->file);
        g_rmdir(job->dir);
    }
    g_free(job->dir);
    g_free(job->file);
    g_free(job->action);
    g_free(job);
    g_object_unref(source);
}
static void launch(const char *cmd, const char *args) {
    gboolean edit = !eq(cmd, "spawn");
    gboolean userscript =
        !edit && (g_str_has_prefix(args, "-u ") || g_str_has_prefix(args, "--userscript "));
    const char *line = userscript ? strchr(args, ' ') + 1 : args;
    if (edit) {
        line = setting("editor.command");
        if (!*line) line = g_getenv("EDITOR");
        if (!line || !*line) {
            notice("Set editor.command first");
            return;
        }
    }
    g_auto(GStrv) argv = NULL;
    int argc;
    if (!g_shell_parse_argv(line, &argc, &argv, NULL)) {
        notice("Invalid command");
        return;
    }
    g_autoptr(GSubprocessLauncher) launcher = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_NONE);
    Job *job = g_new0(Job, 1);
    job->fd = -1;
    job->tab = current_tab()->id;
    job->action = g_strdup(cmd);
    if (userscript || edit) {
        if (eq(cmd, "config-edit"))
            job->file = g_build_filename(browser.config, "config.py", NULL);
        else {
            job->dir = g_dir_make_tmp("hax-job-XXXXXX", NULL);
            if (!job->dir) goto failure;
            job->file = g_build_filename(job->dir, userscript ? "fifo" : "edit", NULL);
        }
        if (userscript) {
            if (mkfifo(job->file, 0600)) goto failure;
            job->fd = open(job->file, O_RDWR | O_NONBLOCK | O_CLOEXEC);
            if (job->fd < 0) goto failure;
            char *path = g_path_is_absolute(argv[0])
                             ? g_strdup(argv[0])
                             : g_build_filename(browser.config, "userscripts", argv[0], NULL);
            g_free(argv[0]);
            argv[0] = path;
            g_subprocess_launcher_setenv(launcher, "QUTE_FIFO", job->file, TRUE);
            g_subprocess_launcher_setenv(launcher, "QUTE_URL", uri(current_tab()), TRUE);
            g_subprocess_launcher_setenv(launcher, "QUTE_CONFIG_DIR", browser.config, TRUE);
            g_subprocess_launcher_setenv(launcher, "QUTE_DATA_DIR", browser.dir, TRUE);
            const char *title = webkit_web_view_get_title(current_tab()->view);
            g_subprocess_launcher_setenv(launcher, "QUTE_TITLE", title ? title : "", TRUE);
        } else {
            if (job->dir && !g_file_set_contents(job->file, args, -1, NULL)) goto failure;
            gboolean replaced = FALSE;
            for (int i = 0; i < argc; i++)
                if (eq(argv[i], "{}")) {
                    g_free(argv[i]);
                    argv[i] = g_strdup(job->file);
                    replaced = TRUE;
                }
            if (!replaced) {
                argv = g_renew(char *, argv, argc + 2);
                argv[argc] = g_strdup(job->file);
                argv[argc + 1] = NULL;
            }
        }
    }
    GSubprocess *child = g_subprocess_launcher_spawnv(launcher, (const char *const *)argv, NULL);
    if (child) {
        if (job->fd >= 0) {
            job->commands = g_string_new(NULL);
            job->watcher = g_unix_fd_add(job->fd, G_IO_IN, fifo_read, job);
        }
        jobs = g_list_prepend(jobs, child);
        g_subprocess_wait_check_async(child, NULL, complete, job);
        return;
    }
failure:
    notice("Could not start program");
    if (job->fd >= 0) close(job->fd);
    if (job->dir) {
        g_unlink(job->file);
        g_rmdir(job->dir);
    }
    g_free(job->file);
    g_free(job->dir);
    g_free(job->action);
    g_free(job);
}
void extension_command(const char *cmd, const char *args) {
    if (eq(cmd, "adblock-update") || eq(cmd, "greasemonkey-reload")) {
        extensions_reload();
        if (eq(cmd, "adblock-update")) {
            g_autoptr(SoupSession) http = soup_session_new();
            g_auto(GStrv) paths = sources();
            for (int i = 0; paths[i]; i++)
                if (web_url(paths[i])) {
                    SoupMessage *message = soup_message_new("GET", paths[i]);
                    if (!message) continue;
                    g_object_set_data_full(G_OBJECT(message), "path", list_path(paths[i]), g_free);
                    soup_session_send_and_read_async(http, message, G_PRIORITY_DEFAULT, NULL, fetched,
                                                     message);
                }
        }
        notice("Reloaded filters and %u scripts", scripts->len);
    } else if (eq(cmd, "process")) {
        g_autoptr(GString) listing = g_string_new("");
        for (GList *it = jobs; it; it = it->next) {
            const char *pid = g_subprocess_get_identifier(it->data);
            if (!pid) continue;
            g_auto(GStrv) request = g_strsplit(args, " ", 2);
            if (request[0] && request[1] && eq(request[0], pid) && eq(request[1], "terminate"))
                g_subprocess_send_signal(it->data, SIGTERM);
            else if (request[0] && request[1] && eq(request[0], pid) && eq(request[1], "kill"))
                g_subprocess_force_exit(it->data);
            else
                g_string_append_printf(listing, "PID %s\n", pid);
        }
        show_text("Processes", listing->str);
    } else
        launch(cmd, args);
}
