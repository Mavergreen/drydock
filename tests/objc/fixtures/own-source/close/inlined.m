/* CALLEE and CALLER are two units. What the first defines can be inlined into the second. Without debug information, its
 * sends then have the place of the call. */
#include "close.h"
@interface Cell : NSObject
- (NSString *)title;
- (id)objectAtIndexedSubscript:(NSUInteger)i;
@end
@interface Dir : NSObject { @public Cell *_cell; NSArray *_all; }
- (NSString *)title __attribute__((objc_direct));
- (NSArray *)list __attribute__((objc_direct));
@end
extern NSSet *others;
void drain(const void *);
NSArray *cells(Dir *);
#ifndef CALLER
MARK void drain(const void *p) { for (id o in others) use(o); }
#ifdef CALLEE
@implementation Dir
- (NSString *)title { return [_cell title]; }
- (NSArray *)list { use(_cell[1]); return _all; }
@end
NSArray *cells(Dir *d) { use(d->_cell[1]); return d->_all; }
#endif
#endif
#ifndef CALLEE
void cleaned_body(NSArray *a) { for (id o in a) { __attribute__((cleanup(drain))) id t = o; use(t); } }
void cleaned_empty(NSArray *a) { for (__attribute__((cleanup(drain))) id o in a) ; }
#endif
#ifdef CALLER
NSString *direct_message(Dir *d) { return [d title]; }
NSString *direct_property(Dir *d) { return d.title; }
id shared_start(Dir *d) { return [d list][0]; }
id apart(Dir *d) { return ([d list])[0]; }
id shared_with_function(Dir *d) { return cells(d)[0]; }
#endif
