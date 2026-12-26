/* What objc-own-source-test.sh's units compile: two functions identical-code folding merges, and one nothing calls. */
extern int sink(int);
__attribute__((noinline)) int fold1(int x) { return sink(x) + sink(x + 1); }
__attribute__((noinline)) int fold2(int x) { return sink(x) + sink(x + 1); }
__attribute__((noinline)) int unused(int x) {
  return sink(x) * 3;
}
__attribute__((noinline)) int live(int x) {
  int y = sink(x);
  return y + sink(y * 2);
}
