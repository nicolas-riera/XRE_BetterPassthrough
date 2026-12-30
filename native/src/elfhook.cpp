#include "elfhook.h"

#include <elf.h>
#include <link.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

namespace {
struct Dyn {
    const ElfW(Sym) *sym = nullptr;
    const char *str = nullptr;
    const ElfW(Rela) *jmprel = nullptr, *rela = nullptr;
    size_t njmprel = 0, nrela = 0;
    const uint32_t *gnu = nullptr;
    const uint32_t *sysv = nullptr;
};

bool read_dyn(uintptr_t base, Dyn &d) {
    auto *eh = reinterpret_cast<const ElfW(Ehdr) *>(base);
    auto *ph = reinterpret_cast<const ElfW(Phdr) *>(base + eh->e_phoff);
    const ElfW(Dyn) *dyn = nullptr;
    for (int i = 0; i < eh->e_phnum; i++)
        if (ph[i].p_type == PT_DYNAMIC) dyn = reinterpret_cast<const ElfW(Dyn) *>(base + ph[i].p_vaddr);
    if (!dyn) return false;
    for (; dyn->d_tag != DT_NULL; dyn++) {
        const uintptr_t p = base + dyn->d_un.d_ptr;
        switch (dyn->d_tag) {
        case DT_SYMTAB: d.sym = reinterpret_cast<const ElfW(Sym) *>(p); break;
        case DT_STRTAB: d.str = reinterpret_cast<const char *>(p); break;
        case DT_JMPREL: d.jmprel = reinterpret_cast<const ElfW(Rela) *>(p); break;
        case DT_PLTRELSZ: d.njmprel = dyn->d_un.d_val / sizeof(ElfW(Rela)); break;
        case DT_RELA: d.rela = reinterpret_cast<const ElfW(Rela) *>(p); break;
        case DT_RELASZ: d.nrela = dyn->d_un.d_val / sizeof(ElfW(Rela)); break;
        case DT_GNU_HASH: d.gnu = reinterpret_cast<const uint32_t *>(p); break;
        case DT_HASH: d.sysv = reinterpret_cast<const uint32_t *>(p); break;
        }
    }
    return d.sym && d.str;
}
} // namespace

ElfImage elf_find(const char *basename) {
    struct Ctx { const char *want; ElfImage out; } c{basename, {}};
    dl_iterate_phdr([](dl_phdr_info *i, size_t, void *p) {
        auto *c = static_cast<Ctx *>(p);
        if (!i->dlpi_name) return 0;
        const char *b = strrchr(i->dlpi_name, '/');
        if (strcmp(b ? b + 1 : i->dlpi_name, c->want)) return 0;
        for (int k = 0; k < i->dlpi_phnum; k++)
            if (i->dlpi_phdr[k].p_type == PT_LOAD && i->dlpi_phdr[k].p_offset == 0) {
                c->out.base = i->dlpi_addr + i->dlpi_phdr[k].p_vaddr;
                c->out.path = i->dlpi_name;
                return 1;
            }
        return 0;
    }, &c);
    return c.out;
}

void *elf_sym(const ElfImage &img, const char *name) {
    Dyn d;
    if (!img.ok() || !read_dyn(img.base, d)) return nullptr;
    auto match = [&](uint32_t i) { return d.sym[i].st_shndx != SHN_UNDEF && !strcmp(d.str + d.sym[i].st_name, name); };
    if (d.gnu) {
        uint32_t h = 5381;
        for (const char *p = name; *p; p++) h = h * 33 + (uint8_t)*p;
        const uint32_t nb = d.gnu[0], off = d.gnu[1], bloom = d.gnu[2];
        const uint32_t *buckets = d.gnu + 4 + bloom * (sizeof(ElfW(Addr)) / 4), *chain = buckets + nb;
        uint32_t i = nb ? buckets[h % nb] : 0;
        if (i < off) return nullptr;
        for (;; i++) {
            const uint32_t v = chain[i - off];
            if ((v | 1) == (h | 1) && match(i)) return reinterpret_cast<void *>(img.base + d.sym[i].st_value);
            if (v & 1) return nullptr;
        }
    }
    if (d.sysv)
        for (uint32_t i = 0; i < d.sysv[1]; i++)
            if (match(i)) return reinterpret_cast<void *>(img.base + d.sym[i].st_value);
    return nullptr;
}

int elf_hook_import(const ElfImage &img, const char *name, void *repl, void **old) {
    Dyn d;
    if (!img.ok() || !read_dyn(img.base, d)) return 0;
    const uintptr_t page = sysconf(_SC_PAGESIZE);
    int n = 0;
    auto scan = [&](const ElfW(Rela) *r, size_t count) {
        for (size_t i = 0; i < count; i++) {
            const uint32_t type = ELF64_R_TYPE(r[i].r_info), s = ELF64_R_SYM(r[i].r_info);
            if ((type != R_AARCH64_JUMP_SLOT && type != R_AARCH64_GLOB_DAT) || strcmp(d.str + d.sym[s].st_name, name)) continue;
            auto *slot = reinterpret_cast<void **>(img.base + r[i].r_offset);
            void *cur = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
            if (cur == repl) continue;
            const uintptr_t pg = reinterpret_cast<uintptr_t>(slot) & ~(page - 1);
            if (mprotect(reinterpret_cast<void *>(pg), page, PROT_READ | PROT_WRITE)) continue;
            if (old) *old = cur;
            __atomic_store_n(slot, repl, __ATOMIC_RELEASE);
            mprotect(reinterpret_cast<void *>(pg), page, PROT_READ); // RELRO again (every hooked library is linked with -z now)
            n++;
        }
    };
    scan(d.jmprel, d.njmprel), scan(d.rela, d.nrela);
    return n;
}
