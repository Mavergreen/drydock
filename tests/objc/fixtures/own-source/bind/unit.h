/* A type and a function that unit.m's debug info cites, so that compiled without preprocessing it names two files. */
@interface NSObject
- (unsigned long)hash;
@end
static inline unsigned long mixed(unsigned long x) { return x ^ x >> 7; }
