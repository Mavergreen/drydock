/* An ARC unit beside a.m: its preprocessed text needs the edit that drydock-objc(1) shows. */
#import <Cocoa/Cocoa.h>
@interface Counter : NSApplication {
    NSString *_last;
    __weak NSView *_view;
}
@end
@implementation Counter
- (NSUInteger)count:(NSView *)v {
    NSUInteger n = 0;
    _view = v;
    for (NSView *s in [v subviews]) { n += [[s toolTip] length]; }
    _last = [v toolTip];
    return n;
}
@end
