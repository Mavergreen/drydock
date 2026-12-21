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

int main(void) {
    SuperBase *b = [[SuperBase alloc] init];
    SuperChild *c = [[SuperChild alloc] init];
    [b release];
    NSLog(@"%@", [c description]);
    [c release];
    return 0;
}
