/* Calls beside sends, for no_call_shares_a_closing_place: each could be inlined, its own sends then at its place. */
#include "decls.h"
typedef id (^Block)(void);
@interface Handler : A
@property (copy) Block handler;
@property (assign) id (*fn)(void);
- (id (*)(void))getfn;
@end
NSArray *cells(void);
NSUInteger how_many(void);
void drain(const void *);
int more(void);
#define CLEAN __attribute__((cleanup(drain)))
int here;
void calls01(void) { cells()[0]; }
void calls02(Handler *h) { h.handler(); }
void calls03(Handler *h) { h.fn(); }
void calls04(Handler *h) { [h getfn](); }
void calls05(Handler *h) { h.n = how_many(); }
void calls06(Handler *h) { h.n += how_many(); }
void calls07(void) { @[cells()]; }
void calls08(void) { @(how_many()); }
void calls09(NSArray *a) { for (id o in cells()) { use(o); } }
void calls10(NSArray *a) { for (CLEAN id o in a) { use(o); } }
void calls11(NSArray *a) { for (id o in a) { CLEAN id t = o; } }
void calls12(NSArray *a) { for (CLEAN id o in a) ; }
void calls13(NSArray *a, NSString *s) { NSUInteger n; for (CLEAN id o in a) n = s.length; }
void calls14(NSArray *a, NSArray *s) { for (CLEAN id o in a) [s count]; }
void calls15(NSArray *a, NSString *s) { NSUInteger n; for (CLEAN id o = a; more();) n = s.length; }
void calls16(NSArray *a, NSArray *s) { for (CLEAN id o = a; more();) [s count]; }
void calls17(NSArray *a, NSArray *s) { for (CLEAN id o = a; more();) for (id p in s) { use(p); } }
void calls18(NSArray *a, NSArray *s) { for (CLEAN id o = a; more();) { [s count]; } }
void calls19(NSArray *a) { [a objectAtIndexedSubscript:({ CLEAN id t = a; how_many(); })]; }
NSUInteger calls20(NSArray *a) { for (id o in a) { CLEAN id t = o; if (more()) return [a count]; } return 0; }
void calls21(NSArray *a, NSArray *s) { for (CLEAN id o = a; more();) if (more()) for (id p in s) { use(p); } }
void calls22(NSArray *a, NSArray *s) { for (CLEAN id o = a; more();) s[0]; }
void calls23(NSArray *a) { for (CLEAN id o = a; more();) @1; }
void calls24(Block b) { b()[0]; ^{ return cells(); }()[0]; }
void calls25(NSArray *a) { @[a][0]; }
void calls26(NSArray *a, NSArray *s) { for (CLEAN id o in a) for (id p in s) { use(p); } }
void calls27(NSArray *a, NSArray *s, Handler *h) { for (CLEAN id o in a) h.n = 1; }
void calls28(NSArray *a, NSArray *s) { for (CLEAN id o in a) if (more()) [s count]; else s[0]; }
void calls29(NSArray *a, NSString *s) { for (CLEAN id o in a) use(s.length ? s : 0); }
void calls30(NSArray *a) { for (CLEAN id o in a) @1; }
void calls31(NSArray *a, NSArray *s) { for (id o in a) if (more()) { CLEAN id t = o; } else [s count]; }
void calls32(NSArray *a, NSArray *s) { @autoreleasepool { CLEAN id t = a; [s count]; } @synchronized(a) { CLEAN id t = a; [s count]; } @try { CLEAN id t = a; [s count]; } @finally { [s count]; } }
void calls33(NSArray *a, int k) { switch (k) { case 1: { CLEAN id t = a; [a count]; break; } default: [a count]; } do { CLEAN id t = a; [a count]; } while (more()); while (more()) { CLEAN id t = a; if (more()) continue; [a count]; } }
id calls34(NSArray *a) { CLEAN id t = a; if (more()) goto out; [a count]; out: return a[0]; }
void calls35(NSArray *a, NSArray *s) { for (CLEAN id o in a) while (more()) [s count]; }
void calls36(NSArray *a, NSArray *s) { for (CLEAN id o in a) { [s count]; } [s count]; }
NSUInteger calls37(NSArray *a) { return [({ CLEAN id t = a; a; }) count]; }
void calls38(NSArray *a) { for (id o in ({ CLEAN id t = a; a; })) { use(o); } }
void calls39(NSArray *a) { id cur; for (cur in cells()) { use(cur); } (cells())[0]; (0, cells())[0]; (more() ? cells() : a)[0]; [cells() count]; cells().count; }
void calls40(Handler *h) { (h.handler)(); h.handler()[0]; ((Handler *)[h me]).handler(); [h me].n = more(); }
void calls41(NSMutableArray *(*all)(void)) { all()[0] = cells(); all()[how_many()]; }
void calls42(void) { [cells() objectAtIndexedSubscript:how_many()]; @{@(how_many()): cells()}; @[@(more()), cells()[0]]; }
id objc_msgSend(id, SEL, ...);
void calls43(NSArray *a) { ((id (*)(id, SEL))objc_msgSend)(cells(), @selector(count)); ((Block (*)(id, SEL))objc_msgSend)(a, @selector(me))(); }
void calls44(Handler *h, Handler *(*first)(void)) { first().n; first().n = how_many(); [first() me]; first().next.n++; (first)().next; }
void calls45(Block *b, NSArray *a) { b[0](); @[b[0]][0]; ((Block)@[b[0]][0])(); ((id)b[0]()); }
void calls46(NSArray *a) { _Generic(a, NSArray *: cells())[0]; ({ cells(); })[0]; (__extension__ cells())[0]; __builtin_choose_expr(1, cells(), a)[0]; }
