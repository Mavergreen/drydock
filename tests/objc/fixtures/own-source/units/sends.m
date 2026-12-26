/* A send, and no static function. */
@interface C
- (int)n;
@end
int one(C *c) { return [c n]; }
