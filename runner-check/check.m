// Platform: Intel Mavericks and native Apple Silicon. Run only on disposable CI desktops.
// Report capability flags only. Never enumerate credentials or capture screen pixels.
#import <Cocoa/Cocoa.h>
#import <ApplicationServices/ApplicationServices.h>
#import <Security/Security.h>
#include <arpa/inet.h>
#include <unistd.h>

static int loopback(void) {
    int server = socket(AF_INET, SOCK_STREAM, 0);
    int client = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr = {0};
    addr.sin_len = sizeof(addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof(addr);
    int ok = server >= 0 && client >= 0 &&
        !bind(server, (struct sockaddr *)&addr, len) && !listen(server, 1) &&
        !getsockname(server, (struct sockaddr *)&addr, &len) &&
        !connect(client, (struct sockaddr *)&addr, len);
    if (server >= 0) close(server);
    if (client >= 0) close(client);
    return ok;
}

static void keychain(void) {
    CFArrayRef list = NULL;
    OSStatus status = SecKeychainCopySearchList(&list);
    printf("search_list_empty=%d\n", status == 0 ? (int)(CFArrayGetCount(list) == 0) : -1);
    if (list) CFRelease(list);
    char password[33];
    for (int i = 0; i < 32; i++) password[i] = 'a' + arc4random_uniform(26);
    password[32] = 0;
    SecKeychainRef temporary = NULL;
    NSString *path = [[[NSFileManager defaultManager] currentDirectoryPath]
                      stringByAppendingPathComponent:@"probe.keychain"];
    status = SecKeychainCreate([path fileSystemRepresentation], 32, password, false, NULL, &temporary);
    printf("keychain_create_status=%d\n", (int)status);
    if (status == 0) {
        printf("keychain_delete_status=%d\n", (int)SecKeychainDelete(temporary));
        CFRelease(temporary);
    }
}

int main(int argc, char **argv) {
    if (argc != 2 || strcmp(argv[1], "--disposable-ci")) return 2;
    alarm(25);
    setbuf(stdout, NULL);
    @autoreleasepool {
        printf("loopback=%d\n", loopback());
        printf("ax_trusted=%d\n", (int)AXIsProcessTrusted());
        keychain();
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        [NSApp finishLaunching];
        NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(30,30,180,90)
            styleMask:NSTitledWindowMask backing:NSBackingStoreBuffered defer:NO];
        [w setReleasedWhenClosed:NO];
        [w orderFrontRegardless];
        [w display];
        [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.5]];
        BOOL visible = NO;
        CFArrayRef info = CGWindowListCopyWindowInfo(kCGWindowListOptionIncludingWindow,
                                                     (CGWindowID)[w windowNumber]);
        for (NSDictionary *row in (__bridge NSArray *)info) {
            if ([row[@"kCGWindowOwnerPID"] intValue] == getpid() &&
                [row[@"kCGWindowNumber"] integerValue] == [w windowNumber] &&
                [row[@"kCGWindowIsOnscreen"] boolValue]) visible = YES;
        }
        if (info) CFRelease(info);
        printf("own_window_onscreen=%d\n", (int)visible);
        [w close];
        printf("window_closed=%d\n", (int)![w isVisible]);
    }
    return 0;
}
