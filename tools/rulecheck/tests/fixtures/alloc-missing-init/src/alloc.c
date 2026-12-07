#include <stdlib.h>
#include "alloc.h"
static unsigned char *pool;
void *alloc_get(void) { pool = malloc(1024); return pool; }
