// Force-included into C files by picovm_redirect_malloc() (CMakeLists.txt):
// makes malloc/calloc/realloc/free in those files use the VM heap, with no
// source changes. Don't include it yourself.
//
// <stdlib.h> comes first so its own declarations are seen before the macros.
// The macros are object-like, so function pointers (e.g. a destructor set to
// `free`) are redirected too. A struct member named malloc/free in the
// redirected code will fail to compile rather than misbehave; leave such a
// file out of picovm_redirect_malloc().
//
// C only: C++ allocates through operator new, which is already redirected.
#ifndef VM_MALLOC_REDIRECT_H
#define VM_MALLOC_REDIRECT_H

#ifndef __cplusplus

#include <stdlib.h>
#include "vm.h"

#define malloc  vm_malloc
#define calloc  vm_calloc
#define realloc vm_realloc
#define free    vm_free

#endif // __cplusplus
#endif // VM_MALLOC_REDIRECT_H
