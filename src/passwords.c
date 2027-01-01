// SPDX-License-Identifier: GPL-3.0-or-later
#include "passwords.h"

typedef struct {
    int tab;
    char *origin, *candidate;
    gboolean manual;
    PasswordReply reply;
    gpointer data;
    guint epoch;
} Request;

static guint epoch;

void password_free(char *secret) {
    if (!secret) return;
    volatile char *p = secret;
    while (*p) *p++ = 0;
    g_free(secret);
}

static gboolean valid(Request *request) {
    Tab *tab = current_tab();
    return tab && tab->id == request->tab && !browser.private_mode && browser.paused &&
           request->epoch == epoch &&
           enabled("content.passwords") && !browser.dialog && !browser.quitting;
}

static void looked_up(const char *stored, gboolean failed, gpointer data) {
    g_autofree Request *request = data;
    const char *result = NULL;
    if (!valid(request)) goto done;
    if (failed) {
        notice("Saved logins unavailable. Check that your keyring is unlocked.");
    } else if (request->candidate) {
        // A submitted form can redirect. Always prompt for the submitting origin.
        if (stored && eq(stored, request->candidate)) {
            if (request->manual) notice("Login already saved");
        } else if (password_confirm(stored ? "Update" : "Save", request->origin) && valid(request)) {
            login_store(request->origin, request->candidate, stored != NULL);
        }
    } else if (stored) {
        g_autofree char *now = password_site(current_tab());
        if (now && eq(now, request->origin)) result = stored;
    } else if (request->manual) {
        notice("No saved login for this site");
    }
done:
    // Return a value only to the isolated script that initiated this fill.
    request->reply(request->data, result);
    password_free(request->candidate);
    g_free(request->origin);
}

void password_message(Tab *tab, const char *sender, const char *op, gboolean manual,
                      const char *candidate, PasswordReply reply, gpointer data) {
    g_autofree char *origin = NULL;
    if (!tab || browser.private_mode || browser.dialog || browser.quitting ||
        tab != current_tab() || !enabled("content.passwords"))
        goto skip;
    origin = password_site(tab);
    if (!origin || !eq(sender, origin)) goto skip;
    if (eq(op, "edit")) {
        if (!browser.paused) handoff();
        goto skip;
    }
    if (!browser.paused) {
        if (eq(op, "fill")) notice("Pause agent control with F8 to use saved logins");
        goto skip;
    }
    if (eq(op, "missing")) {
        notice("No compatible login found. Check the fields and form destination.");
        goto skip;
    }
    if (eq(op, "save")) {
        const char *separator = candidate ? strchr(candidate, '\n') : NULL;
        if (!separator || !separator[1] || strlen(candidate) > 16384) goto skip;
    } else if (!eq(op, "fill")) {
        goto skip;
    }
    Request *request = g_new0(Request, 1);
    request->tab = tab->id;
    request->origin = g_steal_pointer(&origin);
    request->epoch = epoch;
    request->manual = manual;
    request->reply = reply;
    request->data = data;
    if (eq(op, "save")) request->candidate = g_strdup(candidate);
    login_lookup(request->origin, looked_up, request);
    return;
skip:
    reply(data, NULL);
}

void passwords_resume(void) {
    epoch++;
    if (!browser.private_mode) password_clear_views();
}

void password_command(const char *cmd) {
    Tab *tab = current_tab();
    g_autofree char *origin = password_site(tab);
    if (browser.private_mode) return notice("Passwords disabled in private mode");
    if (!origin) return notice("Saved logins require HTTPS or loopback");
    if (eq(cmd, "password-forget")) {
        if (password_confirm("Forget", origin)) login_forget(origin);
        return;
    }
    if (!enabled("content.passwords")) return notice("Password saving disabled");
    if (!browser.paused) handoff();
    const char *action = eq(cmd, "password-save") ? "globalThis.loginAction?.('save')"
                                                 : "globalThis.loginAction?.('fill')";
    password_invoke(tab, action);
}
