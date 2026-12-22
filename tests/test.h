#include <fjord.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s failed (%s)\n", __FILE__, __LINE__, #expr, fj_error()); \
    exit(1); \
} } while (0)
