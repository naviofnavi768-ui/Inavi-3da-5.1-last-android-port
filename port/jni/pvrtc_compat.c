/*
 * pvrtc_compat.c - PVRTC texture compatibility for non-PowerVR GPUs
 *
 * Hooks glCompressedTexImage2D in libInavi3D.so to software-decode
 * PVRTC 4bpp/2bpp compressed textures to RGBA on GPUs that lack
 * hardware PVRTC support (Mali, Adreno, etc).
 *
 * Built without Android NDK - uses only bionic symbols resolved at runtime.
 */

/* ---- minimal type defs (no stdint.h) ---- */
typedef unsigned char      uint8_t;
typedef unsigned short     uint16_t;
typedef unsigned int       uint32_t;
typedef int                int32_t;
typedef unsigned int       size_t;
typedef unsigned int       uintptr_t;

/* ---- extern: bionic libc ---- */
extern void  *malloc(size_t);
extern void   free(void *);
extern void  *memset(void *, int, size_t);
extern void  *memcpy(void *, const void *, size_t);
extern void  *fopen(const char *, const char *);
extern char  *fgets(char *, int, void *);
extern int    fclose(void *);
extern char  *strstr(const char *, const char *);
extern unsigned long strtoul(const char *, char **, int);
extern int    mprotect(void *, size_t, int);
extern long   getpagesize(void);
extern int    strlen(const char *);

/* ---- extern: bionic libdl ---- */
extern void  *dlsym(void *, const char *);
extern void  *dlopen(const char *, int);

/* ---- extern: liblog ---- */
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

/* PVRTC format tokens (IMG_texture_compression_pvrtc) */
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

/* ================================================================
 * PVRTC 4bpp decoder
 *
 * Based on the PowerVR SDK's public reference implementation.
 * PVRTC stores per-block colors A and B, bilinearly upscaled to
 * full resolution, then blended per-pixel using 2-bit modulation.
 * Blocks are in Morton (Z-curve / twiddled) order.
 * ================================================================ */

typedef struct { int r, g, b, a; } Color4;

/* --- color unpacking --- */

static Color4 unpack_color_a(uint32_t word) {
    Color4 c;
    if (word & 1) {                       /* opaque: 554 */
        c.r = (word >> 1)  & 0x1F;
        c.g = (word >> 6)  & 0x1F;
        c.b = (word >> 11) & 0x0F;
        c.a = 255;
        c.r = (c.r << 3) | (c.r >> 2);
        c.g = (c.g << 3) | (c.g >> 2);
        c.b = (c.b << 4) | c.b;
    } else {                              /* translucent: 3443 */
        c.a = (word >> 1)  & 0x07;
        c.r = (word >> 4)  & 0x0F;
        c.g = (word >> 8)  & 0x0F;
        c.b = (word >> 12) & 0x07;
        c.a = (c.a << 5) | (c.a << 2) | (c.a >> 1);
        c.r = (c.r << 4) | c.r;
        c.g = (c.g << 4) | c.g;
        c.b = (c.b << 5) | (c.b << 2) | (c.b >> 1);
    }
    return c;
}

static Color4 unpack_color_b(uint32_t word) {
    Color4 c;
    if (word & (1u << 15)) {              /* opaque: 555 */
        c.r = (word >> 16) & 0x1F;
        c.g = (word >> 21) & 0x1F;
        c.b = (word >> 26) & 0x1F;
        c.a = 255;
        c.r = (c.r << 3) | (c.r >> 2);
        c.g = (c.g << 3) | (c.g >> 2);
        c.b = (c.b << 3) | (c.b >> 2);
    } else {                              /* translucent: 3444 */
        c.a = (word >> 16) & 0x07;
        c.r = (word >> 19) & 0x0F;
        c.g = (word >> 23) & 0x0F;
        c.b = (word >> 27) & 0x0F;
        c.a = (c.a << 5) | (c.a << 2) | (c.a >> 1);
        c.r = (c.r << 4) | c.r;
        c.g = (c.g << 4) | c.g;
        c.b = (c.b << 4) | c.b;
    }
    return c;
}

/* --- Morton / Z-order --- */

static uint32_t morton_index(uint32_t x, uint32_t y) {
    /* interleave bits: x in even positions, y in odd */
    uint32_t r = 0, bit;
    for (bit = 0; bit < 16; bit++) {
        r |= ((x >> bit) & 1u) << (bit * 2);
        r |= ((y >> bit) & 1u) << (bit * 2 + 1);
    }
    return r;
}

/* clamp helper */
static int clamp255(int v) {
    return v < 0 ? 0 : (v > 255 ? 255 : v);
}

/* --- main 4bpp decoder --- */

static void decode_pvrtc_4bpp(const uint8_t *data, int w, int h,
                              uint8_t *out_rgba)
{
    int bw = w / 4;   /* blocks wide */
    int bh = h / 4;   /* blocks tall */
    int num_blocks = bw * bh;

    /* read block colors A and B */
    const uint32_t *words = (const uint32_t *)data;

    /* allocate upscaled color planes */
    Color4 *planeA = (Color4 *)malloc(w * h * sizeof(Color4));
    Color4 *planeB = (Color4 *)malloc(w * h * sizeof(Color4));
    if (!planeA || !planeB) {
        if (planeA) free(planeA);
        if (planeB) free(planeB);
        memset(out_rgba, 128, w * h * 4);
        return;
    }

    /* per-block colors (decoded) */
    Color4 *blockA = (Color4 *)malloc(num_blocks * sizeof(Color4));
    Color4 *blockB = (Color4 *)malloc(num_blocks * sizeof(Color4));
    if (!blockA || !blockB) {
        free(planeA); free(planeB);
        if (blockA) free(blockA);
        if (blockB) free(blockB);
        memset(out_rgba, 128, w * h * 4);
        return;
    }

    int bx, by;
    for (by = 0; by < bh; by++) {
        for (bx = 0; bx < bw; bx++) {
            uint32_t mi = morton_index(bx, by);
            if (mi >= (uint32_t)num_blocks) mi = 0;
            uint32_t color_word = words[mi * 2 + 1]; /* second uint32 */
            blockA[by * bw + bx] = unpack_color_a(color_word);
            blockB[by * bw + bx] = unpack_color_b(color_word);
        }
    }

    /* bilinear upscale: block centers are at (bx*4+2, by*4+2) in pixel space.
     * For each pixel, interpolate from 4 surrounding block centers (wrapping). */
    int px, py;
    for (py = 0; py < h; py++) {
        for (px = 0; px < w; px++) {
            /* fractional block coordinate (256 = 1 block) */
            int fbx = ((px * 256) - 2 * 256 + 128) / 4;
            int fby = ((py * 256) - 2 * 256 + 128) / 4;

            /* integer block indices */
            int bx0 = fbx >> 8;
            int by0 = fby >> 8;
            int bx1 = bx0 + 1;
            int by1 = by0 + 1;

            /* fractional weights (0..255) */
            int fx = fbx & 0xFF;
            int fy = fby & 0xFF;

            /* wrap */
            bx0 = ((bx0 % bw) + bw) % bw;
            by0 = ((by0 % bh) + bh) % bh;
            bx1 = bx1 % bw;
            by1 = by1 % bh;

            /* bilinear interpolation for plane A */
            Color4 a00 = blockA[by0 * bw + bx0];
            Color4 a10 = blockA[by0 * bw + bx1];
            Color4 a01 = blockA[by1 * bw + bx0];
            Color4 a11 = blockA[by1 * bw + bx1];

            Color4 ca;
            ca.r = (a00.r * (256 - fx) * (256 - fy) +
                    a10.r * fx * (256 - fy) +
                    a01.r * (256 - fx) * fy +
                    a11.r * fx * fy + 32768) >> 16;
            ca.g = (a00.g * (256 - fx) * (256 - fy) +
                    a10.g * fx * (256 - fy) +
                    a01.g * (256 - fx) * fy +
                    a11.g * fx * fy + 32768) >> 16;
            ca.b = (a00.b * (256 - fx) * (256 - fy) +
                    a10.b * fx * (256 - fy) +
                    a01.b * (256 - fx) * fy +
                    a11.b * fx * fy + 32768) >> 16;
            ca.a = (a00.a * (256 - fx) * (256 - fy) +
                    a10.a * fx * (256 - fy) +
                    a01.a * (256 - fx) * fy +
                    a11.a * fx * fy + 32768) >> 16;

            planeA[py * w + px] = ca;

            /* bilinear interpolation for plane B */
            Color4 b00 = blockB[by0 * bw + bx0];
            Color4 b10 = blockB[by0 * bw + bx1];
            Color4 b01 = blockB[by1 * bw + bx0];
            Color4 b11 = blockB[by1 * bw + bx1];

            Color4 cb;
            cb.r = (b00.r * (256 - fx) * (256 - fy) +
                    b10.r * fx * (256 - fy) +
                    b01.r * (256 - fx) * fy +
                    b11.r * fx * fy + 32768) >> 16;
            cb.g = (b00.g * (256 - fx) * (256 - fy) +
                    b10.g * fx * (256 - fy) +
                    b01.g * (256 - fx) * fy +
                    b11.g * fx * fy + 32768) >> 16;
            cb.b = (b00.b * (256 - fx) * (256 - fy) +
                    b10.b * fx * (256 - fy) +
                    b01.b * (256 - fx) * fy +
                    b11.b * fx * fy + 32768) >> 16;
            cb.a = (b00.a * (256 - fx) * (256 - fy) +
                    b10.a * fx * (256 - fy) +
                    b01.a * (256 - fx) * fy +
                    b11.a * fx * fy + 32768) >> 16;

            planeB[py * w + px] = cb;
        }
    }

    free(blockA);
    free(blockB);

    /* apply modulation */
    for (by = 0; by < bh; by++) {
        for (bx = 0; bx < bw; bx++) {
            uint32_t mi = morton_index(bx, by);
            if (mi >= (uint32_t)num_blocks) mi = 0;
            uint32_t mod_word  = words[mi * 2];
            uint32_t col_word  = words[mi * 2 + 1];
            int punch = (col_word >> 31) & 1;

            int y, x;
            for (y = 0; y < 4; y++) {
                for (x = 0; x < 4; x++) {
                    int px2 = bx * 4 + x;
                    int py2 = by * 4 + y;
                    int idx = py2 * w + px2;
                    int bit_pos = (y * 4 + x) * 2;
                    int mod = (mod_word >> bit_pos) & 3;

                    Color4 ca = planeA[idx];
                    Color4 cb = planeB[idx];
                    int r, g, b, a;

                    if (!punch) {
                        /* smooth modulation: 0=A, 1=5/8A+3/8B, 2=3/8A+5/8B, 3=B */
                        switch (mod) {
                        case 0:
                            r = ca.r; g = ca.g; b = ca.b; a = ca.a;
                            break;
                        case 1:
                            r = (5 * ca.r + 3 * cb.r + 4) >> 3;
                            g = (5 * ca.g + 3 * cb.g + 4) >> 3;
                            b = (5 * ca.b + 3 * cb.b + 4) >> 3;
                            a = (5 * ca.a + 3 * cb.a + 4) >> 3;
                            break;
                        case 2:
                            r = (3 * ca.r + 5 * cb.r + 4) >> 3;
                            g = (3 * ca.g + 5 * cb.g + 4) >> 3;
                            b = (3 * ca.b + 5 * cb.b + 4) >> 3;
                            a = (3 * ca.a + 5 * cb.a + 4) >> 3;
                            break;
                        default: /* 3 */
                            r = cb.r; g = cb.g; b = cb.b; a = cb.a;
                            break;
                        }
                    } else {
                        /* punch-through: 0=A, 1=(A+B)/2, 2=transparent, 3=B */
                        switch (mod) {
                        case 0:
                            r = ca.r; g = ca.g; b = ca.b; a = ca.a;
                            break;
                        case 1:
                            r = (ca.r + cb.r + 1) >> 1;
                            g = (ca.g + cb.g + 1) >> 1;
                            b = (ca.b + cb.b + 1) >> 1;
                            a = (ca.a + cb.a + 1) >> 1;
                            break;
                        case 2:
                            r = g = b = a = 0;
                            break;
                        default: /* 3 */
                            r = cb.r; g = cb.g; b = cb.b; a = cb.a;
                            break;
                        }
                    }

                    out_rgba[idx * 4 + 0] = clamp255(r);
                    out_rgba[idx * 4 + 1] = clamp255(g);
                    out_rgba[idx * 4 + 2] = clamp255(b);
                    out_rgba[idx * 4 + 3] = clamp255(a);
                }
            }
        }
    }

    free(planeA);
    free(planeB);
}

/* ================================================================
 * PVRTC 2bpp decoder (simplified)
 * Each block is 8x4 pixels, 64 bits per block
 * ================================================================ */

static void decode_pvrtc_2bpp(const uint8_t *data, int w, int h,
                              uint8_t *out_rgba)
{
    int bw = w / 8;
    int bh = h / 4;
    int num_blocks = bw * bh;

    const uint32_t *words = (const uint32_t *)data;

    Color4 *planeA = (Color4 *)malloc(w * h * sizeof(Color4));
    Color4 *planeB = (Color4 *)malloc(w * h * sizeof(Color4));
    Color4 *blockA = (Color4 *)malloc(num_blocks * sizeof(Color4));
    Color4 *blockB = (Color4 *)malloc(num_blocks * sizeof(Color4));

    if (!planeA || !planeB || !blockA || !blockB) {
        if (planeA) free(planeA); if (planeB) free(planeB);
        if (blockA) free(blockA); if (blockB) free(blockB);
        memset(out_rgba, 128, w * h * 4);
        return;
    }

    int bx, by;
    for (by = 0; by < bh; by++) {
        for (bx = 0; bx < bw; bx++) {
            uint32_t mi = morton_index(bx, by);
            if (mi >= (uint32_t)num_blocks) mi = 0;
            uint32_t color_word = words[mi * 2 + 1];
            blockA[by * bw + bx] = unpack_color_a(color_word);
            blockB[by * bw + bx] = unpack_color_b(color_word);
        }
    }

    /* bilinear upscale (block centers at bx*8+4, by*4+2) */
    int px, py;
    for (py = 0; py < h; py++) {
        for (px = 0; px < w; px++) {
            int fbx = ((px * 256) - 4 * 256 + 128) / 8;
            int fby = ((py * 256) - 2 * 256 + 128) / 4;

            int bx0 = fbx >> 8;
            int by0 = fby >> 8;
            int fx = fbx & 0xFF;
            int fy = fby & 0xFF;

            bx0 = ((bx0 % bw) + bw) % bw;
            by0 = ((by0 % bh) + bh) % bh;
            int bx1 = (bx0 + 1) % bw;
            int by1 = (by0 + 1) % bh;

            /* plane A */
            Color4 a00 = blockA[by0 * bw + bx0];
            Color4 a10 = blockA[by0 * bw + bx1];
            Color4 a01 = blockA[by1 * bw + bx0];
            Color4 a11 = blockA[by1 * bw + bx1];
            Color4 ca;
            ca.r = (a00.r*(256-fx)*(256-fy) + a10.r*fx*(256-fy) + a01.r*(256-fx)*fy + a11.r*fx*fy + 32768) >> 16;
            ca.g = (a00.g*(256-fx)*(256-fy) + a10.g*fx*(256-fy) + a01.g*(256-fx)*fy + a11.g*fx*fy + 32768) >> 16;
            ca.b = (a00.b*(256-fx)*(256-fy) + a10.b*fx*(256-fy) + a01.b*(256-fx)*fy + a11.b*fx*fy + 32768) >> 16;
            ca.a = (a00.a*(256-fx)*(256-fy) + a10.a*fx*(256-fy) + a01.a*(256-fx)*fy + a11.a*fx*fy + 32768) >> 16;
            planeA[py * w + px] = ca;

            /* plane B */
            Color4 b00 = blockB[by0 * bw + bx0];
            Color4 b10 = blockB[by0 * bw + bx1];
            Color4 b01 = blockB[by1 * bw + bx0];
            Color4 b11 = blockB[by1 * bw + bx1];
            Color4 cb;
            cb.r = (b00.r*(256-fx)*(256-fy) + b10.r*fx*(256-fy) + b01.r*(256-fx)*fy + b11.r*fx*fy + 32768) >> 16;
            cb.g = (b00.g*(256-fx)*(256-fy) + b10.g*fx*(256-fy) + b01.g*(256-fx)*fy + b11.g*fx*fy + 32768) >> 16;
            cb.b = (b00.b*(256-fx)*(256-fy) + b10.b*fx*(256-fy) + b01.b*(256-fx)*fy + b11.b*fx*fy + 32768) >> 16;
            cb.a = (b00.a*(256-fx)*(256-fy) + b10.a*fx*(256-fy) + b01.a*(256-fx)*fy + b11.a*fx*fy + 32768) >> 16;
            planeB[py * w + px] = cb;
        }
    }
    free(blockA);
    free(blockB);

    /* 2bpp: 1 bit per pixel modulation (mod=0 or mod=3 only) */
    for (by = 0; by < bh; by++) {
        for (bx = 0; bx < bw; bx++) {
            uint32_t mi = morton_index(bx, by);
            if (mi >= (uint32_t)num_blocks) mi = 0;
            uint32_t mod_word = words[mi * 2];

            int y, x;
            for (y = 0; y < 4; y++) {
                for (x = 0; x < 8; x++) {
                    int px2 = bx * 8 + x;
                    int py2 = by * 4 + y;
                    int idx = py2 * w + px2;
                    int bit_pos = y * 8 + x;
                    int mod = (mod_word >> bit_pos) & 1;

                    Color4 ca = planeA[idx];
                    Color4 cb = planeB[idx];

                    if (mod == 0) {
                        out_rgba[idx*4+0] = clamp255(ca.r);
                        out_rgba[idx*4+1] = clamp255(ca.g);
                        out_rgba[idx*4+2] = clamp255(ca.b);
                        out_rgba[idx*4+3] = clamp255(ca.a);
                    } else {
                        out_rgba[idx*4+0] = clamp255(cb.r);
                        out_rgba[idx*4+1] = clamp255(cb.g);
                        out_rgba[idx*4+2] = clamp255(cb.b);
                        out_rgba[idx*4+3] = clamp255(cb.a);
                    }
                }
            }
        }
    }
    free(planeA);
    free(planeB);
}

/* ================================================================
 * GOT hooking - scan writable segments of libInavi3D.so
 * ================================================================ */

static int hook_got(const char *lib_name,
                    uintptr_t old_fn, uintptr_t new_fn)
{
    void *maps = fopen("/proc/self/maps", "r");
    if (!maps) return -1;

    long page = getpagesize();
    int count = 0;
    char line[512];

    while (fgets(line, sizeof(line), maps)) {
        if (!strstr(line, lib_name)) continue;
        /* only scan writable segments (rw-p or rwxp) */
        if (!strstr(line, "rw")) continue;

        char *end1 = (char *)0;
        char *end2 = (char *)0;
        uintptr_t start = (uintptr_t)strtoul(line, &end1, 16);
        uintptr_t end   = 0;
        if (end1 && *end1 == '-')
            end = (uintptr_t)strtoul(end1 + 1, &end2, 16);

        if (start == 0 || end <= start) continue;

        /* make writable just in case */
        uintptr_t page_start = start & ~(uintptr_t)(page - 1);
        uintptr_t page_end   = (end + page - 1) & ~(uintptr_t)(page - 1);
        mprotect((void *)page_start, page_end - page_start,
                 PROT_READ | PROT_WRITE);

        /* scan for the old function pointer */
        uintptr_t *p;
        for (p = (uintptr_t *)start;
             (uintptr_t)(p + 1) <= end;
             p++) {
            if (*p == old_fn) {
                *p = new_fn;
                count++;
            }
        }
    }

    fclose(maps);
    return count;
}

/* ================================================================
 * hooked glCompressedTexImage2D
 * ================================================================ */

static void hooked_glCompressedTexImage2D(
    GLenum target, GLint level, GLenum fmt,
    GLsizei width, GLsizei height, GLint border,
    GLsizei imageSize, const GLvoid *data)
{
    /* only intercept PVRTC formats */
    if (fmt < GL_COMPRESSED_RGB_PVRTC_4BPPV1_IMG ||
        fmt > GL_COMPRESSED_RGBA_PVRTC_2BPPV1_IMG) {
        if (orig_glCompressed)
            orig_glCompressed(target, level, fmt, width, height,
                              border, imageSize, data);
        return;
    }

    if (width <= 0 || height <= 0 || !data) return;

    /* minimum size enforcement */
    if (width < 8)  width = 8;
    if (height < 8) height = 8;

    int is_2bpp = (fmt == GL_COMPRESSED_RGB_PVRTC_2BPPV1_IMG ||
                   fmt == GL_COMPRESSED_RGBA_PVRTC_2BPPV1_IMG);

    uint8_t *rgba = (uint8_t *)malloc(width * height * 4);
    if (!rgba) {
        LOGE("malloc failed for %dx%d texture", width, height);
        return;
    }
    memset(rgba, 0, width * height * 4);

    if (is_2bpp) {
        decode_pvrtc_2bpp((const uint8_t *)data, width, height, rgba);
        LOGI("decoded PVRTC 2bpp %dx%d (fmt=0x%x)", width, height, fmt);
    } else {
        decode_pvrtc_4bpp((const uint8_t *)data, width, height, rgba);
        LOGI("decoded PVRTC 4bpp %dx%d (fmt=0x%x)", width, height, fmt);
    }

    /* upload as uncompressed RGBA */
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
    LOGI("initializing PVRTC compat layer...");

    /* resolve real GL functions */
    void *gles = dlopen("libGLESv1_CM.so", 1 /* RTLD_LAZY */);
    if (!gles) {
        LOGE("failed to open libGLESv1_CM.so");
        return;
    }

    orig_glCompressed = (pfn_glCompressedTexImage2D)
        dlsym(gles, "glCompressedTexImage2D");
    real_glTexImage2D = (pfn_glTexImage2D)
        dlsym(gles, "glTexImage2D");

    if (!orig_glCompressed || !real_glTexImage2D) {
        LOGE("failed to resolve GL functions (compressed=%p tex2d=%p)",
             (void *)orig_glCompressed, (void *)real_glTexImage2D);
        return;
    }

    LOGI("original glCompressedTexImage2D at %p", (void *)orig_glCompressed);
    LOGI("real glTexImage2D at %p", (void *)real_glTexImage2D);

    /* hook the GOT entry in libInavi3D.so */
    int n = hook_got("libInavi3D.so",
                     (uintptr_t)orig_glCompressed,
                     (uintptr_t)hooked_glCompressedTexImage2D);

    if (n > 0)
        LOGI("hooked %d GOT entries in libInavi3D.so", n);
    else
        LOGW("no GOT entries found to hook (libInavi3D.so may not be loaded yet)");
}
