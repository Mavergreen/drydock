/* Fixture: functions whose DWARF linkage names Mach-O spells two ways: main's block, whose invoke function
 * (__main_block_invoke) the symbol table gives one more leading '_', and a C function under asm("_plain"), spelled
 * alike in both. Each holds a send. Read as bytes, never executed. */
#import <objc/NSObject.h>

id plain(id x) __asm__("_plain");
__attribute__((noinline, used)) id plain(id x) { return [x description]; }

static id (^volatile block)(id);

int main(int argc, char **argv) {
    (void)argv;
    block = ^id(id x) { return [x self]; };
    if (argc > 99) return (int)(long)block(plain(nil));
    return 0;
}
