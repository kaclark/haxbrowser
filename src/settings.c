// SPDX-License-Identifier: GPL-3.0-or-later
#ifdef HAX_GTK
#include "browser.h"
#else
#include "platform.h"
#endif
#include <glib/gstdio.h>

static GHashTable *defaults, *stored, *overrides;
static char *path;
typedef struct {
    const char *option, *selector, *property;
} Style;
#define PALETTE(key, selector)                                                                          \
    {"colors." key ".bg", selector, "background-color"}, {"colors." key ".fg", selector, "color"}
#define TAB "#shell notebook > header > tabs > tab"
static const Style styles[] = {
    PALETTE("tabs.even", TAB ":nth-child(even)"),
    PALETTE("tabs.odd", TAB ":nth-child(odd)"),
    PALETTE("tabs.selected.even", TAB ":nth-child(even):checked"),
    PALETTE("tabs.selected.odd", TAB ":nth-child(odd):checked"),
    {"colors.tabs.bar.bg", "#shell notebook > header", "background-color"},
    PALETTE("statusbar.normal", "#shell #bar"),
    PALETTE("statusbar.command", "#shell #cmd"),
    PALETTE("statusbar.insert", "#shell #mode.insert"),
    PALETTE("statusbar.caret", "#shell #mode.caret"),
    PALETTE("statusbar.passthrough", "#shell #mode.passthrough"),
    PALETTE("statusbar.private", "#shell #bar.private"),
    {"colors.completion.even.bg", "#shell #completion", "background-color"},
    {"colors.completion.fg", "#shell #completion", "color"},
    {"colors.statusbar.url.fg", "#shell #status", "color"},
    {"fonts.completion.entry", "#shell #completion", "font"},
    {"fonts.statusbar", "#shell #bar, #shell #cmd", "font"},
    {"fonts.tabs.selected", TAB ":checked", "font"},
    {"fonts.tabs.unselected", TAB, "font"},
};
#undef TAB
#undef PALETTE

#ifdef HAX_GTK
static void theme(void) {
    static GtkCssProvider *base, *user;
    if (!base) {
        base = gtk_css_provider_new();
        user = gtk_css_provider_new();
        gtk_css_provider_load_from_resource(base, "/hax/chrome.css");
        gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(base),
                                                  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
        gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(user),
                                                  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
    }
    g_autoptr(GString) css = g_string_new(NULL);
    for (guint i = 0; i < G_N_ELEMENTS(styles); i++) {
        const Style *style = &styles[i];
        const char *value = setting(style->option);
        if (!*value || strpbrk(value, "{};")) continue;
        GdkRGBA color;
        if (!eq(style->property, "font") && !gdk_rgba_parse(&color, value)) continue;
        g_string_append_printf(css, "%s{%s:%s;}\n", style->selector, style->property, value);
    }
    g_autoptr(GError) err = NULL;
    if (!gtk_css_provider_load_from_data(user, css->str, -1, &err)) notice("Theme: %s", err->message);
}

#endif
static const char *fallbacks[][2] = {{"url.default_page", "about:blank"},
                                     {"url.start_pages", ""},
                                     {"url.auto_search", "naive"},
                                     {"url.searchengines.DEFAULT", "https://duckduckgo.com/?q={}"},
                                     {"session.default_name", "default"},
                                     {"auto_save.session", "false"},
                                     {"content.autoplay", "false"},
                                     {"content.autolinks", "true"},
#ifdef HAX_PASSWORDS
                                     {"content.passwords", "true"},
#endif
                                     {"content.images", "true"},
                                     {"content.javascript.enabled", "true"},
                                     {"content.javascript.can_open_tabs_automatically", "false"},
                                     {"content.javascript.clipboard", "none"},
                                     {"content.javascript.alert", "true"},
                                     {"content.javascript.prompt", "true"},
                                     {"content.local_storage", "true"},
                                     {"content.webgl", "true"},
                                     {"content.mute", "false"},
                                     {"content.cookies.accept", "all"},
                                     {"content.cookies.store", "true"},
                                     {"content.headers.user_agent", ""},
                                     {"content.headers.accept_language", ""},
                                     {"content.default_encoding", "UTF-8"},
                                     {"content.user_stylesheets", ""},
                                     {"content.blocking.enabled", "true"},
                                     {"content.blocking.hosts.lists", ""},
                                     {"content.blocking.hosts.block_subdomains", "true"},
                                     {"content.blocking.whitelist", ""},
                                     {"content.blocking.adblock.lists", ""},
                                     {"content.print_element_backgrounds", "true"},
                                     {"content.desktop_capture", "ask"},
                                     {"content.notifications.enabled", "ask"},
                                     {"content.geolocation", "ask"},
                                     {"content.media.audio_capture", "ask"},
                                     {"content.media.video_capture", "ask"},
                                     {"content.media.audio_video_capture", "ask"},
                                     {"content.proxy", "system"},
                                     {"completion.show", "auto"},
                                     {"completion.cmd_history_max_items", "100"},
                                     {"completion.min_chars", "0"},
                                     {"completion.use_best_match", "false"},
                                     {"downloads.location.directory", ""},
                                     {"downloads.location.prompt", "false"},
                                     {"tabs.position", "top"},
                                     {"tabs.wrap", "true"},
                                     {"tabs.undo_stack_size", "50"},
                                     {"tabs.background", "false"},
                                     {"tabs.last_close", "startpage"},
                                     {"tabs.tooltips", "true"},
                                     {"tabs.pinned.shrink", "true"},
                                     {"tabs.new_position.unrelated", "last"},
                                     {"tabs.new_position.related", "next"},
                                     {"tabs.title.alignment", "left"},
                                     {"colors.webpage.bg", ""},
                                     {"scrolling.bar", "always"},
                                     {"tabs.favicons.show", "always"},
                                     {"statusbar.position", "bottom"},
                                     {"window.hide_decoration", "false"},
                                     {"zoom.default", "100%"},
                                     {"zoom.text_only", "false"},
                                     {"scrolling.smooth", "false"},
                                     {"search.ignore_case", "smart"},
                                     {"search.wrap", "true"},
                                     {"search.incremental", "true"},
                                     {"hints.chars", "asdfghjkl"},
                                     {"hints.scatter", "true"},
                                     {"hints.mode", "letter"},
                                     {"hints.min_chars", "1"},
                                     {"hints.uppercase", "false"},
                                     {"input.partial_timeout", "2000"},
                                     {"input.insert_mode.auto_enter", "true"},
                                     {"input.insert_mode.auto_leave", "true"},
                                     {"input.insert_mode.leave_on_load", "true"},
                                     {"input.match_counts", "true"},
                                     {"input.links_included_in_focus_chain", "true"},
                                     {"fonts.web.size.default", "16"},
                                     {"fonts.web.size.default_fixed", "13"},
                                     {"fonts.web.size.minimum", "0"},
                                     {"fonts.web.family.standard", "serif"},
                                     {"fonts.web.family.fixed", "monospace"},
                                     {"fonts.web.family.sans_serif", "sans-serif"},
                                     {"fonts.web.family.serif", "serif"},
                                     {"fonts.web.family.cursive", "cursive"},
                                     {"fonts.web.family.fantasy", "fantasy"},
                                     {"editor.command", ""},
                                     {"colors.hints.bg", "#ffe58c"},
                                     {"colors.hints.fg", "#201e28"},
                                     {"aliases.q", "close"},
                                     {"aliases.qa", "quit"},
                                     {"aliases.w", "session-save"},
                                     {"aliases.wq", "quit --save"},
                                     {"aliases.wqa", "quit --save"}};
static GHashTable *table(void) {
    return g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
}
static void put(GHashTable *data, const char *key, const char *value) {
    if (!key || !value) return;
    g_hash_table_replace(data, g_strdup(key), g_strdup(value));
}
const char *setting(const char *name) {
    const char *s = g_hash_table_lookup(overrides, name);
    if (!s) s = g_hash_table_lookup(stored, name);
    if (!s) s = g_hash_table_lookup(defaults, name);
    return s ? s : "";
}
gboolean enabled(const char *name) {
    return !g_ascii_strcasecmp(setting(name), "true");
}
const char *scoped(const char *key, const char *url) {
    GHashTable *layers[] = {overrides, stored};
    g_autofree char *prefix = g_strconcat(key, "@", NULL);
    const char *best = NULL;
    size_t length = 0;
    for (guint i = 0; i < 2; i++) {
        GHashTableIter iter;
        gpointer k, v;
        g_hash_table_iter_init(&iter, layers[i]);
        while (g_hash_table_iter_next(&iter, &k, &v)) {
            if (!g_str_has_prefix(k, prefix)) continue;
            const char *pat = (char *)k + strlen(prefix);
            if (strlen(pat) > length && g_pattern_match_simple(pat, url)) {
                best = v;
                length = strlen(pat);
            }
        }
        if (best) return best;
    }
    return setting(key);
}
const char *alias(const char *name) {
    g_autofree char *k = g_strconcat("aliases.", name, NULL);
    return setting(k);
}
static char *key_name(const char *mode_name, const char *key) {
    g_autofree char *canon = key[0] == '<' ? g_ascii_strdown(key, -1) : g_strdup(key);
    return g_strdup_printf("bind.%s.%s", mode_name, canon);
}
const char *binding(const char *mode_name, const char *key, gboolean *partial) {
    g_autofree char *name = key_name(mode_name, key);
    const char *value = setting(name);
    *partial = FALSE;
    if (*value) return value;
    GHashTable *layers[] = {overrides, stored, defaults};
    for (guint i = 0; i < 3; i++) {
        GHashTableIter it;
        gpointer k;
        g_hash_table_iter_init(&it, layers[i]);
        while (g_hash_table_iter_next(&it, &k, NULL))
            if (g_str_has_prefix(k, name) && *setting(k)) {
                *partial = TRUE;
                return NULL;
            }
    }
    return NULL;
}

static gboolean persist(void) {
    if (browser.private_mode) return TRUE;
    g_autoptr(JsonObject) o = json_object_new();
    GHashTableIter it;
    gpointer k, v;
    g_hash_table_iter_init(&it, stored);
    while (g_hash_table_iter_next(&it, &k, &v))
        setstr(o, k, v);
    g_autofree char *s = encode(o);
    if (!g_file_set_contents(path, s, -1, NULL)) {
        notice("Cannot save settings");
        return FALSE;
    }
    return TRUE;
}

static char *value_string(JsonNode *node) {
    if (json_node_get_value_type(node) == G_TYPE_STRING) return json_node_dup_string(node);
    if (JSON_NODE_HOLDS_ARRAY(node)) {
        JsonArray *a = json_node_get_array(node);
        g_autoptr(GString) s = g_string_new(NULL);
        for (guint i = 0; i < json_array_get_length(a); i++) {
            g_autofree char *part = value_string(json_array_get_element(a, i));
            if (i) g_string_append_c(s, ' ');
            g_string_append(s, part);
        }
        return g_string_free(g_steal_pointer(&s), FALSE);
    }
    return json_to_string(node, FALSE);
}

static gboolean import_python(const char *file) {
    g_autofree char *adapter = resource("/hax/config.py");
    char *argv[] = {"python3", "-I", "-c", adapter, (char *)file, NULL};
    g_autofree char *out = NULL, *err = NULL;
    int code = -1;
    if (!g_spawn_sync(browser.config, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, &out, &err, &code,
                      NULL) ||
        code) {
        notice("Config failed: %s", err ? err : "python3 unavailable");
        return FALSE;
    }
    g_autoptr(JsonNode) root = json_from_string(out, NULL);
    if (!root || !JSON_NODE_HOLDS_ARRAY(root)) {
        notice("Invalid config output");
        return FALSE;
    }
    JsonArray *ops = json_node_get_array(root);
    for (guint i = 0; i < json_array_get_length(ops); i++) {
        JsonArray *op = json_array_get_array_element(ops, i);
        const char *name = json_array_get_string_element(op, 1);
        JsonNode *value = json_array_get_element(op, 2);
        const char *arg = json_array_get_string_element(op, 3);
        if (eq(json_array_get_string_element(op, 0), "bind")) {
            g_autofree char *key = key_name(name, json_node_get_string(value));
            put(overrides, key, arg);
        } else if (JSON_NODE_HOLDS_OBJECT(value)) {
            JsonObject *dict = json_node_get_object(value);
            g_autoptr(GList) keys = json_object_get_members(dict);
            for (GList *it = keys; it; it = it->next) {
                g_autofree char *key = g_strconcat(name, ".", it->data, NULL);
                g_autofree char *strval = value_string(member(dict, it->data));
                put(overrides, key, strval);
            }
        } else {
            g_autofree char *key = g_strconcat(name, *arg ? "@" : "", arg, NULL);
            g_autofree char *strval = value_string(value);
            put(overrides, key, strval);
        }
    }
    return TRUE;
}

void settings_init(void) {
    defaults = table();
    stored = table();
    overrides = table();
    for (guint i = 0; i < G_N_ELEMENTS(styles); i++)
        put(defaults, styles[i].option, "");
    for (guint i = 0; i < G_N_ELEMENTS(fallbacks); i++)
        put(defaults, fallbacks[i][0], fallbacks[i][1]);
    g_autofree char *text = resource("/hax/bindings.tsv");
    g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
    for (int i = 0; lines[i]; i++) {
        g_auto(GStrv) pair = g_strsplit(lines[i], "\t", 3);
        if (g_strv_length(pair) != 3) continue;
        g_autofree char *key = key_name(pair[0], pair[1]);
        put(defaults, key, pair[2]);
    }
    path = g_build_filename(browser.config, "settings.json", NULL);
    g_autofree char *file = NULL;
    if (g_file_get_contents(path, &file, NULL, NULL)) {
        g_autoptr(JsonObject) o = parse_object(file);
        if (!o) g_error("Invalid JSON in %s", path);
        g_autoptr(GList) keys = json_object_get_members(o);
        for (GList *it = keys; it; it = it->next)
            put(stored, it->data, str(o, it->data));
    }
    g_autofree char *py = g_build_filename(browser.config, "config.py", NULL);
    if (g_file_test(py, G_FILE_TEST_IS_REGULAR)) import_python(py);
}

char *search_url(const char *input) {
    g_auto(GStrv) parts = g_strsplit(input, " ", 2);
    g_autofree char *key = g_strconcat("url.searchengines.", parts[0], NULL);
    const char *pattern = setting(key);
    const char *query = pattern[0] && parts[1] ? parts[1] : input;
    if (query == input) pattern = setting("url.searchengines.DEFAULT");
    g_autofree char *q = g_uri_escape_string(query, NULL, FALSE);
    g_auto(GStrv) pieces = g_strsplit(pattern, "{}", -1);
    return g_strjoinv(q, pieces);
}

#ifdef HAX_GTK
void settings_window(Window *window) {
    const char *pos = setting("tabs.position");
    gtk_notebook_set_tab_pos(GTK_NOTEBOOK(window->book), eq(pos, "left")     ? GTK_POS_LEFT
                                                         : eq(pos, "right")  ? GTK_POS_RIGHT
                                                         : eq(pos, "bottom") ? GTK_POS_BOTTOM
                                                                             : GTK_POS_TOP);
    gtk_window_set_decorated(GTK_WINDOW(window->window), !enabled("window.hide_decoration"));
    GtkBox *box = GTK_BOX(gtk_widget_get_parent(window->bar));
    gboolean top = eq(setting("statusbar.position"), "top");
    gtk_box_reorder_child(box, window->bar, top ? 0 : -1);
    gtk_box_reorder_child(box, window->entry, top ? 0 : -1);
}

void settings_apply(Tab *t, const char *url) {
    GdkRGBA color;
    if (!gdk_rgba_parse(&color, setting("colors.webpage.bg"))) gdk_rgba_parse(&color, "white");
    webkit_web_view_set_background_color(t->view, &color);
    WebKitSettings *s = webkit_web_view_get_settings(t->view);
#define ON(k) (!g_ascii_strcasecmp(scoped(k, url), "true"))
    webkit_settings_set_enable_javascript(s, ON("content.javascript.enabled"));
    webkit_settings_set_auto_load_images(s, ON("content.images"));
    webkit_settings_set_enable_html5_local_storage(s, ON("content.local_storage"));
    webkit_settings_set_enable_webgl(s, ON("content.webgl"));
    webkit_settings_set_javascript_can_open_windows_automatically(
        s, ON("content.javascript.can_open_tabs_automatically"));
    webkit_settings_set_javascript_can_access_clipboard(
        s, eq(scoped("content.javascript.clipboard", url), "access"));
    webkit_settings_set_print_backgrounds(s, ON("content.print_element_backgrounds"));
    webkit_settings_set_enable_tabs_to_links(s, ON("input.links_included_in_focus_chain"));
    webkit_settings_set_media_playback_requires_user_gesture(s, !ON("content.autoplay"));
    webkit_settings_set_enable_smooth_scrolling(s, ON("scrolling.smooth"));
    webkit_settings_set_zoom_text_only(s, ON("zoom.text_only"));
    webkit_settings_set_default_charset(s, scoped("content.default_encoding", url));
    const char *ua = scoped("content.headers.user_agent", url);
    webkit_settings_set_user_agent(s, *ua ? ua : NULL);
    webkit_settings_set_default_font_size(s, CLAMP(atoi(setting("fonts.web.size.default")), 1, 200));
    webkit_settings_set_default_monospace_font_size(
        s, CLAMP(atoi(setting("fonts.web.size.default_fixed")), 1, 200));
    webkit_settings_set_minimum_font_size(s, CLAMP(atoi(setting("fonts.web.size.minimum")), 0, 200));
    webkit_settings_set_default_font_family(s, setting("fonts.web.family.standard"));
    webkit_settings_set_monospace_font_family(s, setting("fonts.web.family.fixed"));
    webkit_settings_set_sans_serif_font_family(s, setting("fonts.web.family.sans_serif"));
    webkit_settings_set_serif_font_family(s, setting("fonts.web.family.serif"));
    webkit_settings_set_cursive_font_family(s, setting("fonts.web.family.cursive"));
    webkit_settings_set_fantasy_font_family(s, setting("fonts.web.family.fantasy"));
#undef ON
}

void settings_context(void) {
    theme();
    const char *cookies = setting("content.cookies.accept");
    webkit_cookie_manager_set_accept_policy(webkit_web_context_get_cookie_manager(browser.context),
                                            eq(cookies, "never") ? WEBKIT_COOKIE_POLICY_ACCEPT_NEVER
                                            : eq(cookies, "all")
                                                ? WEBKIT_COOKIE_POLICY_ACCEPT_ALWAYS
                                                : WEBKIT_COOKIE_POLICY_ACCEPT_NO_THIRD_PARTY);
    const char *languages = setting("content.headers.accept_language");
    if (*languages) {
        g_auto(GStrv) langs = g_strsplit(languages, ",", -1);
        webkit_web_context_set_preferred_languages(browser.context, (const char *const *)langs);
    }
    WebKitWebsiteDataManager *manager = webkit_web_context_get_website_data_manager(browser.context);
    const char *proxy = setting("content.proxy");
    if (eq(proxy, "system") || eq(proxy, "none"))
        webkit_website_data_manager_set_network_proxy_settings(
            manager,
            eq(proxy, "system") ? WEBKIT_NETWORK_PROXY_MODE_DEFAULT : WEBKIT_NETWORK_PROXY_MODE_NO_PROXY,
            NULL);
    else if (strstr(proxy, "://")) {
        WebKitNetworkProxySettings *config = webkit_network_proxy_settings_new(proxy, NULL);
        webkit_website_data_manager_set_network_proxy_settings(manager, WEBKIT_NETWORK_PROXY_MODE_CUSTOM,
                                                               config);
        webkit_network_proxy_settings_free(config);
    }
}

#endif
void settings_complete(const char *name) {
    g_autoptr(GList) keys = g_list_sort(g_hash_table_get_keys(defaults), (GCompareFunc)g_strcmp0);
    for (GList *it = keys; it; it = it->next) {
        const char *key = it->data;
        if (!g_str_has_prefix(key, "bind.") && strstr(key, name)) suggest(key, setting(key));
    }
}

#ifdef HAX_GTK
void apply_all(void) {
    settings_context();
    for (GList *it = browser.windows; it; it = it->next) {
        Window *w = it->data;
        settings_window(w);
        GtkNotebook *nb = GTK_NOTEBOOK(w->book);
        for (int i = 0; i < gtk_notebook_get_n_pages(nb); i++) {
            Tab *t = g_object_get_data(G_OBJECT(gtk_notebook_get_nth_page(nb, i)), "tab");
            settings_apply(t, uri(t));
            tab_update(t);
        }
    }
    extensions_reload();
}

#endif
static void dump_settings(gboolean python, gboolean all) {
    g_autoptr(GString) text = g_string_new(python ? "config.load_autoconfig()\n" : "");
    GHashTable *layers[] = {defaults, stored, overrides};
    for (int n = all ? 0 : 1; n < 3; n++) {
        g_autoptr(GList) keys = g_list_sort(g_hash_table_get_keys(layers[n]), (GCompareFunc)g_strcmp0);
        for (GList *it = keys; it; it = it->next) {
            const char *k = it->data;
            if (n == 0 && g_str_has_prefix(k, "bind.")) continue;
            const char *value = setting(k);
            if (python) {
                g_autofree char *a = g_strescape(k, NULL), *b = g_strescape(value, NULL);
                if (g_str_has_prefix(k, "bind.")) {
                    g_auto(GStrv) pair = g_strsplit(a + 5, ".", 2);
                    if (pair[1])
                        g_string_append_printf(text, "config.bind(\"%s\", \"%s\", mode=\"%s\")\n",
                                               pair[1], b, pair[0]);
                } else
                    g_string_append_printf(text, "config.set(\"%s\", \"%s\")\n", a, b);
            } else
                g_string_append_printf(text, "%s   %s\n", k, value);
        }
    }
    if (!python)
        show_text("Settings", text->str);
    else {
        g_autofree char *file = g_build_filename(browser.config, "config.py", NULL);
        if (g_file_test(file, G_FILE_TEST_EXISTS))
            notice("config.py already exists");
        else
            notice("%s",
                   g_file_set_contents(file, text->str, -1, NULL) ? "Wrote config.py" : "Write failed");
    }
}

gboolean configure(const char *cmd, const char *args) {
    if (eq(cmd, "config-write") || eq(cmd, "save")) {
        if (persist()) notice("Settings saved");
        return TRUE;
    }
    if (eq(cmd, "config-diff") || eq(cmd, "config-write-py") || (eq(cmd, "set") && !*args)) {
        dump_settings(eq(cmd, "config-write-py"), eq(cmd, "set"));
        return TRUE;
    }
    if (eq(cmd, "config-source")) {
        g_autofree char *file = g_canonicalize_filename(*args ? args : "config.py", browser.config);
        if (import_python(file)) {
            apply_all();
            notice("Loaded %s", file);
        }
        return TRUE;
    }
    if (eq(cmd, "config-clear")) {
        g_hash_table_remove_all(stored);
        g_hash_table_remove_all(overrides);
        persist();
        apply_all();
        return TRUE;
    }
    gboolean binding_cmd = eq(cmd, "bind") || eq(cmd, "unbind");
    if (!binding_cmd && !eq(cmd, "set") && !g_str_has_prefix(cmd, "config-")) return FALSE;
    gboolean temp = FALSE;
    const char *context = "normal", *pattern = "";
    g_auto(GStrv) words = g_strsplit(args, " ", -1);
    int n = 0;
    while (words[n] && words[n][0] == '-') {
        const char *option = words[n++];
        if (eq(option, "-t") || eq(option, "--temp")) temp = TRUE;
        if (eq(option, "-u") && words[n]) pattern = words[n++];
        if (eq(option, "-m") && words[n]) context = words[n++];
    }
    if (!words[n]) {
        notice("Missing key or setting");
        return TRUE;
    }
    const char *name = words[n++];
    if (*pattern && (eq(name, "content.cookies.accept") || eq(name, "content.proxy"))) {
        notice("%s applies to a whole WebKit profile", name);
        return TRUE;
    }
    g_autofree char *key =
        binding_cmd ? key_name(context, name) : g_strconcat(name, *pattern ? "@" : "", pattern, NULL);
    if (!binding_cmd && g_str_has_suffix(key, "?")) key[strlen(key) - 1] = 0;
    GHashTable *target = temp ? overrides : stored;
    if (eq(cmd, "config-unset")) {
        g_hash_table_remove(overrides, key);
        g_hash_table_remove(stored, key);
    } else {
        g_autofree char *value = NULL;
        if (eq(cmd, "unbind"))
            value = g_strdup("");
        else if (eq(cmd, "config-cycle")) {
            const char *old = *setting(key) ? setting(key) : setting(name);
            if (!words[n])
                value = g_strdup(eq(old, "true") ? "false" : "true");
            else {
                int j = n;
                while (words[j] && !eq(words[j], old))
                    j++;
                value = g_strdup(words[j] && words[j + 1] ? words[j + 1] : words[n]);
            }
        } else if (g_str_has_prefix(cmd, "config-dict-") && words[n]) {
            g_autofree char *dict = g_strconcat(key, ".", words[n++], NULL);
            g_free(key);
            key = g_steal_pointer(&dict);
            if (eq(cmd, "config-dict-remove"))
                value = g_strdup("");
            else
                value = g_strjoinv(" ", words + n);
        } else if (g_str_has_prefix(cmd, "config-list-") && words[n]) {
            g_auto(GStrv) list = g_strsplit(setting(key), " ", -1);
            g_autoptr(GString) s = g_string_new(NULL);
            for (int i = 0; list[i]; i++)
                if (!eq(list[i], words[n])) g_string_append_printf(s, "%s ", list[i]);
            if (eq(cmd, "config-list-add")) g_string_append(s, words[n]);
            value = g_strdup(g_strstrip(s->str));
        } else if (words[n])
            value = g_strjoinv(" ", words + n);
        else {
            notice("%s = %s", key, setting(key));
            return TRUE;
        }
        if (!binding_cmd && !g_hash_table_contains(defaults, name) &&
            !g_str_has_prefix(key, "aliases.") && !g_str_has_prefix(key, "url.searchengines.")) {
            notice("Unsupported setting: %s", name);
            return TRUE;
        }
        if (!temp) g_hash_table_remove(overrides, key);
        put(target, key, value);
    }
    if (!temp) persist();
    if (!binding_cmd) {
        if (eq(name, "zoom.default"))
            view_zoom(current_tab(), CLAMP(atoi(setting(name)), 25, 500) / 100.);
#ifdef HAX_GTK
        if (eq(name, "content.mute")) webkit_web_view_set_is_muted(current_tab()->view, enabled(name));
#endif
        apply_all();
    }
    notice("%s = %s", key, setting(key));
    return TRUE;
}
