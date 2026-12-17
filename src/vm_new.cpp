// C++ operator new/delete on the VM heap, so std::vector, std::string, new T
// etc. live in virtual memory without source changes. The SDK's own versions
// are turned off with PICO_CXX_DISABLE_ALLOCATION_OVERRIDES=1 (set in
// CMakeLists.txt). Before vm_init() succeeds, vm_malloc falls back to the SRAM
// heap, so global constructors that allocate still work.

#include <cstddef>
#include <cstdint>
#include <new>
#include "vm.h"

namespace {

[[noreturn]] void out_of_memory() {
#if __cpp_exceptions
    throw std::bad_alloc();
#else
    panic_handler();
#endif
}

void *alloc(std::size_t n) {
    void *p = vm_malloc(n ? n : 1);   // new must return a unique pointer for 0
    if (p == nullptr)
        out_of_memory();
    return p;
}

// Over-aligned new (alignment > 8): allocate extra, align inside the block,
// and keep the original pointer just before the aligned one so delete can
// find it.
void *alloc_aligned(std::size_t n, std::align_val_t al) {
    std::size_t a = static_cast<std::size_t>(al);
    if (a <= 8)
        return alloc(n);
    void *raw = alloc(n + a + sizeof(void *));
    std::uintptr_t start = reinterpret_cast<std::uintptr_t>(raw) + sizeof(void *);
    std::uintptr_t aligned = (start + a - 1) & ~(std::uintptr_t)(a - 1);
    reinterpret_cast<void **>(aligned)[-1] = raw;
    return reinterpret_cast<void *>(aligned);
}

void free_aligned(void *p, std::align_val_t al) {
    if (p == nullptr)
        return;
    if (static_cast<std::size_t>(al) <= 8)
        vm_free(p);
    else
        vm_free(static_cast<void **>(p)[-1]);
}

} // namespace

void *operator new(std::size_t n)                                    { return alloc(n); }
void *operator new[](std::size_t n)                                  { return alloc(n); }
void *operator new(std::size_t n, const std::nothrow_t &) noexcept   { return vm_malloc(n ? n : 1); }
void *operator new[](std::size_t n, const std::nothrow_t &) noexcept { return vm_malloc(n ? n : 1); }

void operator delete(void *p) noexcept                               { vm_free(p); }
void operator delete[](void *p) noexcept                             { vm_free(p); }
void operator delete(void *p, std::size_t) noexcept                  { vm_free(p); }
void operator delete[](void *p, std::size_t) noexcept                { vm_free(p); }
void operator delete(void *p, const std::nothrow_t &) noexcept       { vm_free(p); }
void operator delete[](void *p, const std::nothrow_t &) noexcept     { vm_free(p); }

void *operator new(std::size_t n, std::align_val_t a)                { return alloc_aligned(n, a); }
void *operator new[](std::size_t n, std::align_val_t a)              { return alloc_aligned(n, a); }
void *operator new(std::size_t n, std::align_val_t a, const std::nothrow_t &) noexcept {
#if __cpp_exceptions
    try { return alloc_aligned(n, a); } catch (...) { return nullptr; }
#else
    return alloc_aligned(n, a);   // panics on failure without exceptions
#endif
}
void *operator new[](std::size_t n, std::align_val_t a, const std::nothrow_t &t) noexcept {
    return operator new(n, a, t);
}

void operator delete(void *p, std::align_val_t a) noexcept                     { free_aligned(p, a); }
void operator delete[](void *p, std::align_val_t a) noexcept                   { free_aligned(p, a); }
void operator delete(void *p, std::size_t, std::align_val_t a) noexcept        { free_aligned(p, a); }
void operator delete[](void *p, std::size_t, std::align_val_t a) noexcept      { free_aligned(p, a); }
void operator delete(void *p, std::align_val_t a, const std::nothrow_t &) noexcept   { free_aligned(p, a); }
void operator delete[](void *p, std::align_val_t a, const std::nothrow_t &) noexcept { free_aligned(p, a); }
