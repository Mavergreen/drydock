/* Fixture: application classes whose floor credit depends on which images the artifact loads
 * (src/objc/classify.c). DupSub's floor superclass MGDup is defined by two stub images, each linked
 * on its own; MGCollide is also the name of a floor class in some reference sets. Linked against the
 * pinned 10.9 SDK (MRC), never executed. */
#import <Foundation/Foundation.h>

@interface MGDup : NSObject
@end

@interface DupSub : MGDup
@end
@implementation DupSub
@end

@interface MGCollide : NSObject
+ (id)mgOwn;
@end
@implementation MGCollide
+ (id)mgOwn { return nil; }
@end

__attribute__((noinline, used)) void app_closure_cases(void) {
    [DupSub respondsToSelector:@selector(self)];   /* R1 (a) through MGDup: its one definition's witness */
    [MGCollide mgOwn];                             /* the artifact's own method, unless a floor MGCollide may answer */
}

int main(int argc, char **argv) {
    (void)argv;
    if (argc > 99) app_closure_cases();
    return 0;
}
