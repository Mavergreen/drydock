/* What the closing tests send to: 10.9's classes, each declaring only what a test needs. */
typedef signed char BOOL;
typedef unsigned long NSUInteger;
typedef struct { NSUInteger state; id __unsafe_unretained *items; NSUInteger *mutations; NSUInteger extra[5]; } NSFastEnumerationState;
__attribute__((objc_root_class)) @interface NSObject
+ (instancetype)alloc;
- (instancetype)init;
- (BOOL)respondsToSelector:(SEL)s;
- (BOOL)isKindOfClass:(Class)c;
- (NSUInteger)hash;
@end
@interface NSString : NSObject
+ (instancetype)string;
- (NSUInteger)length;
- (NSString *)lowercaseString;
- (BOOL)containsString:(NSString *)s;
@end
/* Compiled into each unit that calls it. */
static inline NSUInteger shared(NSString *s) { return [s length]; }
@interface NSArray : NSObject
+ (instancetype)array;
- (NSUInteger)count;
- (id)objectAtIndexedSubscript:(NSUInteger)i;
- (NSUInteger)countByEnumeratingWithState:(NSFastEnumerationState *)s objects:(id __unsafe_unretained[])o count:(NSUInteger)n;
@end
@interface NSDictionary : NSObject
+ (instancetype)dictionary;
- (NSUInteger)count;
- (id)objectForKeyedSubscript:(id)k;
- (NSUInteger)countByEnumeratingWithState:(NSFastEnumerationState *)s objects:(id __unsafe_unretained[])o count:(NSUInteger)n;
@end
@interface NSSet : NSObject
- (NSUInteger)count;
- (NSUInteger)countByEnumeratingWithState:(NSFastEnumerationState *)s objects:(id __unsafe_unretained[])o count:(NSUInteger)n;
@end
@interface NSResponder : NSObject
@end
@interface NSView : NSResponder
- (void)display;
@end
void use(id);
