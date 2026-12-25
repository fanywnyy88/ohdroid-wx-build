/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "elf_image.h"

#include <elf.h>
#include <errno.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

struct image_file {
    const unsigned char *data;
    size_t size;
    const Elf64_Ehdr *header;
    const Elf64_Phdr *segments;
    const Elf64_Phdr *dynamic;
    const Elf64_Phdr *relro;
    uintptr_t first;
    uintptr_t end;
    size_t page_size;
};

struct load_page {
    uint64_t file_offset;
    unsigned int flags;
    bool has_zero_fill;
};

struct dynamic_info {
    uint64_t rela, rela_size, rela_entry;
    uint64_t plt, plt_size, plt_type;
    uint64_t symbols, symbol_entry;
    uint64_t strings, string_size;
    uint64_t hash;
};

static bool contains(uint64_t start, uint64_t length, uint64_t address, uint64_t size)
{
    return address >= start && size <= length && address - start <= length - size;
}

static uintptr_t page_start(const struct image_file *file, uintptr_t address)
{
    return address & ~(file->page_size - 1);
}

static uintptr_t page_end(const struct image_file *file, uintptr_t address)
{
    return page_start(file, address + file->page_size - 1);
}

static const Elf64_Phdr *find_load(const struct image_file *file, uint64_t address,
    uint64_t size, unsigned int flags, bool file_only)
{
    for (size_t i = 0; i < file->header->e_phnum; ++i) {
        const Elf64_Phdr *p = &file->segments[i];
        if (p->p_type == PT_LOAD && (p->p_flags & flags) == flags &&
            contains(p->p_vaddr, file_only ? p->p_filesz : p->p_memsz, address, size))
            return p;
    }
    return NULL;
}

static const void *file_range(const struct image_file *file, uint64_t address,
    uint64_t size, size_t alignment)
{
    const Elf64_Phdr *p = find_load(file, address, size, PF_R, true);
    if (p == NULL)
        return NULL;
    const uint64_t offset = p->p_offset + (address - p->p_vaddr);
    return offset % alignment == 0 ? file->data + offset : NULL;
}

static int read_segments(struct image_file *file)
{
    const Elf64_Ehdr *h = file->header;
    if (file->size < sizeof(*h) || memcmp(h->e_ident, ELFMAG, SELFMAG) != 0 ||
        h->e_ident[EI_CLASS] != ELFCLASS64 || h->e_ident[EI_DATA] != ELFDATA2LSB ||
        h->e_ident[EI_VERSION] != EV_CURRENT || h->e_version != EV_CURRENT ||
        h->e_machine != EM_AARCH64 || h->e_type != ET_DYN || h->e_ehsize != sizeof(*h) ||
        h->e_phentsize != sizeof(Elf64_Phdr) || h->e_phnum == 0 || h->e_phnum == PN_XNUM ||
        h->e_phoff % _Alignof(Elf64_Phdr) != 0 ||
        !contains(0, file->size, h->e_phoff, h->e_phnum * sizeof(Elf64_Phdr)))
        return ENOEXEC;

    file->segments = (const Elf64_Phdr *)(file->data + h->e_phoff);
    file->first = UINTPTR_MAX;
    for (size_t i = 0; i < h->e_phnum; ++i) {
        const Elf64_Phdr *p = &file->segments[i];
        switch (p->p_type) {
        case PT_INTERP:
        case PT_TLS:
            return ENOTSUP;
        case PT_GNU_STACK:
            if (p->p_flags & PF_X)
                return ENOTSUP;
            break;
        case PT_DYNAMIC:
            if (file->dynamic != NULL)
                return ENOEXEC;
            file->dynamic = p;
            break;
        case PT_GNU_RELRO:
            if (file->relro != NULL)
                return ENOEXEC;
            file->relro = p;
            break;
        case PT_LOAD: {
            if (p->p_filesz > p->p_memsz ||
                !contains(0, file->size, p->p_offset, p->p_filesz) ||
                p->p_memsz > UINTPTR_MAX - p->p_vaddr ||
                p->p_vaddr + p->p_memsz > UINTPTR_MAX - (file->page_size - 1) ||
                (p->p_offset % file->page_size) != (p->p_vaddr % file->page_size) ||
                (p->p_flags & PF_R) == 0)
                return ENOEXEC;
            if (p->p_memsz == 0)
                break;
            const uintptr_t start = page_start(file, p->p_vaddr);
            const uintptr_t end = page_end(file, p->p_vaddr + p->p_memsz);
            if (start < file->first)
                file->first = start;
            if (end > file->end)
                file->end = end;
            break;
        }
        }
    }
    if (file->first >= file->end || (h->e_entry != 0 &&
        (h->e_entry % 4 || !find_load(file, h->e_entry, 4, PF_X, true))))
        return ENOEXEC;
    return 0;
}

static int plan_pages(const struct image_file *file, struct load_page *pages)
{
    for (size_t i = 0; i < file->header->e_phnum; ++i) {
        const Elf64_Phdr *p = &file->segments[i];
        if (p->p_type != PT_LOAD || p->p_memsz == 0)
            continue;
        const uintptr_t end = p->p_vaddr + p->p_memsz;
        for (size_t j = 0; j < i; ++j) {
            const Elf64_Phdr *q = &file->segments[j];
            if (q->p_type == PT_LOAD && q->p_memsz != 0 && q->p_vaddr < end &&
                p->p_vaddr < q->p_vaddr + q->p_memsz)
                return ENOEXEC;
        }
        uint64_t offset = page_start(file, p->p_offset);
        const uint64_t file_end = p->p_vaddr + p->p_filesz;
        for (uintptr_t start = page_start(file, p->p_vaddr);
             start < end; start += file->page_size, offset += file->page_size) {
            struct load_page *page = &pages[(start - file->first) / file->page_size];
            const unsigned int flags = page->flags | (p->p_flags & (PF_R | PF_W | PF_X));
            const bool zero_fill = end > file_end && start + file->page_size > file_end;
            if ((flags & PF_X) && ((flags & PF_W) || zero_fill || page->has_zero_fill ||
                (page->flags != 0 && page->file_offset != offset)))
                return ENOEXEC;
            page->file_offset = offset;
            page->flags = flags;
            page->has_zero_fill |= zero_fill;
        }
    }
    return 0;
}

static int seal_relro(const struct image_file *file, struct load_page *pages)
{
    const Elf64_Phdr *r = file->relro;
    if (r == NULL || r->p_memsz == 0)
        return 0;
    if (!contains(file->first, file->end - file->first, r->p_vaddr, r->p_memsz) ||
        r->p_filesz == 0 || r->p_filesz > r->p_memsz)
        return ENOEXEC;
    /* LLD includes page padding in p_memsz. Only the file bytes are RELRO data. */
    const uintptr_t data_end = r->p_vaddr + r->p_filesz;
    uintptr_t first_page = page_start(file, r->p_vaddr);
    const uintptr_t last_page = page_end(file, r->p_vaddr + r->p_memsz);
    /* RELRO may begin inside a page whose earlier bytes belong to ordinary
     * writable data (ld.lld places .data.rel.ro mid-page). Sealing that page
     * would make those bytes read-only, so leave the partial first page
     * writable and seal only pages that lie wholly in the RELRO range. */
    if (first_page < r->p_vaddr)
        first_page += file->page_size;
    for (size_t i = 0; i < file->header->e_phnum; ++i) {
        const Elf64_Phdr *p = &file->segments[i];
        if (p->p_type != PT_LOAD || !(p->p_flags & PF_W) || p->p_memsz == 0)
            continue;
        const uintptr_t p_end = p->p_vaddr + p->p_memsz;
        const uintptr_t overlap_start = p->p_vaddr < first_page ? first_page : p->p_vaddr;
        const uintptr_t overlap_end = p_end > last_page ? last_page : p_end;
        if (overlap_start < overlap_end && (overlap_start < r->p_vaddr || overlap_end > data_end))
            return ENOEXEC;
    }
    for (uintptr_t start = first_page; start < last_page; start += file->page_size) {
        struct load_page *page = &pages[(start - file->first) / file->page_size];
        if (page->flags == 0 || page->flags & PF_X)
            return ENOEXEC;
        page->flags &= ~PF_W;
    }
    return 0;
}

static int map_pages(int fd, const struct image_file *file, const struct load_page *pages,
    uintptr_t bias, bool finalize)
{
    const size_t count = (file->end - file->first) / file->page_size;
    for (size_t i = 0, end; i < count; i = end) {
        const unsigned int flags = pages[i].flags;
        const bool exec = (flags & PF_X) != 0;
        end = i + 1;
        if (flags == 0 || (finalize && (flags & (PF_X | PF_W))))
            continue;
        while (end < count && pages[end].flags == flags &&
            (!exec || pages[end].file_offset == pages[end - 1].file_offset + file->page_size))
            ++end;
        void *start = (void *)(bias + file->first + i * file->page_size);
        const size_t length = (end - i) * file->page_size;
        if (exec) {
            void *mapped = mmap(start, length, PROT_READ | PROT_EXEC, MAP_PRIVATE | MAP_FIXED,
                fd, (off_t)pages[i].file_offset);
            if (mapped == MAP_FAILED)
                mapped = mmap(start, length, PROT_READ, MAP_PRIVATE | MAP_FIXED,
                    fd, (off_t)pages[i].file_offset);
            if (mapped == MAP_FAILED)
                return 2000 + errno;
        } else if (mprotect(start, length, finalize ? PROT_READ : PROT_READ | PROT_WRITE) < 0) {
            return 3000 + errno;
        }
    }
    return 0;
}

static void copy_segments(const struct image_file *file, const struct load_page *pages,
    uintptr_t bias)
{
    for (size_t i = 0; i < file->header->e_phnum; ++i) {
        const Elf64_Phdr *p = &file->segments[i];
        if (p->p_type != PT_LOAD || p->p_filesz == 0 || (p->p_flags & PF_X))
            continue;
        const uintptr_t end = p->p_vaddr + p->p_filesz;
        for (uintptr_t addr = p->p_vaddr; addr < end;) {
            const uintptr_t page = page_start(file, addr);
            const uintptr_t next = page + file->page_size;
            const uintptr_t stop = next < end ? next : end;
            /* Read-only bytes sharing a signed code page are already present. */
            if (!(pages[(page - file->first) / file->page_size].flags & PF_X))
                memcpy((void *)(bias + addr), file->data + p->p_offset + (addr - p->p_vaddr),
                    stop - addr);
            addr = stop;
        }
    }
}

static int read_dynamic(const struct image_file *file, struct dynamic_info *info)
{
    const Elf64_Phdr *p = file->dynamic;
    const Elf64_Dyn *entries = file_range(file, p->p_vaddr, p->p_filesz, _Alignof(Elf64_Dyn));
    if (entries == NULL || p->p_filesz % sizeof(*entries) ||
        (const unsigned char *)entries - file->data != (ptrdiff_t)p->p_offset)
        return ENOEXEC;
    for (size_t i = 0; i < p->p_filesz / sizeof(*entries); ++i) {
        const uint64_t value = entries[i].d_un.d_val;
        switch (entries[i].d_tag) {
        case DT_NULL: return 0;
        case DT_RELA: info->rela = value; break;
        case DT_RELASZ: info->rela_size = value; break;
        case DT_RELAENT: info->rela_entry = value; break;
        case DT_JMPREL: info->plt = value; break;
        case DT_PLTRELSZ: info->plt_size = value; break;
        case DT_PLTREL: info->plt_type = value; break;
        case DT_SYMTAB: info->symbols = value; break;
        case DT_SYMENT: info->symbol_entry = value; break;
        case DT_STRTAB: info->strings = value; break;
        case DT_STRSZ: info->string_size = value; break;
        case DT_HASH: info->hash = value; break;
        case DT_NEEDED: /* Dependencies are supplied by the explicit resolver. */
        case DT_SONAME:
        case DT_SYMBOLIC:
        case DT_BIND_NOW:
        case DT_FLAGS_1:
        case DT_GNU_HASH:
        case DT_PLTGOT:
        case DT_RELACOUNT:
        case DT_INIT_ARRAY:
        case DT_FINI_ARRAY:
        case DT_PREINIT_ARRAY:
            break;
        case DT_FLAGS:
            if (value & (DF_TEXTREL | DF_STATIC_TLS))
                return ENOTSUP;
            break;
        case DT_INIT:
        case DT_FINI:
        case DT_INIT_ARRAYSZ:
        case DT_FINI_ARRAYSZ:
        case DT_PREINIT_ARRAYSZ:
            if (value != 0)
                return ENOTSUP;
            break;
        default:
            return ENOTSUP;
        }
    }
    return ENOEXEC;
}

struct binding {
    const struct image_file *file;
    const Elf64_Sym *symbols;
    size_t symbol_count;
    const char *strings;
    size_t string_size;
    uintptr_t bias;
    uml_ohos_elf_resolve resolve;
    void *context;
};

static int symbol_address(const struct binding *binding, size_t index, uintptr_t *address)
{
    if (index == STN_UNDEF) {
        *address = 0;
        return 0;
    }
    if (index >= binding->symbol_count)
        return ENOEXEC;
    const Elf64_Sym *s = &binding->symbols[index];
    const unsigned int type = ELF64_ST_TYPE(s->st_info);
    if (type == STT_TLS || type == STT_GNU_IFUNC)
        return ENOTSUP;
    if (s->st_shndx == SHN_ABS) {
        *address = s->st_value;
        return 0;
    }
    if (s->st_shndx != SHN_UNDEF) {
        if (s->st_shndx >= SHN_LORESERVE || s->st_value > UINTPTR_MAX - binding->bias)
            return ENOEXEC;
        *address = binding->bias + s->st_value;
        return 0;
    }
    if (s->st_name >= binding->string_size ||
        !memchr(binding->strings + s->st_name, '\0', binding->string_size - s->st_name))
        return ENOEXEC;
    const int error = binding->resolve == NULL ? ENOENT :
        binding->resolve(binding->context, binding->strings + s->st_name, address);
    if (error == ENOENT && ELF64_ST_BIND(s->st_info) == STB_WEAK) {
        *address = 0;
        return 0;
    }
    return error;
}

static int apply_rela(const struct binding *binding, uint64_t table, uint64_t size)
{
    if (size == 0)
        return 0;
    const Elf64_Rela *entries = file_range(binding->file, table, size, _Alignof(Elf64_Rela));
    if (entries == NULL || size % sizeof(*entries))
        return ENOEXEC;
    for (size_t i = 0; i < size / sizeof(*entries); ++i) {
        const Elf64_Rela *r = &entries[i];
        const unsigned int type = ELF64_R_TYPE(r->r_info);
        const size_t index = ELF64_R_SYM(r->r_info);
        if (type == R_AARCH64_NONE)
            continue;
        if (!find_load(binding->file, r->r_offset, sizeof(uint64_t), PF_W, false))
            return ENOEXEC;
        uintptr_t value = binding->bias;
        switch (type) {
        case R_AARCH64_RELATIVE:
            if (index != STN_UNDEF)
                return ENOEXEC;
            break;
        case R_AARCH64_ABS64:
        case R_AARCH64_GLOB_DAT:
        case R_AARCH64_JUMP_SLOT: {
            const int error = symbol_address(binding, index, &value);
            if (error != 0)
                return error;
            break;
        }
        default:
            return ENOTSUP;
        }
        /* ELF64 relocation arithmetic writes the low 64 bits of S+A or B+A. */
        const uint64_t relocated = value + (uint64_t)r->r_addend;
        memcpy((void *)(binding->bias + r->r_offset), &relocated, sizeof(relocated));
    }
    return 0;
}

static int relocate(const struct image_file *file, uintptr_t bias,
    uml_ohos_elf_resolve resolve, void *context)
{
    if (file->dynamic == NULL)
        return 0;
    struct dynamic_info info = {0};
    int error = read_dynamic(file, &info);
    if (error != 0 || (info.rela_size == 0 && info.plt_size == 0))
        return error;
    if ((info.rela_size != 0 && info.rela_entry != sizeof(Elf64_Rela)) ||
        (info.plt_size != 0 && info.plt_type != DT_RELA) || info.symbol_entry != sizeof(Elf64_Sym))
        return ENOEXEC;
    const uint32_t *hash = file_range(file, info.hash, 2 * sizeof(*hash), _Alignof(uint32_t));
    if (hash == NULL || hash[1] == 0)
        return ENOEXEC;
    const struct binding binding = {
        .file = file,
        .symbols = file_range(file, info.symbols, hash[1] * sizeof(Elf64_Sym), _Alignof(Elf64_Sym)),
        .symbol_count = hash[1],
        .strings = file_range(file, info.strings, info.string_size, 1),
        .string_size = info.string_size,
        .bias = bias,
        .resolve = resolve,
        .context = context,
    };
    if (binding.symbols == NULL || binding.strings == NULL || binding.string_size == 0)
        return ENOEXEC;
    error = apply_rela(&binding, info.rela, info.rela_size);
    return error == 0 ? apply_rela(&binding, info.plt, info.plt_size) : error;
}

static int install_image(int fd, struct image_file *file, uintptr_t start, size_t length,
    uml_ohos_elf_resolve resolve, void *context, struct uml_ohos_elf_image *image)
{
    int error = read_segments(file);
    if (error != 0)
        return error;
    const size_t span = file->end - file->first;
    if (span > length)
        return 1001;
    if (start < file->first)
        return 1002;
    const uintptr_t bias = start - file->first;
    struct load_page *pages = calloc(span / file->page_size, sizeof(*pages));
    if (pages == NULL)
        return 1003;
    error = plan_pages(file, pages);
    if (error == 0)
        error = seal_relro(file, pages);
    if (error == 0)
        error = map_pages(fd, file, pages, bias, false);
    if (error == 0) {
        copy_segments(file, pages, bias);
        error = relocate(file, bias, resolve, context);
    }
    if (error == 0)
        error = map_pages(fd, file, pages, bias, true);
    free(pages);
    if (error == 0) {
        image->load_bias = bias;
        image->entry = file->header->e_entry != 0 ? bias + file->header->e_entry : 0;
        image->length = span;
    }
    return error;
}

int uml_ohos_elf_first_load(int fd, uintptr_t *first)
{
    if (first == NULL)
        return EINVAL;
    const long page = sysconf(_SC_PAGESIZE);
    if (page <= 0 || (page & (page - 1)))
        return EINVAL;
    Elf64_Ehdr header;
    const ssize_t header_read = pread(fd, &header, sizeof(header), 0);
    if (header_read < 0)
        return errno;
    if ((size_t)header_read != sizeof(header))
        return EIO;
    if (memcmp(header.e_ident, ELFMAG, SELFMAG) != 0 ||
        header.e_ident[EI_CLASS] != ELFCLASS64 || header.e_ident[EI_DATA] != ELFDATA2LSB ||
        header.e_ident[EI_VERSION] != EV_CURRENT || header.e_version != EV_CURRENT ||
        header.e_machine != EM_AARCH64 || header.e_type != ET_DYN ||
        header.e_phentsize != sizeof(Elf64_Phdr) || header.e_phnum == 0 ||
        header.e_phnum == PN_XNUM || header.e_phoff % _Alignof(Elf64_Phdr) != 0 ||
        header.e_phoff > INT64_MAX - header.e_phnum * sizeof(Elf64_Phdr))
        return ENOEXEC;
    uintptr_t lowest = UINTPTR_MAX;
    for (size_t index = 0; index < header.e_phnum; ++index) {
        Elf64_Phdr segment;
        const off_t offset = (off_t)(header.e_phoff + index * sizeof(segment));
        const ssize_t read_count = pread(fd, &segment, sizeof(segment), offset);
        if (read_count < 0)
            return errno;
        if ((size_t)read_count != sizeof(segment))
            return EIO;
        if (segment.p_type != PT_LOAD || segment.p_memsz == 0)
            continue;
        if (segment.p_memsz > UINTPTR_MAX - segment.p_vaddr)
            return ENOEXEC;
        const uintptr_t start = (uintptr_t)segment.p_vaddr & ~((uintptr_t)page - 1);
        if (start < lowest)
            lowest = start;
    }
    if (lowest == UINTPTR_MAX)
        return ENOEXEC;
    *first = lowest;
    return 0;
}

int uml_ohos_elf_load(int fd, void *window, size_t length,
    uml_ohos_elf_resolve resolve, void *context, struct uml_ohos_elf_image *image)
{
    const long page = sysconf(_SC_PAGESIZE);
    const uintptr_t start = (uintptr_t)window;
    if (image == NULL || page <= 0 || (page & (page - 1)) || start == 0 ||
        start % page || length == 0 || length % page || length > UINTPTR_MAX - start)
        return EINVAL;
    *image = (struct uml_ohos_elf_image){0};
    struct stat status;
    if (fstat(fd, &status) < 0)
        return errno;
    if (!S_ISREG(status.st_mode) || status.st_size < (off_t)sizeof(Elf64_Ehdr) ||
        (uintmax_t)status.st_size > PTRDIFF_MAX)
        return ENOEXEC;
    void *data = malloc((size_t)status.st_size);
    if (data == NULL)
        return 1004;
    for (size_t done = 0; done < (size_t)status.st_size;) {
        const ssize_t read_count = pread(fd, (char *)data + done,
            (size_t)status.st_size - done, (off_t)done);
        if (read_count < 0 && errno == EINTR)
            continue;
        if (read_count <= 0) {
            free(data);
            return read_count < 0 ? 1005 : 1006;
        }
        done += (size_t)read_count;
    }
    struct image_file file = {
        .data = data,
        .size = status.st_size,
        .header = data,
        .page_size = page,
    };
    const int error = install_image(fd, &file, start, length, resolve, context, image);
    free(data);
    return error;
}
