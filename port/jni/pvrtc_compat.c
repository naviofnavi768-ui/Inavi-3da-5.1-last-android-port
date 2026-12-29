/*
 * pvrtc_compat.c - PVRTC texture compatibility for non-PowerVR GPUs
 *
 * Hooks glCompressedTexImage2D in libInavi3D.so via ELF GOT patching
 * to software-decode PVRTC 4bpp/2bpp compressed textures to RGBA.
 *
 * Built without Android NDK - uses only bionic symbols resolved at runtime.
 */

/* ---- minimal type defs ---- */
typedef unsigned char      uint8_t;
typedef unsigned short     uint16_t;
typedef unsigned int       uint32_t;
typedef int                int32_t;
typedef unsigned int       size_t;
typedef unsigned int       uintptr_t;

/* ---- extern: bionic ---- */
extern void  *malloc(size_t);
extern void   free(void *);
extern void  *memset(void *, int, size_t);
extern void  *memcpy(void *, const void *, size_t);
extern void  *fopen(const char *, const char *);
extern char  *fgets(char *, int, void *);
extern int    fclose(void *);
extern char  *strstr(const char *, const char *);
extern int    strcmp(const char *, const char *);
extern unsigned long strtoul(const char *, char **, int);
extern int    mprotect(void *, size_t, int);
extern long   getpagesize(void);
extern int    strlen(const char *);
extern void  *dlsym(void *, const char *);
extern void  *dlopen(const char *, int);
extern int    __android_log_print(int, const char *, const char *, ...);

/* ---- constants ---- */
#define RTLD_DEFAULT  ((void *)0)
#define PROT_READ     1
#define PROT_WRITE    2
#define PROT_EXEC     4
#define ANDROID_LOG_INFO  4
#define ANDROID_LOG_WARN  5
#define ANDROID_LOG_ERROR 6
#define TAG "pvrtc_compat"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO,  TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN,  TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, TAG, __VA_ARGS__)

/* GL types */
typedef unsigned int  GLenum;
typedef int           GLint;
typedef int           GLsizei;
typedef void          GLvoid;

#define GL_TEXTURE_2D    0x0DE1
#define GL_RGBA          0x1908
#define GL_UNSIGNED_BYTE 0x1401

/* PVRTC format tokens */
#define GL_COMPRESSED_RGB_PVRTC_4BPPV1_IMG   0x8C00
#define GL_COMPRESSED_RGB_PVRTC_2BPPV1_IMG   0x8C01
#define GL_COMPRESSED_RGBA_PVRTC_4BPPV1_IMG  0x8C02
#define GL_COMPRESSED_RGBA_PVRTC_2BPPV1_IMG  0x8C03

/* JNI types (minimal) */
typedef const void *JNIEnv;
typedef void       *jclass;

/* function pointer types */
typedef void (*pfn_glCompressedTexImage2D)(GLenum, GLint, GLenum,
        GLsizei, GLsizei, GLint, GLsizei, const GLvoid *);
typedef void (*pfn_glTexImage2D)(GLenum, GLint, GLint,
        GLsizei, GLsizei, GLint, GLenum, GLenum, const GLvoid *);

static pfn_glCompressedTexImage2D orig_glCompressed;
static pfn_glTexImage2D           real_glTexImage2D;
static int hook_installed = 0;

/* ================================================================
 * ELF structures for GOT hooking (32-bit ARM)
 * ================================================================ */

typedef struct {
    uint8_t  e_ident[16];
    uint16_t e_type, e_machine;
    uint32_t e_version, e_entry, e_phoff, e_shoff, e_flags;
    uint16_t e_ehsize, e_phentsize, e_phnum;
    uint16_t e_shentsize, e_shnum, e_shstrndx;
} Elf32_Ehdr;

typedef struct {
    uint32_t p_type, p_offset, p_vaddr, p_paddr;
    uint32_t p_filesz, p_memsz, p_flags, p_align;
} Elf32_Phdr;

typedef struct { int32_t d_tag; uint32_t d_val; } Elf32_Dyn;
typedef struct {
    uint32_t st_name, st_value, st_size;
    uint8_t  st_info, st_other;
    uint16_t st_shndx;
} Elf32_Sym;
typedef struct { uint32_t r_offset, r_info; } Elf32_Rel;

#define PT_DYNAMIC   2
#define DT_NULL      0
#define DT_STRTAB    5
#define DT_SYMTAB    6
#define DT_REL       17
#define DT_RELSZ     18
#define DT_JMPREL    23
#define DT_PLTRELSZ  2
#define ELF32_R_SYM(i) ((i) >> 8)

/* ================================================================
 * Find library base address from /proc/self/maps
 * ================================================================ */

static uintptr_t find_lib_base(const char *lib_name) {
    void *f = fopen("/proc/self/maps", "r");
    if (!f) return 0;
    char line[512];
    uintptr_t base = 0;
    while (fgets(line, sizeof(line), f)) {
        if (!strstr(line, lib_name)) continue;
        char *end = (char *)0;
        base = (uintptr_t)strtoul(line, &end, 16);
        break;
    }
    fclose(f);
    return base;
}

/* ================================================================
 * ELF-based GOT hooking
 * ================================================================ */

static int hook_got_elf(const char *lib_name, const char *sym_name,
                        uintptr_t new_fn, uintptr_t *out_old)
{
    uintptr_t base = find_lib_base(lib_name);
    if (!base) {
        LOGE("library %s not found in maps", lib_name);
        return -1;
    }
    LOGI("%s base=0x%x", lib_name, base);

    Elf32_Ehdr *ehdr = (Elf32_Ehdr *)base;
    if (ehdr->e_ident[0] != 0x7f || ehdr->e_ident[1] != 'E' ||
        ehdr->e_ident[2] != 'L'  || ehdr->e_ident[3] != 'F') {
        LOGE("bad ELF magic at %p", (void *)base);
        return -2;
    }

    Elf32_Phdr *phdr = (Elf32_Phdr *)(base + ehdr->e_phoff);
    Elf32_Dyn *dyn = (Elf32_Dyn *)0;
    int i;
    for (i = 0; i < ehdr->e_phnum; i++) {
        if (phdr[i].p_type == PT_DYNAMIC) {
            dyn = (Elf32_Dyn *)(base + phdr[i].p_vaddr);
            break;
        }
    }
    if (!dyn) { LOGE("no PT_DYNAMIC"); return -3; }

    uintptr_t strtab = 0, symtab = 0, jmprel = 0, rel_addr = 0;
    uint32_t pltrelsz = 0, relsz = 0;
    Elf32_Dyn *d;
    for (d = dyn; d->d_tag != DT_NULL; d++) {
        switch (d->d_tag) {
        case DT_STRTAB:   strtab   = d->d_val; break;
        case DT_SYMTAB:   symtab   = d->d_val; break;
        case DT_JMPREL:   jmprel   = d->d_val; break;
        case DT_PLTRELSZ: pltrelsz = d->d_val; break;
        case DT_REL:      rel_addr = d->d_val; break;
        case DT_RELSZ:    relsz    = d->d_val; break;
        }
    }
    if (!strtab || !symtab) { LOGE("no strtab/symtab"); return -4; }

    /* on Android bionic, DT values are already absolute after relocation */
    /* but for libraries with vaddr starting at 0, they might be offsets */
    if (strtab < base) { strtab += base; symtab += base; }
    if (jmprel && jmprel < base)     jmprel   += base;
    if (rel_addr && rel_addr < base) rel_addr += base;

    LOGI("strtab=%x symtab=%x jmprel=%x(%u) rel=%x(%u)",
         strtab, symtab, jmprel, pltrelsz, rel_addr, relsz);

    long page = getpagesize();
    int count = 0;

    /* search JMPREL (PLT relocations) */
    if (jmprel && pltrelsz) {
        int nrel = pltrelsz / sizeof(Elf32_Rel);
        Elf32_Rel *rels = (Elf32_Rel *)jmprel;
        for (i = 0; i < nrel; i++) {
            uint32_t si = ELF32_R_SYM(rels[i].r_info);
            if (si == 0) continue;
            Elf32_Sym *sym = &((Elf32_Sym *)symtab)[si];
            const char *name = (const char *)(strtab + sym->st_name);
            if (strcmp(name, sym_name) != 0) continue;

            uintptr_t ga = rels[i].r_offset;
            if (ga < base) ga += base;
            uintptr_t pg = ga & ~(uintptr_t)(page - 1);
            mprotect((void *)pg, (uintptr_t)page * 2, PROT_READ | PROT_WRITE);
            uintptr_t *slot = (uintptr_t *)ga;
            LOGI("JMPREL: %s GOT@%p old=%p", sym_name, (void *)ga, (void *)*slot);
            if (out_old && count == 0) *out_old = *slot;
            *slot = new_fn;
            count++;
        }
    }

    /* search REL (regular relocations) */
    if (rel_addr && relsz) {
        int nrel = relsz / sizeof(Elf32_Rel);
        Elf32_Rel *rels = (Elf32_Rel *)rel_addr;
        for (i = 0; i < nrel; i++) {
            uint32_t si = ELF32_R_SYM(rels[i].r_info);
            if (si == 0) continue;
            Elf32_Sym *sym = &((Elf32_Sym *)symtab)[si];
            const char *name = (const char *)(strtab + sym->st_name);
            if (strcmp(name, sym_name) != 0) continue;

            uintptr_t ga = rels[i].r_offset;
            if (ga < base) ga += base;
            uintptr_t pg = ga & ~(uintptr_t)(page - 1);
            mprotect((void *)pg, (uintptr_t)page * 2, PROT_READ | PROT_WRITE);
            uintptr_t *slot = (uintptr_t *)ga;
            LOGI("REL: %s GOT@%p old=%p", sym_name, (void *)ga, (void *)*slot);
            if (out_old && count == 0) *out_old = *slot;
            *slot = new_fn;
            count++;
        }
    }

    return count;
}

/* ================================================================
 * Fallback: scan writable segments for known address
 * ================================================================ */

static int hook_got_scan(const char *lib_name,
                         uintptr_t old_fn, uintptr_t new_fn)
{
    if (!old_fn) return 0;
    void *maps = fopen("/proc/self/maps", "r");
    if (!maps) return 0;

    long page = getpagesize();
    int count = 0;
    char line[512];

    while (fgets(line, sizeof(line), maps)) {
        if (!strstr(line, lib_name)) continue;
        if (!strstr(line, "rw")) continue;

        char *end1 = (char *)0;
        uintptr_t start = (uintptr_t)strtoul(line, &end1, 16);
        uintptr_t end = 0;
        if (end1 && *end1 == '-')
            end = (uintptr_t)strtoul(end1 + 1, (char **)0, 16);
        if (!start || end <= start) continue;

        uintptr_t pg = start & ~(uintptr_t)(page - 1);
        mprotect((void *)pg, end - pg + page, PROT_READ | PROT_WRITE);

        uintptr_t *p;
        for (p = (uintptr_t *)start; (uintptr_t)(p + 1) <= end; p++) {
            if (*p == old_fn) {
                *p = new_fn;
                count++;
                LOGI("scan: patched %p at %p", (void *)old_fn, (void *)p);
            }
        }
    }
    fclose(maps);
    return count;
}

/* ================================================================
 * PVRTC decoder
 * ================================================================ */

typedef struct { int r, g, b, a; } Color4;

static Color4 unpack_color_a(uint32_t w) {
    Color4 c;
    if (w & 1) {
        c.r = (w >> 1) & 0x1F;  c.g = (w >> 6) & 0x1F;
        c.b = (w >> 11) & 0x0F; c.a = 255;
        c.r = (c.r << 3) | (c.r >> 2);
        c.g = (c.g << 3) | (c.g >> 2);
        c.b = (c.b << 4) | c.b;
    } else {
        c.a = (w >> 1)  & 0x07; c.r = (w >> 4) & 0x0F;
        c.g = (w >> 8)  & 0x0F; c.b = (w >> 12) & 0x07;
        c.a = (c.a << 5) | (c.a << 2) | (c.a >> 1);
        c.r = (c.r << 4) | c.r;
        c.g = (c.g << 4) | c.g;
        c.b = (c.b << 5) | (c.b << 2) | (c.b >> 1);
    }
    return c;
}

static Color4 unpack_color_b(uint32_t w) {
    Color4 c;
    if (w & (1u << 15)) {
        c.r = (w >> 16) & 0x1F; c.g = (w >> 21) & 0x1F;
        c.b = (w >> 26) & 0x1F; c.a = 255;
        c.r = (c.r << 3) | (c.r >> 2);
        c.g = (c.g << 3) | (c.g >> 2);
        c.b = (c.b << 3) | (c.b >> 2);
    } else {
        c.a = (w >> 16) & 0x07; c.r = (w >> 19) & 0x0F;
        c.g = (w >> 23) & 0x0F; c.b = (w >> 27) & 0x0F;
        c.a = (c.a << 5) | (c.a << 2) | (c.a >> 1);
        c.r = (c.r << 4) | c.r;
        c.g = (c.g << 4) | c.g;
        c.b = (c.b << 4) | c.b;
    }
    return c;
}

static uint32_t morton_index(uint32_t x, uint32_t y) {
    uint32_t r = 0, bit;
    for (bit = 0; bit < 16; bit++) {
        r |= ((x >> bit) & 1u) << (bit * 2);
        r |= ((y >> bit) & 1u) << (bit * 2 + 1);
    }
    return r;
}

static int clamp255(int v) { return v < 0 ? 0 : (v > 255 ? 255 : v); }

static Color4 bilerp(Color4 c00, Color4 c10, Color4 c01, Color4 c11,
                      int fx, int fy) {
    Color4 c;
    int ifx = 256 - fx, ify = 256 - fy;
    c.r = (c00.r*ifx*ify + c10.r*fx*ify + c01.r*ifx*fy + c11.r*fx*fy + 32768) >> 16;
    c.g = (c00.g*ifx*ify + c10.g*fx*ify + c01.g*ifx*fy + c11.g*fx*fy + 32768) >> 16;
    c.b = (c00.b*ifx*ify + c10.b*fx*ify + c01.b*ifx*fy + c11.b*fx*fy + 32768) >> 16;
    c.a = (c00.a*ifx*ify + c10.a*fx*ify + c01.a*ifx*fy + c11.a*fx*fy + 32768) >> 16;
    return c;
}

static void decode_pvrtc_4bpp(const uint8_t *data, int w, int h, uint8_t *out) {
    int bw = w >> 2, bh = h >> 2;
    int nb = bw * bh;
    const uint32_t *words = (const uint32_t *)data;

    Color4 *bA = (Color4 *)malloc(nb * sizeof(Color4));
    Color4 *bB = (Color4 *)malloc(nb * sizeof(Color4));
    if (!bA || !bB) { if (bA) free(bA); if (bB) free(bB); memset(out, 128, w*h*4); return; }

    int bx, by;
    for (by = 0; by < bh; by++) {
        for (bx = 0; bx < bw; bx++) {
            uint32_t mi = morton_index(bx, by);
            if (mi >= (uint32_t)nb) mi = (by * bw + bx) % nb;
            uint32_t cw = words[mi * 2 + 1];
            bA[by * bw + bx] = unpack_color_a(cw);
            bB[by * bw + bx] = unpack_color_b(cw);
        }
    }

    int px, py;
    for (py = 0; py < h; py++) {
        for (px = 0; px < w; px++) {
            int fbx = ((px << 8) - (2 << 8) + 128) >> 2;
            int fby = ((py << 8) - (2 << 8) + 128) >> 2;
            int bx0 = fbx >> 8, by0 = fby >> 8;
            int fx = fbx & 0xFF, fy = fby & 0xFF;

            bx0 = ((bx0 % bw) + bw) % bw;
            by0 = ((by0 % bh) + bh) % bh;
            int bx1 = (bx0 + 1) % bw, by1 = (by0 + 1) % bh;

            Color4 ca = bilerp(bA[by0*bw+bx0], bA[by0*bw+bx1],
                               bA[by1*bw+bx0], bA[by1*bw+bx1], fx, fy);
            Color4 cb = bilerp(bB[by0*bw+bx0], bB[by0*bw+bx1],
                               bB[by1*bw+bx0], bB[by1*bw+bx1], fx, fy);

            int blk_x = px >> 2, blk_y = py >> 2;
            uint32_t mi2 = morton_index(blk_x, blk_y);
            if (mi2 >= (uint32_t)nb) mi2 = (blk_y * bw + blk_x) % nb;
            uint32_t mw = words[mi2 * 2];
            uint32_t mc = words[mi2 * 2 + 1];
            int punch = (mc >> 31) & 1;
            int lx = px & 3, ly = py & 3;
            int mod = (mw >> ((ly * 4 + lx) * 2)) & 3;

            int r, g, b, a;
            if (!punch) {
                switch (mod) {
                case 0: r=ca.r; g=ca.g; b=ca.b; a=ca.a; break;
                case 1: r=(5*ca.r+3*cb.r+4)>>3; g=(5*ca.g+3*cb.g+4)>>3;
                        b=(5*ca.b+3*cb.b+4)>>3; a=(5*ca.a+3*cb.a+4)>>3; break;
                case 2: r=(3*ca.r+5*cb.r+4)>>3; g=(3*ca.g+5*cb.g+4)>>3;
                        b=(3*ca.b+5*cb.b+4)>>3; a=(3*ca.a+5*cb.a+4)>>3; break;
                default: r=cb.r; g=cb.g; b=cb.b; a=cb.a; break;
                }
            } else {
                switch (mod) {
                case 0: r=ca.r; g=ca.g; b=ca.b; a=ca.a; break;
                case 1: r=(ca.r+cb.r+1)>>1; g=(ca.g+cb.g+1)>>1;
                        b=(ca.b+cb.b+1)>>1; a=(ca.a+cb.a+1)>>1; break;
                case 2: r=g=b=a=0; break;
                default: r=cb.r; g=cb.g; b=cb.b; a=cb.a; break;
                }
            }

            int idx = py * w + px;
            out[idx*4+0] = clamp255(r);
            out[idx*4+1] = clamp255(g);
            out[idx*4+2] = clamp255(b);
            out[idx*4+3] = clamp255(a);
        }
    }
    free(bA); free(bB);
}

/* ================================================================
 * hooked glCompressedTexImage2D
 * ================================================================ */

static int decode_count = 0;

static void hooked_glCompressedTexImage2D(
    GLenum target, GLint level, GLenum fmt,
    GLsizei width, GLsizei height, GLint border,
    GLsizei imageSize, const GLvoid *data)
{
    if (fmt < GL_COMPRESSED_RGB_PVRTC_4BPPV1_IMG ||
        fmt > GL_COMPRESSED_RGBA_PVRTC_2BPPV1_IMG) {
        if (orig_glCompressed)
            orig_glCompressed(target, level, fmt, width, height,
                              border, imageSize, data);
        return;
    }

    if (width <= 0 || height <= 0 || !data) {
        LOGW("PVRTC: bad params w=%d h=%d data=%p", width, height, data);
        return;
    }
    if (width < 8)  width = 8;
    if (height < 8) height = 8;

    decode_count++;
    LOGI("PVRTC #%d: fmt=0x%x %dx%d lv=%d sz=%d", decode_count, fmt, width, height, level, imageSize);

    uint8_t *rgba = (uint8_t *)malloc(width * height * 4);
    if (!rgba) { LOGE("OOM %dx%d", width, height); return; }
    memset(rgba, 0, width * height * 4);

    decode_pvrtc_4bpp((const uint8_t *)data, width, height, rgba);

    LOGI("  px[0] RGBA=%d,%d,%d,%d", rgba[0], rgba[1], rgba[2], rgba[3]);

    if (real_glTexImage2D)
        real_glTexImage2D(target, level, GL_RGBA, width, height,
                          border, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    free(rgba);
}

/* ================================================================
 * JNI entry point
 * ================================================================ */

__attribute__((visibility("default")))
void Java_com_thinkware_sundo_inavi3d_port_Compat_initPvrtcCompat(
    JNIEnv *env, jclass cls)
{
    LOGI("=== PVRTC compat init ===");

    void *gles = dlopen("libGLESv1_CM.so", 1);
    if (!gles) { LOGE("dlopen libGLESv1_CM.so failed"); return; }

    pfn_glCompressedTexImage2D sym_c =
        (pfn_glCompressedTexImage2D)dlsym(gles, "glCompressedTexImage2D");
    real_glTexImage2D =
        (pfn_glTexImage2D)dlsym(gles, "glTexImage2D");

    if (!sym_c || !real_glTexImage2D) {
        LOGE("GL syms: compressed=%p tex2d=%p", (void *)sym_c, (void *)real_glTexImage2D);
        return;
    }
    orig_glCompressed = sym_c;
    LOGI("dlsym compressed=%p tex2d=%p", (void *)sym_c, (void *)real_glTexImage2D);

    /* Method 1: ELF GOT hook */
    uintptr_t got_old = 0;
    int n = hook_got_elf("libInavi3D.so", "glCompressedTexImage2D",
                         (uintptr_t)hooked_glCompressedTexImage2D, &got_old);
    if (n > 0) {
        LOGI("ELF hook OK: %d entries, GOT old=%p", n, (void *)got_old);
        if (got_old && got_old != (uintptr_t)sym_c) {
            LOGI("using GOT value for passthrough");
            orig_glCompressed = (pfn_glCompressedTexImage2D)got_old;
        }
        hook_installed = 1;
    } else {
        LOGW("ELF hook=%d, trying scan...", n);
        int ns = hook_got_scan("libInavi3D.so", (uintptr_t)sym_c,
                               (uintptr_t)hooked_glCompressedTexImage2D);
        if (ns > 0) { LOGI("scan hook OK: %d", ns); hook_installed = 1; }
        else LOGE("BOTH hooks failed");
    }

    LOGI("=== PVRTC init %s ===", hook_installed ? "OK" : "FAILED");
}
