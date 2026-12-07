#include "alloc.h"
int main(void) { alloc_init(); return alloc_get() == 0; }
