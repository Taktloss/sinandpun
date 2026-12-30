/* The prebuilt Dawn library was compiled against glibc 2.38 or newer. These are the four newer names it uses, so that
   the package also runs on glibc 2.35. The only difference: the new versions additionally accept 0b numbers. */
#undef _GNU_SOURCE
#include <stdlib.h>
#pragma GCC visibility push(hidden)
long __isoc23_strtol(const char *text, char **end, int base) { return strtol(text, end, base); }
unsigned long __isoc23_strtoul(const char *text, char **end, int base) { return strtoul(text, end, base); }
long long __isoc23_strtoll(const char *text, char **end, int base) { return strtoll(text, end, base); }
unsigned long long __isoc23_strtoull(const char *text, char **end, int base) { return strtoull(text, end, base); }

/* The same for liblzma, where this function is new in 5.4. struct filter is lzma_filter; an unknown id ends the list. */
struct filter { unsigned long long id; void *options; };
void lzma_filters_free(struct filter *filters, const void *allocator) {
    (void)allocator;   /* the disc import always passes NULL */
    for (; filters && filters->id != ~0ull; ++filters) {
        free(filters->options);
        filters->options = NULL;
        filters->id = ~0ull;
    }
}
