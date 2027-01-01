// SPDX-License-Identifier: GPL-3.0-or-later
#include "platform.h"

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

char *filter_path(const char *source) {
    if (web_url(source)) {
        g_autofree char *name = g_compute_checksum_for_string(G_CHECKSUM_SHA256, source, -1);
        return g_build_filename(browser.dir, name, NULL);
    }
    if (g_str_has_prefix(source, "file://")) return g_filename_from_uri(source, NULL, NULL);
    return g_canonicalize_filename(source, browser.config);
}

char **filter_sources(void) {
    g_autofree char *s = g_strjoin(" ", "blocked-hosts", setting("content.blocking.hosts.lists"),
                                   setting("content.blocking.adblock.lists"), NULL);
    return g_strsplit(s, " ", -1);
}

char *filter_json(void) {
    g_autoptr(JsonArray) rules = json_array_new();
    if (enabled("content.blocking.enabled")) {
        rule(rules, "doubleclick.net", FALSE);
        rule(rules, "googlesyndication.com", FALSE);
        rule(rules, "googleadservices.com", FALSE);
        g_auto(GStrv) paths = filter_sources();
        for (int i = 0; paths[i]; i++) {
            if (!*paths[i]) continue;
            g_autofree char *file = filter_path(paths[i]), *text = NULL;
            if (file && g_file_get_contents(file, &text, NULL, NULL)) parse_list(rules, text);
        }
        g_auto(GStrv) white = g_strsplit(setting("content.blocking.whitelist"), " ", -1);
        for (int i = 0; white[i]; i++)
            rule(rules, white[i], TRUE);
    }
    if (!json_array_get_length(rules)) return NULL;
    g_autoptr(JsonNode) node = json_node_init_array(json_node_alloc(), rules);
    char *json = json_to_string(node, FALSE);
    return json;
}
