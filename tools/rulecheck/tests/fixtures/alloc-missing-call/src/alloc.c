#include <stdlib.h>
#include "alloc.h"
static unsigned char *pool;
void alloc_init(void) { pool = malloc(1024); }
void *alloc_get(void) { return pool; }
