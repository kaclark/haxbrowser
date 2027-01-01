// SPDX-License-Identifier: GPL-3.0-or-later
#import <Cocoa/Cocoa.h>

// Launch the original browser binary so all web apps use the same website data store.
int main(void) {
    @autoreleasepool {
        NSDictionary *info = NSBundle.mainBundle.infoDictionary;
        NSTask *task = [NSTask new];
        task.executableURL = [NSURL fileURLWithPath:info[@"HaxExecutable"]];
        task.arguments = @[ @"--profile", info[@"HaxProfile"], @"--app", info[@"HaxAppID"] ];
        NSError *error = nil;
        if ([task launchAndReturnError:&error]) {
            [task waitUntilExit];
            if (task.terminationStatus == 0) return 0;
        }
        [NSApplication sharedApplication];
        NSAlert *alert = [NSAlert new];
        alert.messageText = @"Could not open web app";
        alert.informativeText =
            error.localizedDescription
                ?: @"If Haxbrowser is paused, use :app-open inside the browser. Otherwise check :apps.";
        [alert runModal];
    }
    return 1;
}
