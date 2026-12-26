/* folds.m's caller, whose inlined function comes from a header. */
#include "twice.h"
extern int fold1(int), fold2(int), live(int);
int sink(int x) { return x ^ 5; }
int main(void) {
  return fold1(1) + fold2(2) + live(3) + twice(live(4));
}
