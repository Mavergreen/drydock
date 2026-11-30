/* Fixture: an inline map from a .dSYM; see app.c. fixture::remote (never inlined) calls fixture::leaf, which
 * is defined in app.c alone: ThinLTO imports and inlines it, so its abstract origin is in app.c's unit. */
typedef void *obj_t;

obj_t leaf(obj_t d) __asm__("__RNvCs1In_7fixture4leaf");
obj_t remote(obj_t d) __asm__("__RNvCs1In_7fixture6remote");

__attribute__((noinline, used)) obj_t remote(obj_t d) { return leaf(d); }
