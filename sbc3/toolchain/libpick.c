/*
 * Picks what a program needs out of the C library, for cc.
 *
 * vlink reads all of a library's 1400 members before it knows which ones it
 * wants, which takes 8 seconds and more memory than the board can spare. So
 * this follows the undefined symbols from the program's own objects, through
 * the libraries' indexes, and copies the members they lead to into a small
 * library for vlink to use instead. It can pick too many, as it doesn't look
 * at what the program defines itself, but never too few. vlink has the
 * final say.
 */
#include <elf.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <ar.h>
#include <sys/mman.h>
#include <sys/stat.h>

#define MAX_LIBS 4

struct symbol {
    const char *name;
    uint32_t offset;            // of the member's header
    struct symbol *next;
};

struct lib {
    const unsigned char *map;
    size_t size;
    struct symbol *symbols;
    struct symbol **hash;
    uint32_t n_hash;
    uint32_t *picked;           // members' offsets
    uint32_t n_picked;
    uint32_t n_followed;
    uint32_t n_max;
};

static struct lib libs[MAX_LIBS];
static int n_libs;

static uint32_t get32(const unsigned char *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | (p[2] << 8) | p[3];
}

static const unsigned char *map_file(const char *path, size_t *size) {
    struct stat st;
    void *p;
    int fd = open(path, O_RDONLY | O_CLOEXEC);

    if (fd < 0) {
        return NULL;
    }
    if ((fstat(fd, &st) != 0) || (st.st_size < SARMAG)) {
        close(fd);
        return NULL;
    }
    *size = st.st_size;
    p = mmap(NULL, *size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    return (p == MAP_FAILED) ? NULL : p;
}

static uint32_t hash_name(const char *s) {
    uint32_t h = 5381;

    while (*s != '\0') {
        h = h * 33 + (unsigned char)*s++;
    }
    return h;
}

// The size of the member at offset, or -1 if there isn't one
static long member_size(const unsigned char *map, size_t size, size_t offset) {
    const struct ar_hdr *h = (const struct ar_hdr *)(map + offset);
    long len;

    if ((offset + sizeof(*h) > size) || (memcmp(h->ar_fmag, ARFMAG, 2) != 0)) {
        return -1;
    }
    len = atol(h->ar_size);
    return ((len < 0) || (len > (long)(size - offset - sizeof(*h)))) ? -1 : len;
}

// Read a library's index into a hash table
static int open_lib(const char *path) {
    struct lib *l = &libs[n_libs];
    const unsigned char *index;
    const char *name;
    const char *end;
    long len;
    uint32_t n;

    if (n_libs == MAX_LIBS) {
        return -1;
    }
    l->map = map_file(path, &l->size);
    if ((l->map == NULL) || (memcmp(l->map, ARMAG, SARMAG) != 0)) {
        return -1;
    }
    n_libs++;
    if (l->size == SARMAG) {
        return 0;               // empty
    }
    len = member_size(l->map, l->size, SARMAG);
    if ((len < 4) || (memcmp(l->map + SARMAG, "/ ", 2) != 0)) {
        return -1;              // no index
    }
    index = l->map + SARMAG + sizeof(struct ar_hdr);
    end = (const char *)index + len;
    n = get32(index);
    if (n > (uint32_t)len / 5) {
        return -1;
    }

    l->n_hash = n / 2 + 1;
    l->n_max = n + 1;
    l->symbols = calloc(n + 1, sizeof(*l->symbols));
    l->hash = calloc(l->n_hash, sizeof(*l->hash));
    l->picked = calloc(l->n_max, sizeof(*l->picked));
    if ((l->symbols == NULL) || (l->hash == NULL) || (l->picked == NULL)) {
        return -1;
    }
    name = (const char *)index + 4 + 4 * n;
    for (uint32_t i = 0; i < n; i++) {
        struct symbol *s = &l->symbols[i];
        struct symbol **p;
        size_t left = end - name;

        if (memchr(name, '\0', left) == NULL) {
            return -1;
        }
        s->name = name;
        s->offset = get32(index + 4 + 4 * i);
        // At the end, so the first of two with the same name is found
        for (p = &l->hash[hash_name(name) % l->n_hash]; *p != NULL; p = &(*p)->next) {
        }
        *p = s;
        name += strlen(name) + 1;
    }
    return 0;
}

// Pick the member that defines a symbol, from the first library that does
static void want(const char *name) {
    uint32_t h = hash_name(name);

    for (int i = 0; i < n_libs; i++) {
        struct lib *l = &libs[i];
        struct symbol *s = (l->n_hash != 0) ? l->hash[h % l->n_hash] : NULL;

        while ((s != NULL) && (strcmp(s->name, name) != 0)) {
            s = s->next;
        }
        if (s != NULL) {
            for (uint32_t j = 0; j < l->n_picked; j++) {
                if (l->picked[j] == s->offset) {
                    return;
                }
            }
            l->picked[l->n_picked++] = s->offset;
            return;
        }
    }
}

// Want all the undefined symbols of an ELF object
static int follow(const unsigned char *map, size_t size) {
    const Elf32_Ehdr *eh = (const Elf32_Ehdr *)map;
    const Elf32_Shdr *sh;

    if ((size < sizeof(*eh)) || (memcmp(map, ELFMAG, SELFMAG) != 0) ||
        (eh->e_ident[EI_CLASS] != ELFCLASS32) || (eh->e_ident[EI_DATA] != ELFDATA2MSB) ||
        (eh->e_shoff > size) || (eh->e_shnum > (size - eh->e_shoff) / sizeof(*sh))) {
        return -1;
    }
    sh = (const Elf32_Shdr *)(map + eh->e_shoff);
    for (int i = 0; i < eh->e_shnum; i++) {
        const Elf32_Sym *sym;
        const Elf32_Shdr *str;

        if (sh[i].sh_type != SHT_SYMTAB) {
            continue;
        }
        if (sh[i].sh_link >= eh->e_shnum) {
            return -1;
        }
        str = &sh[sh[i].sh_link];
        if ((sh[i].sh_offset > size) || (sh[i].sh_size > size - sh[i].sh_offset) ||
            (str->sh_offset > size) || (str->sh_size > size - str->sh_offset) ||
            (str->sh_size == 0) || (map[str->sh_offset + str->sh_size - 1] != '\0')) {
            return -1;
        }
        sym = (const Elf32_Sym *)(map + sh[i].sh_offset);
        for (uint32_t j = 1; j < sh[i].sh_size / sizeof(*sym); j++) {
            if ((sym[j].st_shndx == SHN_UNDEF) && (sym[j].st_name != 0) && (sym[j].st_name < str->sh_size)) {
                want((const char *)map + str->sh_offset + sym[j].st_name);
            }
        }
    }
    return 0;
}

// The same for a file: an object, or every member of a library
static int follow_file(const char *path) {
    size_t size;
    const unsigned char *map = map_file(path, &size);
    int err = 0;

    if (map == NULL) {
        return -1;
    }
    if (memcmp(map, ARMAG, SARMAG) != 0) {
        err = follow(map, size);
    }
    else {
        for (size_t at = SARMAG; (at < size) && !err; ) {
            long len = member_size(map, size, at);

            if (len < 0) {
                err = -1;
                break;
            }
            if (memcmp(map + at + sizeof(struct ar_hdr), ELFMAG, SELFMAG) == 0) {
                err = follow(map + at + sizeof(struct ar_hdr), len);
            }
            at += sizeof(struct ar_hdr) + len + (len & 1);
        }
    }
    munmap((void *)map, size);
    return err;
}

static int copy_member(FILE *out, const struct lib *l, size_t at) {
    long len = member_size(l->map, l->size, at);
    size_t total;

    if (len < 0) {
        return -1;
    }
    total = sizeof(struct ar_hdr) + len;
    if (fwrite(l->map + at, 1, total, out) != total) {
        return -1;
    }
    if (len & 1) {
        putc('\n', out);
    }
    return 0;
}

/*
 * Write the parts of each library that files need to a new one, named in outs.
 * Returns 0 if it worked: if not, use the whole libraries.
 */
int pick_libs(const char *lib_paths[], int n, const char *files[], int n_files, char *outs[]) {
    int more = 1;

    for (int i = 0; i < n; i++) {
        if (open_lib(lib_paths[i]) != 0) {
            return -1;
        }
    }
    for (int i = 0; i < n_files; i++) {
        if (follow_file(files[i]) != 0) {
            return -1;
        }
    }
    while (more) {
        more = 0;
        for (int i = 0; i < n_libs; i++) {
            struct lib *l = &libs[i];

            while (l->n_followed < l->n_picked) {
                uint32_t at = l->picked[l->n_followed++];
                long len = member_size(l->map, l->size, at);

                if ((len < 0) || (follow(l->map + at + sizeof(struct ar_hdr), len) != 0)) {
                    return -1;
                }
                more = 1;
            }
        }
    }

    for (int i = 0; i < n_libs; i++) {
        struct lib *l = &libs[i];
        FILE *out = fopen(outs[i], "w");
        size_t second;
        int err;

        if (out == NULL) {
            return -1;
        }
        fputs(ARMAG, out);
        if (l->size > SARMAG) {
            // The long names, which come after the index
            second = member_size(l->map, l->size, SARMAG);
            second = SARMAG + sizeof(struct ar_hdr) + second + (second & 1);
            if ((second + 2 < l->size) && (memcmp(l->map + second, "//", 2) == 0)) {
                copy_member(out, l, second);
            }
        }
        for (uint32_t j = 0; j < l->n_picked; j++) {
            copy_member(out, l, l->picked[j]);
        }
        err = ferror(out);
        if ((fclose(out) != 0) || err) {
            return -1;
        }
        munmap((void *)l->map, l->size);
        free(l->symbols);
        free(l->hash);
        free(l->picked);
    }
    return 0;
}
