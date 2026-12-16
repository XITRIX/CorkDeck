/* The offline Steam fixtures only use a blocking random source. */
#pragma once
#include <errno.h>
#include <stdlib.h>
#include <unistd.h>
static inline ssize_t getrandom(void *data, size_t size, unsigned int flags)
{
    if (flags) { errno = EINVAL; return -1; }
    arc4random_buf(data, size);
    return size;
}
