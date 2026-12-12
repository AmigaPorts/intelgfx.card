/* SPDX-License-Identifier: MPL-2.0 */
#include <stddef.h>
#include <exec/execbase.h>
#define __NOLIBBASE__
#include <proto/exec.h>

/* Freestanding GCC emits these calls for structure copies and initializers. */
void* memcpy(void* destination, const void* source, size_t length)
{
    struct ExecBase* SysBase = *(struct ExecBase**)4;
    CopyMem((APTR)source, destination, length);
    return destination;
}

void* memset(void* destination, int value, size_t length)
{
    unsigned char* output = destination;
    while (length--) {
        *output++ = value;
    }
    return destination;
}
