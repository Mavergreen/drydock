/* An ARC unit beside a.m: Foundation's headers read differently under -fobjc-arc. */
#import <Foundation/Foundation.h>
NSUInteger measured(NSString *s) { return [s length]; }
