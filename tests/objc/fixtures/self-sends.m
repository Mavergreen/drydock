#import <Foundation/Foundation.h>

@interface SelfOwn : NSObject
- (void)go;
- (void)mine;
@end
@interface SelfOwn (Elsewhere)
- (void)nowhere;
@end
@implementation SelfOwn
- (void)mine {}
- (void)go { [self mine]; NSLog(@"%@", [self description]); [self nowhere]; }
+ (id)make { return [self new]; }
@end

@interface NSObject (SelfMine)
- (void)mine;
@end

@interface SelfTwin : NSObject
- (void)twin;
@end
@implementation SelfTwin
- (void)twin { [self mine]; }
@end

@implementation NSString (SelfCat)
- (NSUInteger)selfLen { return [self length]; }
@end

int main(void) {
    id o = [SelfOwn make];
    [o go];
    [[SelfTwin new] twin];
    NSLog(@"%lu", (unsigned long)[@"x" selfLen]);
    return 0;
}
