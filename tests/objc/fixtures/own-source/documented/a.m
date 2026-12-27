/* Compiled as drydock-objc(1) says; every send here closes. */
#import <Foundation/Foundation.h>
void lowercased(NSMutableArray *to, NSArray *from) {
    for (NSString *s in from) { [to addObject:[s lowercaseString]]; }
}
int cast(NSDictionary *d) { return [(NSNumber *)d[@"n"] intValue]; }
int typed(NSDictionary *d) {
    NSNumber *n = d[@"n"];
    return [n intValue];
}
id split(NSDictionary *d, id x, id y) {
    NSDictionary *inner = d[x];
    return inner[y];
}
int main(void) { return 0; }
