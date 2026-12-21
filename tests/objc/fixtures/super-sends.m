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
    SuperChild *c = [[SuperChild alloc] init];
    NSLog(@"%@", [c description]);
    [c release];
    return 0;
}
