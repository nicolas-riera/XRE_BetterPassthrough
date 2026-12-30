// Minimal ELF helpers: find a loaded library, look up its dynamic symbols, and redirect one of its imports (GOT slot).
#pragma once
#include <cstdint>

struct ElfImage {
    uintptr_t base = 0;
    const char *path = nullptr;
    bool ok() const { return base != 0; }
};

ElfImage elf_find(const char *basename);
void *elf_sym(const ElfImage &img, const char *name);
// Replaces every JUMP_SLOT/GLOB_DAT of `name` in `img`; returns how many were changed, *old gets the previous target.
int elf_hook_import(const ElfImage &img, const char *name, void *repl, void **old);
