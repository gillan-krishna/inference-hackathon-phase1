#include <stdlib.h>
#include "alloc.h"
int main(void) { alloc_init(); void *p = malloc(8); return p == 0; }
