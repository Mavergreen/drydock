#import <Foundation/Foundation.h>

typedef struct { long a, b, c; } SelfBig;

@interface SelfOwn : NSObject
- (void)go;
- (void)mine;
- (void)helped;
- (void)helpedToo;
- (void)pair;
- (SelfBig)big;
@end
@interface SelfOwn (Elsewhere)
- (void)nowhere;
@end
// Helpers: self_help only SelfOwn's methods call, with their self; shared_help main calls too; twin_help SelfTwin's;
// export_help only SelfOwn calls, but it is exported, so another image may call it with anything.
static __attribute__((noinline)) void self_help(id me) { [me mine]; }
static __attribute__((noinline)) void shared_help(id me) { [me mine]; }
static __attribute__((noinline)) void twin_help(id me) { [me pair]; }
__attribute__((noinline, visibility("default"))) void export_help(id me) { [me mine]; }
// -big returns in memory: its argument 0 is the result buffer, which it hands to stret_help.
static __attribute__((noinline)) void stret_help(id me) { [me mine]; }

@implementation SelfOwn
- (void)mine {}
- (void)pair {}
- (void)helped { self_help(self); shared_help(self); twin_help(self); }
- (void)helpedToo { self_help(self); export_help(self); }
- (void)go { [self mine]; NSLog(@"%@", [self description]); [self nowhere]; }
+ (id)make { return [self new]; }
- (SelfBig)big { SelfBig b = {1, 2, 3}; stret_help((__bridge id)(void *)&b); return b; }
@end

@interface NSObject (SelfMine)
- (void)mine;
@end

@interface SelfTwin : NSObject
- (void)twin;
- (void)pair;
@end
@implementation SelfTwin
- (void)pair {}
- (void)twin { [self mine]; twin_help(self); }
@end

@implementation NSString (SelfCat)
- (NSUInteger)selfLen { return [self length]; }
@end

int main(void) {
    id o = [SelfOwn make];
    [o go];
    [o helped];
    [o helpedToo];
    shared_help(o);
    [[SelfTwin new] twin];
    NSLog(@"%lu", (unsigned long)[@"x" selfLen]);
    return 0;
}
