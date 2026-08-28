#import "EHChannel.h"
#import <unistd.h>
#import <errno.h>

@implementation EHChannel {
    int _fd;
    NSMutableData *_readBuffer;
    NSMutableArray *_pendingCommands;   // queued inbound commands awaiting the main thread
    NSMutableDictionary *_replies;      // id -> reply dictionary
    NSCondition *_condition;
    NSLock *_writeLock;
    NSInteger _nextCallId;
    BOOL _running;
    BOOL _draining;
}

- (id)initWithFileDescriptor:(int)fd {
    if (!(self = [super init])) return nil;
    _fd = fd;
    _readBuffer = [[NSMutableData alloc] init];
    _pendingCommands = [[NSMutableArray alloc] init];
    _replies = [[NSMutableDictionary alloc] init];
    _condition = [[NSCondition alloc] init];
    _writeLock = [[NSLock alloc] init];
    _nextCallId = 1;
    _running = YES;
    return self;
}

- (void)dealloc {
    [_readBuffer release]; [_pendingCommands release]; [_replies release];
    [_condition release]; [_writeLock release];
    [super dealloc];
}

- (void)start {
    [NSThread detachNewThreadSelector:@selector(readLoop) toTarget:self withObject:nil];
}

#pragma mark - Writing

- (void)writeObject:(NSDictionary *)object {
    NSError *err = nil;
    NSData *json = [NSJSONSerialization dataWithJSONObject:object options:0 error:&err];
    if (!json) {
        NSLog(@"[host] cannot encode frame: %@ (%@)", err, object);
        return;
    }
    NSMutableData *frame = [NSMutableData dataWithData:json];
    [frame appendBytes:"\n" length:1];
    [_writeLock lock];
    const char *bytes = (const char *)[frame bytes];
    size_t remaining = [frame length], offset = 0;
    while (remaining > 0) {
        ssize_t n = write(_fd, bytes + offset, remaining);
        if (n > 0) { offset += (size_t)n; remaining -= (size_t)n; continue; }
        if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        break;
    }
    [_writeLock unlock];
}

- (void)emit:(NSString *)name payload:(NSDictionary *)payload {
    [self writeObject:@{@"t": @"evt", @"n": name, @"p": (payload ?: @{})}];
}

#pragma mark - Reading

- (void)readLoop {
    NSAutoreleasePool *outerPool = [[NSAutoreleasePool alloc] init];
    char chunk[65536];
    while (_running) {
        ssize_t n = read(_fd, chunk, sizeof(chunk));
        if (n == 0) break;
        if (n < 0) { if (errno == EINTR) continue; break; }
        NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
        [_readBuffer appendBytes:chunk length:(NSUInteger)n];
        [self consumeFrames];
        [pool release];
    }
    _running = NO;
    [self performSelectorOnMainThread:@selector(notifyDisconnect) withObject:nil waitUntilDone:NO];
    [outerPool release];
}

- (void)consumeFrames {
    for (;;) {
        const char *bytes = (const char *)[_readBuffer bytes];
        NSUInteger length = [_readBuffer length], lineEnd = NSNotFound;
        for (NSUInteger i = 0; i < length; i++) { if (bytes[i] == '\n') { lineEnd = i; break; } }
        if (lineEnd == NSNotFound) return;
        NSData *line = [_readBuffer subdataWithRange:NSMakeRange(0, lineEnd)];
        [_readBuffer replaceBytesInRange:NSMakeRange(0, lineEnd + 1) withBytes:NULL length:0];
        if ([line length] == 0) continue;
        NSError *err = nil;
        id frame = [NSJSONSerialization JSONObjectWithData:line options:0 error:&err];
        if (![frame isKindOfClass:[NSDictionary class]]) {
            NSLog(@"[host] bad frame: %@", err);
            continue;
        }
        [self routeFrame:frame];
    }
}

- (void)routeFrame:(NSDictionary *)frame {
    NSString *type = frame[@"t"];
    if ([type isEqualToString:@"res"]) {
        [_condition lock];
        id key = frame[@"id"];
        if (key) _replies[key] = frame;
        [_condition broadcast];
        [_condition unlock];
        return;
    }
    if ([type isEqualToString:@"cmd"]) {
        // Every command is answered on the main thread, which is the thread the
        // engine and AppKit run on and the one Electron answers its own
        // main-process calls on. Reading system state from the reader thread
        // instead would answer a query while a heavy page lays out, but the
        // queries worth answering that way are few and most of them are not
        // safe to make from a second thread: user defaults, bundle loading and
        // AppKit all end up being touched. The cost is that a command waits
        // behind layout.
        [_condition lock];
        [_pendingCommands addObject:frame];
        [_condition broadcast];
        [_condition unlock];
        [self performSelectorOnMainThread:@selector(drainCommands) withObject:nil waitUntilDone:NO];
        return;
    }
    NSLog(@"[host] unknown frame type: %@", type);
}

- (void)notifyDisconnect {
    if ([_delegate respondsToSelector:@selector(channelDidDisconnect:)])
        [_delegate channelDidDisconnect:self];
}

#pragma mark - Command execution

- (void)drainCommands {
    NSAssert([NSThread isMainThread], @"drainCommands must run on the main thread");
    if (_draining) return;   // guard against re-entry from a nested pump
    _draining = YES;
    for (;;) {
        [_condition lock];
        NSDictionary *command = nil;
        if ([_pendingCommands count] > 0) {
            command = [[_pendingCommands objectAtIndex:0] retain];
            [_pendingCommands removeObjectAtIndex:0];
        }
        [_condition unlock];
        if (!command) break;
        [self executeCommand:command];
        [command release];
    }
    _draining = NO;
}

- (void)executeCommand:(NSDictionary *)command {
    NSString *method = command[@"m"];
    if (getenv("EH_DEBUG")) NSLog(@"[host] <- cmd %@", method);
    NSDictionary *payload = command[@"p"];
    if (![payload isKindOfClass:[NSDictionary class]]) payload = @{};
    NSString *error = nil;
    id result = nil;
    @try {
        result = [_delegate channel:self didReceiveCommand:method payload:payload error:&error];
    } @catch (NSException *exception) {
        error = [NSString stringWithFormat:@"%@: %@", [exception name], [exception reason]];
    }
    id callId = command[@"id"];
    if (!callId) {
        // Fire-and-forget commands have nowhere to return an error, so a failure
        // here would otherwise vanish.
        if (error) NSLog(@"[host] command %@ failed: %@", method, error);
        return;
    }
    if (error) [self writeObject:@{@"t": @"res", @"id": callId, @"ok": @NO, @"e": error}];
    else [self writeObject:@{@"t": @"res", @"id": callId, @"ok": @YES, @"r": (result ?: [NSNull null])}];
}

#pragma mark - Synchronous calls into Node

- (id)callSync:(NSString *)method payload:(NSDictionary *)payload timeout:(NSTimeInterval)timeout {
    NSNumber *callId = @(_nextCallId++);
    [self writeObject:@{@"t": @"call", @"id": callId, @"m": method, @"p": (payload ?: @{})}];
    NSDate *deadline = [NSDate dateWithTimeIntervalSinceNow:timeout];
    for (;;) {
        // Keep servicing Node's own commands so a handler that calls back in can complete.
        if ([NSThread isMainThread]) {
            BOOL wasDraining = _draining;
            _draining = NO;
            [self drainCommands];
            _draining = wasDraining;
        }
        [_condition lock];
        NSDictionary *reply = [[_replies objectForKey:callId] retain];
        if (reply) [_replies removeObjectForKey:callId];
        if (!reply && _running) [_condition waitUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.005]];
        [_condition unlock];
        if (reply) {
            id value = [[reply[@"ok"] boolValue] ? reply[@"r"] : nil retain];
            if (![reply[@"ok"] boolValue])
                NSLog(@"[host] sync call %@ failed: %@", method, reply[@"e"]);
            [reply release];
            return [value autorelease];
        }
        if (!_running) return nil;
        if ([[NSDate date] compare:deadline] == NSOrderedDescending) {
            NSLog(@"[host] sync call %@ timed out", method);
            return nil;
        }
    }
}

@end
