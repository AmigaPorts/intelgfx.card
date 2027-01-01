/* SPDX-License-Identifier: MPL-2.0 */
#include <stddef.h>
#include <exec/execbase.h>
#ifdef __amigaos4__
#include <interfaces/exec.h>
#else
#define __NOLIBBASE__
#include <proto/exec.h>
#endif

/* Freestanding GCC emits these calls for structure copies and initializers. */
void* memcpy(void* destination, const void* source, size_t length)
{
#ifdef __amigaos4__
    struct ExecIFace* exec = (struct ExecIFace*)AbsExecBase->MainInterface;
    exec->CopyMem(source, destination, length);
#else
    struct ExecBase* SysBase = *(struct ExecBase**)4;
    CopyMem((APTR)source, destination, length);
#endif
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
