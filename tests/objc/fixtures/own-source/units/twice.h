extern int sink(int);
static inline int twice(int x) {
  return sink(x) * 2;
}
