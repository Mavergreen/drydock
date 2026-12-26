/* What the own-receipt fixtures send to (tests/objc/objc-own-receipt-test.sh). Each fixture's sends follow its `here`. */
typedef signed char BOOL;
typedef long NSInteger;
typedef unsigned long NSUInteger;
typedef struct { NSUInteger state; id __unsafe_unretained *items; NSUInteger *mutations; NSUInteger extra[5]; } NSFastEnumerationState;
#define YES __objc_yes
@class NSString;
@protocol Quiet
- (void)hush;
@end
@protocol Loud
- (void)shout;
@property (readonly) NSString *cry;
@end
__attribute__((objc_root_class)) @interface NSObject
+ (instancetype)alloc;
+ (Class)class;
- (instancetype)init;
- (void)dealloc;
- (BOOL)respondsToSelector:(SEL)s;
- (NSString *)description;
@end
@interface NSString : NSObject
+ (instancetype)stringWithUTF8String:(const char *)s;
@property (readonly) NSUInteger length;
@end
@interface NSArray : NSObject
+ (instancetype)arrayWithObjects:(const id[])o count:(NSUInteger)n;
- (NSUInteger)count;
- (id)objectAtIndexedSubscript:(NSUInteger)i;
- (NSUInteger)countByEnumeratingWithState:(NSFastEnumerationState *)s objects:(id __unsafe_unretained[])o count:(NSUInteger)n;
@end
@interface NSDictionary : NSObject
+ (instancetype)dictionaryWithObjects:(const id[])o forKeys:(const id[])k count:(NSUInteger)n;
- (id)objectForKeyedSubscript:(id)k;
- (NSUInteger)countByEnumeratingWithState:(NSFastEnumerationState *)s objects:(id __unsafe_unretained[])o count:(NSUInteger)n;
@end
@interface NSMutableArray : NSArray
- (void)setObject:(id)o atIndexedSubscript:(NSUInteger)i;
@end
@interface NSMutableDictionary : NSDictionary
- (void)setObject:(id)o forKeyedSubscript:(id)k;
@end
@interface NSValue : NSObject
+ (NSValue *)valueWithBytes:(const void *)v objCType:(const char *)t;
@end
@interface NSNumber : NSValue
+ (NSNumber *)numberWithChar:(char)v;
+ (NSNumber *)numberWithInt:(int)v;
+ (NSNumber *)numberWithUnsignedInt:(unsigned)v;
+ (NSNumber *)numberWithBool:(BOOL)v;
+ (NSNumber *)numberWithDouble:(double)v;
+ (NSNumber *)numberWithInteger:(NSInteger)v;
+ (NSNumber *)numberWithUnsignedInteger:(NSUInteger)v;
@end
@interface A : NSObject
+ (A *)shared;
- (A *)me;
@property (assign) A *next;
@property (assign) id any;
@property NSInteger n;
@property (getter=isOn, setter=putOn:) BOOL on;
- (NSInteger)level;
- (void)setLevel:(NSInteger)n;
@end
typedef A *APointer;
void use(id);
