/* Fixture: application classes whose floor credit depends on which images the artifact loads
 * (src/objc/classify.c). DupSub's floor superclass MGDup is defined by two stub images, each linked
 * on its own; MGCollide is also the name of a floor class in some reference sets, and in one of them
 * MGDup's floor superclass, so the artifact's +mgInherited is not what DupSub inherits. Linked against the
 * pinned 10.9 SDK (MRC), never executed. */
#import <Foundation/Foundation.h>

@interface MGDup : NSObject
+ (id)mgInherited;
@end

@interface DupSub : MGDup
@end
@implementation DupSub
@end

@interface MGCollide : NSObject
+ (id)mgOwn;
+ (id)mgInherited;
@end
@implementation MGCollide
+ (id)mgOwn { return nil; }
+ (id)mgInherited { return nil; }
@end

__attribute__((noinline, used)) void app_closure_cases(void) {
    [DupSub respondsToSelector:@selector(self)];   /* R1 (a) through MGDup: its one definition's witness */
    [MGCollide mgOwn];                             /* the artifact's own method, unless a floor MGCollide may answer */
    [DupSub mgInherited];                          /* through floor MGDup, never the artifact's MGCollide */
}

int main(int argc, char **argv) {
    (void)argv;
    if (argc > 99) app_closure_cases();
    return 0;
}
