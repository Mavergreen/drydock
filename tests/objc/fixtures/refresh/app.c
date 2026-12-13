/* Fixture: drydock-objc refresh. app 7Ab calls demo::helper (resolve/demo.c, built with DIS 1V1) and
 * demo_x::helper (demo_x.c, 3V3). Linked against the pinned 10.9 SDK, read as bytes, never executed. */
extern long demo_helper(void) __asm__("__RNvCs1V1_4demo6helper");
extern long demo_x_helper(void) __asm__("__RNvCs3V3_6demo_x6helper");
long unique(void) __asm__("__RNvCs7Ab_3app6unique");
__attribute__((noinline, used)) long unique(void) { return 1; }
int main(int argc, char **argv) {
    (void)argv;
    if (argc > 99) return (int)(unique() + demo_helper() + demo_x_helper());
    return 0;
}
