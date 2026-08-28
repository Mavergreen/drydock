// Entry point: brings up NSApplication, spawns the bundled Node runtime with
// one end of a socketpair on fd 3, and hands the other end to EHApp.
#import <Cocoa/Cocoa.h>
#import <spawn.h>
#import <sys/socket.h>
#import <signal.h>
#import "EHApp.h"
#import "EHWebKitVersion.h"
#import "WebKitLegacy.h"

extern char **environ;

static NSString *ReadTextFile(NSString *path) {
    return [NSString stringWithContentsOfFile:path encoding:NSUTF8StringEncoding error:NULL];
}

int main(int argc, const char *argv[]) {
    @autoreleasepool {
        // Node closing its end of the socket first must not take the host down
        // with it; the write fails with EPIPE and shutdown carries on.
        signal(SIGPIPE, SIG_IGN);

        NSBundle *bundle = [NSBundle mainBundle];
        NSString *resourcePath = [bundle resourcePath];
        NSString *nodePath = [resourcePath stringByAppendingPathComponent:@"node"];
        NSString *bootstrapPath = [resourcePath stringByAppendingPathComponent:@"runtime/bootstrap.js"];
        NSString *appPath = [resourcePath stringByAppendingPathComponent:@"app"];

        for (NSString *required in @[nodePath, bootstrapPath, appPath]) {
            if (![[NSFileManager defaultManager] fileExistsAtPath:required]) {
                NSLog(@"[host] missing runtime component: %@", required);
                return 1;
            }
        }

        // NSApplication must exist before any AppKit object is created. Building a
        // view first leaves the process in a state where windows render without
        // their rounded corners, which is subtle and affects every window.
        NSApplication *application = [NSApplication sharedApplication];
        [application setActivationPolicy:NSApplicationActivationPolicyRegular];

        // The engine this app was converted against is the one it runs on. An
        // older WebKit than the converting machine had is told so and the app
        // stops here, before a window or the Node process exists.
        EHRequireWebKitVersion([bundle objectForInfoDictionaryKey:@"EHRequiredWebKitVersion"]);

        // The engine's own user agent names Safari, which is not what an app
        // built for Electron announces, and servers do read it: Bitwarden's
        // edge answers a Safari user agent from a shared cache and hands back
        // another account's KDF parameters, so the master key derives wrongly
        // and the password is rejected. The user agent Electron would have
        // presented is built instead. Chromium freezes the macOS version it
        // reports at 10_15_7, so this reports it the same way, and the Chrome
        // and Electron versions match the ones the shim reports in
        // process.versions.
        NSString *appName = [bundle objectForInfoDictionaryKey:@"CFBundleName"] ?: @"App";
        NSString *appVersion =
            [bundle objectForInfoDictionaryKey:@"CFBundleShortVersionString"] ?: @"0.0.0";
        NSString *defaultUserAgent = [NSString stringWithFormat:
            @"Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36 "
            @"(KHTML, like Gecko) %@/%@ Chrome/120.0.0.0 Electron/28.0.0 Safari/537.36",
            appName, appVersion];
        // Read back by each web view as it is created, and by the shim through
        // the child's environment, so both sides name the same agent.
        setenv("EH_DEFAULT_UA", [defaultUserAgent UTF8String], 1);

        int sockets[2];
        if (socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) != 0) {
            NSLog(@"[host] socketpair failed");
            return 1;
        }

        posix_spawn_file_actions_t fileActions;
        posix_spawn_file_actions_init(&fileActions);
        posix_spawn_file_actions_addclose(&fileActions, sockets[0]);
        posix_spawn_file_actions_adddup2(&fileActions, sockets[1], 3);
        posix_spawn_file_actions_addclose(&fileActions, sockets[1]);

        NSMutableArray *environment = [NSMutableArray array];
        for (char **entry = environ; *entry; entry++)
            [environment addObject:[NSString stringWithUTF8String:*entry]];
        // Addons are linked with dynamic lookup, so a symbol this OS's
        // Objective-C runtime lacks is searched for across the images loaded in
        // the process when it is first called. Loading the shim into Node ahead
        // of any addon puts the modern runtime helpers where that search looks.
        NSMutableArray *inserted = [NSMutableArray array];
        NSString *objcShim = [resourcePath stringByAppendingPathComponent:@"libobjcShim.dylib"];
        if ([[NSFileManager defaultManager] fileExistsAtPath:objcShim])
            [inserted addObject:objcShim];
        // Conversion puts a stub here when an addon binds a symbol by flat
        // lookup: nothing declares a dependency on it, so there is no load
        // command to repoint and the definition has to already be in the
        // process by the time the addon is loaded.
        NSString *preloadPath = [resourcePath stringByAppendingPathComponent:@"preload"];
        for (NSString *entry in [[[NSFileManager defaultManager]
                contentsOfDirectoryAtPath:preloadPath error:NULL]
                sortedArrayUsingSelector:@selector(compare:)]) {
            if (![[entry pathExtension] isEqualToString:@"dylib"]) continue;
            [inserted addObject:[preloadPath stringByAppendingPathComponent:entry]];
        }
        if ([inserted count]) {
            [environment addObject:[NSString stringWithFormat:@"DYLD_INSERT_LIBRARIES=%@",
                                    [inserted componentsJoinedByString:@":"]]];
            if (getenv("EH_DEBUG"))
                NSLog(@"[host] preloading %@", [inserted componentsJoinedByString:@", "]);
        }
        [environment addObject:[NSString stringWithFormat:@"EH_IPC_FD=%d", 3]];
        [environment addObject:[NSString stringWithFormat:@"EH_APP_PATH=%@", appPath]];
        [environment addObject:[NSString stringWithFormat:@"EH_RESOURCE_PATH=%@", resourcePath]];
        [environment addObject:[NSString stringWithFormat:@"EH_BUNDLE_PATH=%@", [bundle bundlePath]]];
        [environment addObject:[NSString stringWithFormat:@"EH_DEFAULT_UA=%@", defaultUserAgent]];
        [environment addObject:[NSString stringWithFormat:@"EH_APP_NAME=%@", appName]];
        [environment addObject:[NSString stringWithFormat:@"EH_APP_VERSION=%@", appVersion]];

        const char *spawnArgv[] = {[nodePath UTF8String], [bootstrapPath UTF8String], NULL};
        char **spawnEnvp = (char **)calloc([environment count] + 1, sizeof(char *));
        for (NSUInteger i = 0; i < [environment count]; i++)
            spawnEnvp[i] = strdup([environment[i] UTF8String]);

        pid_t nodePid = 0;
        int rc = posix_spawn(&nodePid, [nodePath UTF8String], &fileActions, NULL,
                             (char *const *)spawnArgv, spawnEnvp);
        posix_spawn_file_actions_destroy(&fileActions);
        close(sockets[1]);
        if (rc != 0) {
            NSLog(@"[host] failed to spawn node: %d", rc);
            return 1;
        }
        NSLog(@"[host] node pid %d", nodePid);

        EHApp *delegate = [[EHApp alloc] init];
        [delegate setResourcePath:resourcePath];
        [delegate setRendererRuntimeSource:
            ReadTextFile([resourcePath stringByAppendingPathComponent:@"runtime/renderer.js"]) ?: @""];
        [delegate attachChannelWithFileDescriptor:sockets[0]];
        [application setDelegate:delegate];

        [application run];
    }
    return 0;
}
