// SPDX-License-Identifier: GPL-3.0-or-later
#import <Foundation/Foundation.h>
#import <Security/Security.h>
#include "passwords.h"

// Use the local Mac keychain, including for ad hoc signed builds. The searchable
// attributes identify the profile and origin. Both form fields stay in the value.
typedef enum { LOOKUP, ADD, UPDATE, FORGET } Operation;
typedef struct {
    Operation op;
    char *profile, *origin, *candidate, *stored;
    LoginResult done;
    gpointer data;
} Item;

static void release_item(gpointer data) {
    Item *item = data;
    password_free(item->candidate);
    password_free(item->stored);
    g_free(item->profile);
    g_free(item->origin);
    g_free(item);
}

static OSStatus perform(Item *item) {
    NSString *service = [@"org.haxbrowser.Login." stringByAppendingString:@(item->profile)];
    NSMutableDictionary *query = [@{
        (__bridge id)kSecClass : (__bridge id)kSecClassGenericPassword,
        (__bridge id)kSecAttrService : service,
        (__bridge id)kSecAttrAccount : @(item->origin)
    } mutableCopy];
#ifdef HAX_TEST_KEYCHAIN
    // The test binary must only operate on the disposable keychain.
    extern SecKeychainRef test_keychain;
    if (!test_keychain) return errSecNotAvailable;
    if (item->op == ADD)
        query[(__bridge id)kSecUseKeychain] = (__bridge id)test_keychain;
    else
        query[(__bridge id)kSecMatchSearchList] = @[ (__bridge id)test_keychain ];
#endif
    if (item->op == FORGET) return SecItemDelete((__bridge CFDictionaryRef)query);
    if (item->op == LOOKUP) {
        query[(__bridge id)kSecReturnData] = @YES;
        query[(__bridge id)kSecMatchLimit] = (__bridge id)kSecMatchLimitOne;
        CFTypeRef result = NULL;
        OSStatus status = SecItemCopyMatching((__bridge CFDictionaryRef)query, &result);
        if (status != errSecSuccess) return status;
        NSData *value = CFBridgingRelease(result);
        if (!value.length || value.length > 16384 || !g_utf8_validate(value.bytes, value.length, NULL))
            return errSecDecode;
        item->stored = g_strndup(value.bytes, value.length);
        return errSecSuccess;
    }
    NSData *value = [NSData dataWithBytesNoCopy:item->candidate
                                        length:strlen(item->candidate)
                                  freeWhenDone:NO];
    NSDictionary *changes = @{(__bridge id)kSecValueData : value};
    if (item->op == UPDATE)
        return SecItemUpdate((__bridge CFDictionaryRef)query, (__bridge CFDictionaryRef)changes);
    [query addEntriesFromDictionary:changes];
    query[(__bridge id)kSecAttrLabel] =
        [NSString stringWithFormat:@"Haxbrowser [%s] %s", item->profile, item->origin];
    return SecItemAdd((__bridge CFDictionaryRef)query, NULL);
}

static void run(GTask *task, gpointer source, gpointer data, GCancellable *cancel) {
    (void)source;
    (void)cancel;
    @autoreleasepool {
        g_task_return_int(task, perform(data));
    }
}

static void finished(GObject *source, GAsyncResult *result, gpointer data) {
    (void)source;
    (void)data;
    Item *item = g_task_get_task_data(G_TASK(result));
    OSStatus status = (OSStatus)g_task_propagate_int(G_TASK(result), NULL);
    if (item->op == LOOKUP) {
        item->done(item->stored, status != errSecSuccess && status != errSecItemNotFound, item->data);
    } else if (item->op == FORGET && status == errSecItemNotFound) {
        notice("No saved login for this site");
    } else if (status != errSecSuccess) {
        notice("Keychain change failed (%d)", (int)status);
    } else {
        notice("%s", item->op == FORGET ? "Saved login removed" : "Login saved in Keychain");
    }
}

static void start(Operation op, const char *origin, const char *candidate, LoginResult done, gpointer data) {
    Item *item = g_new0(Item, 1);
    *item = (Item){op, g_strdup(browser.profile), g_strdup(origin), g_strdup(candidate), NULL, done, data};
    g_autoptr(GTask) task = g_task_new(NULL, NULL, finished, NULL);
    g_task_set_task_data(task, item, release_item);
    g_task_run_in_thread(task, run);
}

void login_lookup(const char *origin, LoginResult done, gpointer data) {
    start(LOOKUP, origin, NULL, done, data);
}
void login_store(const char *origin, const char *candidate, gboolean update) {
    start(update ? UPDATE : ADD, origin, candidate, NULL, NULL);
}
void login_forget(const char *origin) {
    start(FORGET, origin, NULL, NULL, NULL);
}
