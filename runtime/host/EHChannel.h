// Newline-delimited JSON channel between the native host and the Node main process.
//
// Both sides may originate calls. A reader thread parses frames; commands from
// Node are queued for the main thread, replies are matched by id. -callSync:
// blocks the main thread while continuing to drain queued commands, so a Node
// handler that calls back into the host mid-call cannot deadlock.
#import <Cocoa/Cocoa.h>

@class EHChannel;

@protocol EHChannelDelegate <NSObject>
// Runs on the main thread. Return a JSON-encodable result, or nil with *error set.
- (id)channel:(EHChannel *)channel
   didReceiveCommand:(NSString *)method
             payload:(NSDictionary *)payload
               error:(NSString **)error;
- (void)channelDidDisconnect:(EHChannel *)channel;
@end

@interface EHChannel : NSObject
@property (assign) id<EHChannelDelegate> delegate;
- (id)initWithFileDescriptor:(int)fd;
- (void)start;
// Fire-and-forget notification to Node.
- (void)emit:(NSString *)name payload:(NSDictionary *)payload;
// Blocking request to Node. Pumps queued inbound commands while waiting.
- (id)callSync:(NSString *)method payload:(NSDictionary *)payload timeout:(NSTimeInterval)timeout;
@end
