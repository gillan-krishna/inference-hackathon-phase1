#ifndef INFER_ALLOC_H
#define INFER_ALLOC_H

#include <stddef.h>

void alloc_init(void);
void alloc_shutdown(void);
void *alloc_aligned(size_t size, size_t align);
size_t alloc_capacity_bytes(void);
size_t alloc_used_bytes(void);

void *alloc_pool_malloc(size_t size);
void *alloc_pool_calloc(size_t nmemb, size_t size);
void *alloc_pool_realloc(void *ptr, size_t size);
void alloc_pool_free(void *ptr);

#endif /* INFER_ALLOC_H */
