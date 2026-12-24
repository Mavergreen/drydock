// platform: macOS 10.9 (spike only; not committed). Methods glass calls that 10.9 lacks and Recaulk does not
// yet provide, each added only where the class does not already answer it. A real port puts these in Recaulk.
#import <AppKit/AppKit.h>
#import <objc/runtime.h>
#import <QuartzCore/QuartzCore.h>
#include <sys/sysctl.h>

static void addc(Class c, SEL s, IMP i, const char *t) { if (![c respondsToSelector:s]) class_addMethod(object_getClass(c), s, i, t); }
static void addi(Class c, SEL s, IMP i, const char *t) { if (![c instancesRespondToSelector:s]) class_addMethod(c, s, i, t); }

static id effAppearance(id self, SEL _cmd) { return [NSAppearance currentAppearance]; }
static BOOL no(id self, SEL _cmd) { return NO; }
static void noop1(id self, SEL _cmd, NSInteger x) {}
static void noopObj(id self, SEL _cmd, id x) {}
static void noopPtr(id self, SEL _cmd, void *x) {}
static void *nullPtr(id self, SEL _cmd) { return NULL; }
static id ctlText(id self, SEL _cmd) { return [NSColor controlTextColor]; }
static id dis(id self, SEL _cmd) { return [NSColor disabledControlTextColor]; }
static id selTxtBg(id self, SEL _cmd) { return [NSColor secondarySelectedControlColor]; }
static id selCtl(id self, SEL _cmd) { return [NSColor alternateSelectedControlColor]; }
static id grid(id self, SEL _cmd) { return [NSColor gridColor]; }
static id altBg(id self, SEL _cmd) { return [NSColor controlAlternatingRowBackgroundColors]; }
static id yel(id self, SEL _cmd) { return [NSColor yellowColor]; }
#define RGB(n, r, g, b) static id n(id self, SEL _cmd) { return [NSColor colorWithSRGBRed:r green:g blue:b alpha:1]; }
RGB(sysBlue, 0, 0.478, 1) RGB(sysBrown, 0.635, 0.518, 0.369) RGB(sysGray, 0.557, 0.557, 0.576) RGB(sysGreen, 0.157, 0.804, 0.255)
RGB(sysIndigo, 0.345, 0.337, 0.839) RGB(sysOrange, 1, 0.584, 0) RGB(sysPink, 1, 0.176, 0.333) RGB(sysPurple, 0.686, 0.322, 0.871)
RGB(sysRed, 1, 0.231, 0.188) RGB(sysTeal, 0.349, 0.678, 0.769)

typedef struct { NSInteger maj, min, patch; } OSV;
static OSV osv(id self, SEL _cmd) {
  OSV v = {10, 9, 0}; char b[32]; size_t n = sizeof b;
  if (sysctlbyname("kern.osproductversion", b, &n, NULL, 0) == 0) sscanf(b, "%ld.%ld.%ld", &v.maj, &v.min, &v.patch);
  return v;
}

__attribute__((constructor)) static void spikeshim(void) {
  addi([NSApplication class], @selector(effectiveAppearance), (IMP)effAppearance, "@@:");
  addi([NSWorkspace class], @selector(accessibilityDisplayShouldReduceTransparency), (IMP)no, "c@:");
  addc([NSWindow class], @selector(setAllowsAutomaticWindowTabbing:), (IMP)noop1, "v@:c");
  addi([NSWindow class], @selector(setTitleVisibility:), (IMP)noop1, "v@:q");
  addi([NSWindow class], @selector(setToolbarStyle:), (IMP)noop1, "v@:q");
  addi([NSWindow class], @selector(performWindowDragWithEvent:), (IMP)noopObj, "v@:@");
  addi([NSProcessInfo class], @selector(operatingSystemVersion), (IMP)osv, "{?=qqq}@:");
  addi([CALayer class], @selector(setColorspace:), (IMP)noopPtr, "v@:^v");
  addi([CALayer class], @selector(colorspace), (IMP)nullPtr, "^v@:");
  Class C = [NSColor class];
  addc(C, @selector(secondaryLabelColor), (IMP)dis, "@@:");
  addc(C, @selector(tertiaryLabelColor), (IMP)dis, "@@:");
  addc(C, @selector(quaternaryLabelColor), (IMP)dis, "@@:");
  addc(C, @selector(placeholderTextColor), (IMP)dis, "@@:");
  addc(C, @selector(unemphasizedSelectedTextColor), (IMP)ctlText, "@@:");
  addc(C, @selector(unemphasizedSelectedTextBackgroundColor), (IMP)selTxtBg, "@@:");
  addc(C, @selector(unemphasizedSelectedContentBackgroundColor), (IMP)selTxtBg, "@@:");
  addc(C, @selector(selectedContentBackgroundColor), (IMP)selCtl, "@@:");
  addc(C, @selector(separatorColor), (IMP)grid, "@@:");
  addc(C, @selector(alternatingContentBackgroundColors), (IMP)altBg, "@@:");
  addc(C, @selector(controlAccentColor), (IMP)selCtl, "@@:");
  addc(C, @selector(findHighlightColor), (IMP)yel, "@@:");
  addc(C, @selector(systemBlueColor), (IMP)sysBlue, "@@:");   addc(C, @selector(systemBrownColor), (IMP)sysBrown, "@@:");
  addc(C, @selector(systemGrayColor), (IMP)sysGray, "@@:");   addc(C, @selector(systemGreenColor), (IMP)sysGreen, "@@:");
  addc(C, @selector(systemIndigoColor), (IMP)sysIndigo, "@@:"); addc(C, @selector(systemOrangeColor), (IMP)sysOrange, "@@:");
  addc(C, @selector(systemPinkColor), (IMP)sysPink, "@@:");   addc(C, @selector(systemPurpleColor), (IMP)sysPurple, "@@:");
  addc(C, @selector(systemRedColor), (IMP)sysRed, "@@:");     addc(C, @selector(systemTealColor), (IMP)sysTeal, "@@:");
  addc(C, @selector(systemYellowColor), (IMP)yel, "@@:");
}

// platform: NSApplication.delegate is assign on 10.9 (weak from 10.12); glass releases its delegate
// assuming weak, leaving AppKit's last-window-closed timer a dangling pointer. Keep delegates alive.
static NSMutableArray *keptDelegates;
static IMP origSetDelegate;
static void keepSetDelegate(id self, SEL _cmd, id d) {
  if (d) [keptDelegates addObject:d];
  ((void (*)(id, SEL, id))origSetDelegate)(self, _cmd, d);
}
__attribute__((constructor)) static void keepdelegates(void) {
  keptDelegates = [NSMutableArray new];
  Method m = class_getInstanceMethod([NSApplication class], @selector(setDelegate:));
  origSetDelegate = method_setImplementation(m, (IMP)keepSetDelegate);
}
