/* Sends whose selectors the compiler keeps in the stack frame, where the analyzer doesn't follow them. */
#include "close.h"
typedef struct _NSZone NSZone;
@protocol NSCopying
- (id)copyWithZone:(NSZone *)z;
@end
@interface NSThread : NSObject
@property (readonly) BOOL isMainThread;
@end
void u0(id);
void taken(int n, NSString *s, NSArray *a, id o, id<NSCopying> c) {
    while (n--) switch (n) {
    case 1: use(o); if ([s length]) u0(s); break;
    case 2: u0(o); if ([s length]) use(s); break;
    case 3: for (id e in a) { u0(e); } break;
    case 4: for (id e in a) { use(e); } break;
    case 5: use(o); if ([o length]) u0(a); break;
    case 6: u0(o); if ([o length]) use(a); break;
    case 7: use(o); u0([c copyWithZone:0]); break;
    case 8: u0(o); use([c copyWithZone:0]); break;
    case 9: use(o); if ([o hash]) u0(a); break;
    case 10: u0(o); if ([o hash]) use(a); break;
    }
}
void condition(int n, NSArray *a, NSArray *b, NSThread *k) {
    while (n--) switch (n) {
    case 1: for (id e in b) if (k.isMainThread) use(e); break;
    case 2: for (id e in b) { u0(e); } break;
    case 3: for (id e in a) if (k.isMainThread) u0(e); break;
    case 4: for (id e in a) if (k.isMainThread) { use(e); u0(e); } break;
    case 5: for (id e in b) if (k.isMainThread) u0(e); break;
    }
}
id objc_msgSend(id, SEL, ...);
id beside(id o, SEL which, id k) {
    NSDictionary *(*send)(id, SEL, id) = (NSDictionary *(*)(id, SEL, id))objc_msgSend;
    return send(o, which, k)[k];
}
id beside_a_call_by_name(id o, SEL which, id k) { return ((NSDictionary *(*)(id, SEL, id))objc_msgSend)(o, which, k)[k]; }
