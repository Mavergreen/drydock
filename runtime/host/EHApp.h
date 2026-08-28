// Application delegate: owns the channel to Node, the window table, and the
// dispatch table mapping Electron main-process calls onto AppKit.
#import <Cocoa/Cocoa.h>
#import "EHChannel.h"

@class EHWindow;

@interface EHApp : NSObject <NSApplicationDelegate, EHChannelDelegate, NSURLDownloadDelegate,
                            NSUserNotificationCenterDelegate>
@property (retain) EHChannel *channel;
@property (copy) NSString *resourcePath;
@property (copy) NSString *rendererRuntimeSource;
@property (retain) NSMenu *dockMenu;
- (void)attachChannelWithFileDescriptor:(int)fd;
// Takes ownership of a download so it outlives the window that started it.
- (void)beginDownloadWithRequest:(NSURLRequest *)request;
- (EHWindow *)windowWithId:(NSInteger)windowId;

// webRequest support, consulted by each window's resource load delegate.
- (BOOL)hasWebRequestListenerFor:(NSString *)stage url:(NSString *)url;
- (NSDictionary *)askWebRequest:(NSString *)stage details:(NSDictionary *)details;
- (void)noteWebRequest:(NSString *)stage details:(NSDictionary *)details;

@end
