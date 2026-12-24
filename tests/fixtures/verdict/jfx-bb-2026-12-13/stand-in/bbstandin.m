// platform: macOS 10.9 (Task 1 proof only; not committed). What JavaFX 25's upstream natives import that
// 10.9 and Recaulk both lack. A real port puts each of these in Recaulk.
#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>

NSString *const NSPasteboardTypeURL = @"public.url";
NSString *const NSWorkspaceAccessibilityDisplayOptionsDidChangeNotification =
    @"NSWorkspaceAccessibilityDisplayOptionsDidChangeNotification";

// glass subclasses both, so they must exist as classes; neither is used on the es2 pipeline.
@interface NSAccessibilityElement : NSObject @end
@implementation NSAccessibilityElement @end
@interface CAMetalLayer : CALayer @end
@implementation CAMetalLayer @end

CGColorRef CGColorCreateCopyByMatchingToColorSpace(CGColorSpaceRef space, CGColorRenderingIntent intent,
                                                   CGColorRef color, CFDictionaryRef options) {
  (void)space; (void)intent; (void)options; return CGColorCreateCopy(color);
}

// Network's path monitor: one that never reports.
typedef void *nw_obj;
static char monitor_token;
nw_obj nw_path_monitor_create(void) { return &monitor_token; }
void nw_path_monitor_set_queue(nw_obj m, void *q) { (void)m; (void)q; }
void nw_path_monitor_set_update_handler(nw_obj m, void *h) { (void)m; (void)h; }
void nw_path_monitor_start(nw_obj m) { (void)m; }
void nw_path_monitor_cancel(nw_obj m) { (void)m; }
bool nw_path_is_expensive(nw_obj p) { (void)p; return false; }
bool nw_path_is_constrained(nw_obj p) { (void)p; return false; }

// Metal: 10.9 has no device, so the system-default device is nil, as on a Mac without Metal.
id MTLCreateSystemDefaultDevice(void) { return nil; }
