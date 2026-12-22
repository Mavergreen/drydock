#import <Foundation/Foundation.h>

@interface SuperBase : NSObject
@end
@implementation SuperBase
@end

@interface SuperChild : SuperBase
@end
@implementation SuperChild
- (id)init { return [super init]; }
- (void)dealloc { [super dealloc]; }
+ (id)alloc { return [super alloc]; }
@end

@implementation SuperChild (SuperCat)
- (NSString *)description { return [super description]; }
@end

// SuperGrand's super send reaches SuperChild's own -init, in the artifact, before the floor's.
@interface SuperGrand : SuperChild
@end
@implementation SuperGrand
- (id)init { return [super init]; }
@end

int main(void) {
    SuperBase *b = [[SuperBase alloc] init];
    SuperChild *c = [[SuperChild alloc] init];
    [b release];
    NSLog(@"%@", [c description]);
    [c release];
    [[[SuperGrand alloc] init] release];
    return 0;
}
