#import "EHProtocol.h"
#import "EHChannel.h"

static NSMutableSet *EHRegisteredSchemes = nil;
static NSMutableDictionary *EHPendingRequests = nil;   // requestId -> EHProtocol
static EHChannel *EHProtocolChannel = nil;
static NSInteger EHNextRequestId = 1;
// Marks a request this protocol has already claimed, so it is not re-entered.
static NSString *const EHHandledMarker = @"EHProtocolHandled";

@implementation EHProtocol {
    NSNumber *_requestId;
}

+ (void)initialize {
    if (self != [EHProtocol class]) return;
    EHRegisteredSchemes = [[NSMutableSet alloc] init];
    EHPendingRequests = [[NSMutableDictionary alloc] init];
}

+ (void)setChannel:(EHChannel *)channel { EHProtocolChannel = channel; }

+ (void)registerScheme:(NSString *)scheme {
    if (![scheme length]) return;
    @synchronized (EHRegisteredSchemes) {
        [EHRegisteredSchemes addObject:[scheme lowercaseString]];
    }
}

+ (void)unregisterScheme:(NSString *)scheme {
    if (![scheme length]) return;
    @synchronized (EHRegisteredSchemes) {
        [EHRegisteredSchemes removeObject:[scheme lowercaseString]];
    }
}

+ (BOOL)handlesScheme:(NSString *)scheme {
    if (![scheme length]) return NO;
    @synchronized (EHRegisteredSchemes) {
        return [EHRegisteredSchemes containsObject:[scheme lowercaseString]];
    }
}

+ (BOOL)canInitWithRequest:(NSURLRequest *)request {
    if ([NSURLProtocol propertyForKey:EHHandledMarker inRequest:request]) return NO;
    return [self handlesScheme:[[request URL] scheme]];
}

+ (NSURLRequest *)canonicalRequestForRequest:(NSURLRequest *)request { return request; }

- (void)startLoading {
    NSMutableURLRequest *marked = [[self request] mutableCopy];
    [NSURLProtocol setProperty:@YES forKey:EHHandledMarker inRequest:marked];

    _requestId = [@(EHNextRequestId++) retain];
    @synchronized (EHPendingRequests) { EHPendingRequests[_requestId] = self; }

    NSDictionary *headers = [[self request] allHTTPHeaderFields] ?: @{};
    [EHProtocolChannel emit:@"protocol.request" payload:@{
        @"requestId": _requestId,
        @"url": [[[self request] URL] absoluteString] ?: @"",
        @"method": [[self request] HTTPMethod] ?: @"GET",
        @"headers": headers,
        @"scheme": [[[self request] URL] scheme] ?: @""}];
    [marked release];
}

- (void)stopLoading {
    if (!_requestId) return;
    @synchronized (EHPendingRequests) { [EHPendingRequests removeObjectForKey:_requestId]; }
    [_requestId release];
    _requestId = nil;
}

+ (void)completeRequest:(NSNumber *)requestId with:(NSDictionary *)response {
    EHProtocol *protocol = nil;
    @synchronized (EHPendingRequests) {
        protocol = [[EHPendingRequests[requestId] retain] autorelease];
        [EHPendingRequests removeObjectForKey:requestId];
    }
    if (!protocol) return;
    [protocol deliver:response];
}

- (void)deliver:(NSDictionary *)response {
    id<NSURLProtocolClient> client = [self client];
    if (!client) return;

    if ([response[@"error"] length]) {
        [client URLProtocol:self didFailWithError:
            [NSError errorWithDomain:NSURLErrorDomain code:NSURLErrorResourceUnavailable
                            userInfo:@{NSLocalizedDescriptionKey: response[@"error"]}]];
        return;
    }

    NSString *redirect = response[@"redirect"];
    if ([redirect length]) {
        NSURLRequest *next = [NSURLRequest requestWithURL:[NSURL URLWithString:redirect]];
        [client URLProtocol:self wasRedirectedToRequest:next
           redirectResponse:[[[NSHTTPURLResponse alloc] initWithURL:[[self request] URL]
                                                         statusCode:302
                                                        HTTPVersion:@"HTTP/1.1"
                                                       headerFields:@{}] autorelease]];
        return;
    }

    NSData *body = nil;
    if ([response[@"path"] length]) {
        body = [NSData dataWithContentsOfFile:response[@"path"]];
    } else if ([response[@"data"] length]) {
        body = [[[NSData alloc] initWithBase64EncodedString:response[@"data"] options:0] autorelease];
    }
    if (!body) body = [NSData data];

    NSMutableDictionary *headers = [NSMutableDictionary dictionaryWithDictionary:
        [response[@"headers"] isKindOfClass:[NSDictionary class]] ? response[@"headers"] : @{}];
    if (!headers[@"Content-Type"] && [response[@"mimeType"] length])
        headers[@"Content-Type"] = response[@"mimeType"];
    headers[@"Content-Length"] = [@([body length]) stringValue];

    NSHTTPURLResponse *httpResponse = [[[NSHTTPURLResponse alloc]
        initWithURL:[[self request] URL]
         statusCode:[response[@"statusCode"] integerValue] ?: 200
        HTTPVersion:@"HTTP/1.1"
       headerFields:headers] autorelease];

    [client URLProtocol:self didReceiveResponse:httpResponse
     cacheStoragePolicy:NSURLCacheStorageNotAllowed];
    [client URLProtocol:self didLoadData:body];
    [client URLProtocolDidFinishLoading:self];
}

@end
