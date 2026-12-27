/* Sends to an id<...>, the SDK's protocols declared as a source can have them: as 10.9 has them but for methods left out,
 * as a newer SDK does, or the program's own of the same name. */
#include "close.h"
typedef struct _NSZone NSZone;
@protocol NSObject
- (NSUInteger)hash;
@optional
- (NSString *)debugDescription;
@end
@protocol NSCopying
- (id)copyWithZone:(NSZone *)z;
@end
@protocol NSCoding
- (void)encodeWithCoder:(id)c;
@end
@protocol NSSecureCoding <NSCoding>
+ (BOOL)supportsSecureCoding;
@end
@protocol NSFastEnumeration
- (NSUInteger)countByEnumeratingWithState:(NSFastEnumerationState *)s objects:(id __unsafe_unretained[])o count:(NSUInteger)n;
@end
@protocol NSLocking
- (void)lock;
@end
@protocol ICDeviceDelegate <NSObject>
- (void)didRemoveDevice:(id)d;
@end
/* 10.15's: 10.9's has no such method */
@protocol ICCameraDeviceDelegate <ICDeviceDelegate>
- (void)cameraDevice:(id)c didReceiveThumbnail:(void *)t forItem:(id)i error:(id)e;
@end
@protocol Already
- (BOOL)containsString:(NSString *)s;
@end
@protocol Copied <NSCopying>
@end
@protocol OnlyCast
- (id)brandNew;
@end
@protocol NSMutableCopying
- (id)mutableCopyWithZone:(NSZone *)z;
- (id)brandNew;
@end
@protocol NSPasteboardWriting <OnlyCast>
- (id)writableTypesForPasteboard:(id)p;
@end
@protocol NSUserInterfaceValidations <NSCopying>
@end
@protocol NSTableViewDataSource
- (long)numberOfRowsInTableView:(id)t;
@end
@protocol NSValidatedUserInterfaceItem
- (SEL)action;
@optional
- (long)tag;
@end
@protocol NSDecimalNumberBehaviors
- (NSUInteger)roundingMode;
- (short)scale;
@optional
- (short)scale;
@end
@protocol NSDiscardableContent;
@interface Adopter : NSObject <NSCopying, Already> { id<NSCopying> _item; }
@property (assign) id<NSCopying> other;
@end
@implementation Adopter
@synthesize other = _other;
- (id)copyWithZone:(NSZone *)z { return self; }
- (BOOL)containsString:(NSString *)s { return 0; }
- (id)item { return [_item copyWithZone:0]; }
- (id)another { return [self.other copyWithZone:0]; }
@end
id required_method(id<NSCopying> o) { return [o copyWithZone:0]; }
id second_of_two(id<Already, NSCopying> o) { return [o copyWithZone:0]; }
void inherited_method(id<NSSecureCoding> o, id c) { [o encodeWithCoder:c]; }
void loop(id<NSFastEnumeration> o) { for (id e in o) { use(e); } }
void removed(id<ICDeviceDelegate> o) { [o didRemoveDevice:0]; }
NSUInteger rounding(id<NSDecimalNumberBehaviors> o) { return [o roundingMode]; }

id optional_method(id<NSObject> o) { return [o debugDescription]; }
BOOL own_with_newer_method(id<Already> o) { return [o containsString:0]; }
id own_only_cast(id x) { return [(id<OnlyCast>)x brandNew]; }
id own_that_inherits(id<Copied> o) { return [o copyWithZone:0]; }
id own_of_sdk_name(id<NSMutableCopying> o) { return [o mutableCopyWithZone:0]; }
id own_method_of_sdk_name(id<NSMutableCopying> o) { return [o brandNew]; }
id sdk_name_inherits_own(id<NSPasteboardWriting> o) { return [o writableTypesForPasteboard:0]; }
id inherits_in_source_alone(id<NSUserInterfaceValidations> o) { return [o copyWithZone:0]; }
long required_in_source_alone(id<NSTableViewDataSource> o) { return [o numberOfRowsInTableView:0]; }
long optional_in_source_alone(id<NSValidatedUserInterfaceItem> o) { return [o tag]; }
short required_and_optional(id<NSDecimalNumberBehaviors> o) { return [o scale]; }
void newer_method(id<ICCameraDeviceDelegate> o) { [o cameraDevice:0 didReceiveThumbnail:0 forItem:0 error:0]; }
void beside_a_newer_method(id<ICCameraDeviceDelegate> o) { [o didRemoveDevice:0]; }
void declared_nowhere(id o) { [(id<NSDiscardableContent>)o beginContentAccess]; }
/* 10.9's NSOpenGLContext has no -lock, and a later SDK's adopts NSLocking. */
void adopted_later(id<NSLocking> o) { [o lock]; }
/* The binary gives this receiver's class; 10.9 has a class of the protocol's name too. */
@protocol NSTextAttachmentCell
- (BOOL)wantsToTrackMouse;
@end
BOOL measured(void) { return [(id<NSTextAttachmentCell>)[NSString string] wantsToTrackMouse]; }
