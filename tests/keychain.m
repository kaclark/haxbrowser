// SPDX-License-Identifier: GPL-3.0-or-later
#import <Foundation/Foundation.h>
#import <Security/Security.h>
#include "passwords.h"

SecKeychainRef test_keychain;
Browser browser;
static Tab tab = {.id = 1};
static const char *origin = "https://login.invalid";
static gboolean approve, answered, changed, cleared;
static const char *expected;

Tab *current_tab(void) { return &tab; }
char *password_site(Tab *t) {
    g_assert_true(t == &tab);
    return g_strdup(origin);
}
gboolean enabled(const char *key) { return eq(key, "content.passwords"); }
void handoff(void) { browser.paused = TRUE; }
void password_clear_views(void) { cleared = TRUE; }
void password_invoke(Tab *t, const char *code) {
    (void)t;
    (void)code;
    g_assert_not_reached();
}
gboolean password_confirm(const char *action, const char *site) {
    g_assert_true(eq(action, "Save") || eq(action, "Update") || eq(action, "Forget"));
    g_assert_true(eq(site, origin));
    return approve;
}
void notice(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    g_autofree char *text = g_strdup_vprintf(fmt, args);
    va_end(args);
    if (eq(text, "Login saved in Keychain") || eq(text, "Saved login removed"))
        changed = TRUE;
    else
        g_printerr("%s\n", text);
}
static void reply(gpointer data, const char *login) {
    (void)data;
    g_assert_false(answered);
    g_assert_true(g_strcmp0(login, expected) == 0);
    answered = TRUE;
}
static void wait_for(gboolean *flag) {
    gint64 deadline = g_get_monotonic_time() + 5 * G_TIME_SPAN_SECOND;
    while (!*flag && g_get_monotonic_time() < deadline) {
        g_main_context_iteration(NULL, FALSE);
        g_usleep(1000);
    }
    g_assert_true(*flag);
    *flag = FALSE;
}
static void fill(const char *value) {
    expected = value;
    password_message(&tab, origin, "fill", FALSE, NULL, reply, NULL);
    wait_for(&answered);
}
static void save(const char *candidate) {
    expected = NULL;
    password_message(&tab, origin, "save", TRUE, candidate, reply, NULL);
    wait_for(&answered);
    if (approve) wait_for(&changed);
}
static void exercise(void) {
    browser.profile = "mac-test";
    browser.paused = TRUE;
    const char *first = "example\nDisposableOnly1", *second = "example\nDisposableOnly2";
    save(first); // Decline the first prompt.
    fill(NULL);
    approve = TRUE;
    save(first);
    fill(first);
    browser.private_mode = TRUE;
    fill(NULL);
    browser.private_mode = FALSE;
    browser.profile = "another";
    fill(NULL);
    browser.profile = "mac-test";
    origin = "https://login.invalid:8443";
    fill(NULL);
    origin = "https://login.invalid";
    browser.paused = FALSE;
    fill(NULL);
    password_message(&tab, origin, "edit", FALSE, NULL, reply, NULL);
    wait_for(&answered);
    g_assert_true(browser.paused);
    // A pending lookup cannot fill after a resume/pause cycle.
    password_message(&tab, origin, "fill", FALSE, NULL, reply, NULL);
    passwords_resume();
    wait_for(&answered);
    g_assert_true(cleared);
    save(second);
    fill(second);
    password_command("password-forget");
    wait_for(&changed);
    fill(NULL);
}

int main(void) {
    @autoreleasepool {
        g_autofree char *root = g_dir_make_tmp("hax-keychain-XXXXXX", NULL);
        g_assert_nonnull(root);
        g_autofree char *path = g_build_filename(root, "temporary.keychain", NULL);
        g_autofree char *key = g_uuid_string_random();
        OSStatus status = SecKeychainCreate(path, (UInt32)strlen(key), key, false, NULL, &test_keychain);
        g_assert_cmpint(status, ==, errSecSuccess);
        exercise();
        g_assert_cmpint(SecKeychainDelete(test_keychain), ==, errSecSuccess);
        CFRelease(test_keychain);
        rmdir(root);
        g_print("PASS: disposable Mac Keychain, consent, save, update, fill, isolation, resume and forget\n");
    }
    return 0;
}
