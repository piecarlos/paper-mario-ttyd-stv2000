#include "stv_internal.h"
#include "port/gx_pc.h"
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

extern float g_stvClearColor[4];
extern float g_stvClearDepth;
extern u32 g_stvFrameCount;

#define TEX_CACHE_SIZE 1024
#define TEX_PROBE_LIMIT 16
/* The Rogueport crowd keeps 40 separately rendered animation textures alive. */
#define MAX_EFB_CAPTURES 64
#define MAX_TLUT_SLOTS 20

typedef struct {
    uintptr_t ptr;
    u16 w, h;
    u32 fmt;
    u32 tlut_key;
    uintptr_t tlut_ptr;
    u32 tlut_hash;
    u32 content_hash;
    u32 checked_frame;
    u8 wrap_s, wrap_t, min_filt, mag_filt;
    GLuint gl_tex;
    u32 last_used;
    int occupied;
} StvTexEntry;

static StvTexEntry sTexCache[TEX_CACHE_SIZE];
static StvTexEntry* sLastTexEntry[8];
static u32 sTexUseTick;

typedef struct {
    uintptr_t dest_ptr;
    GLuint gl_tex;
    int w, h;
} StvEfbCapture;

static StvEfbCapture sEfbCaps[MAX_EFB_CAPTURES];
static int sEfbCapCount;
static u64 sEfbBloom;

typedef struct {
    const void* data;
    u16 format;
    u16 n_entries;
    u32 hash;
    u32 checked_frame;
} StvTlutSlot;

static StvTlutSlot sTluts[MAX_TLUT_SLOTS];
static GLuint sBoundTex[8];
static int sBoundIsEfb[8];
static GLuint sWhiteTex;
static GLuint sEfbReadFbo;

static pthread_mutex_t sTexLock = PTHREAD_MUTEX_INITIALIZER;
#define MAX_DEAD_TEX 1024
static GLuint sDeadTex[MAX_DEAD_TEX];
static int sDeadTexCount;

static void queue_dead_tex_locked(GLuint tex) {
    if (!tex) return;
    for (int i = 0; i < sDeadTexCount; i++) {
        if (sDeadTex[i] == tex) return;
    }
    if (sDeadTexCount < MAX_DEAD_TEX) {
        sDeadTex[sDeadTexCount++] = tex;
    }
}

static void flush_dead_tex(void) {
    GLuint local[MAX_DEAD_TEX];
    int n = 0;
    pthread_mutex_lock(&sTexLock);
    if (sDeadTexCount > 0) {
        n = sDeadTexCount;
        memcpy(local, sDeadTex, (size_t)n * sizeof(GLuint));
        sDeadTexCount = 0;
    }
    pthread_mutex_unlock(&sTexLock);
    if (n > 0) {
        glDeleteTextures((GLsizei)n, local);
    }
}

static int efb_tex_refcount_locked(GLuint tex) {
    if (!tex) return 0;
    int c = 0;
    for (int i = 0; i < sEfbCapCount; i++) {
        if (sEfbCaps[i].gl_tex == tex) c++;
    }
    return c;
}

static void evict_efb_slot_locked(int idx) {
    GLuint tex = sEfbCaps[idx].gl_tex;
    if (tex && efb_tex_refcount_locked(tex) == 1) {
        for (int u = 0; u < 8; u++) {
            if (sBoundTex[u] == tex && sBoundIsEfb[u]) {
                sBoundTex[u] = 0;
                sBoundIsEfb[u] = 0;
                stvGxMarkTexDirty();
            }
        }
        queue_dead_tex_locked(tex);
    }
    if (idx < sEfbCapCount - 1) {
        memmove(&sEfbCaps[idx], &sEfbCaps[idx + 1], (size_t)(sEfbCapCount - 1 - idx) * sizeof(sEfbCaps[0]));
    }
    sEfbCapCount--;
    memset(&sEfbCaps[sEfbCapCount], 0, sizeof(sEfbCaps[0]));
}

static void evict_tex_cache_slot_locked(StvTexEntry* e) {
    for (int u = 0; u < 8; u++) {
        if (sLastTexEntry[u] == e) sLastTexEntry[u] = NULL;
        if (e->gl_tex && sBoundTex[u] == e->gl_tex && !sBoundIsEfb[u]) {
            sBoundTex[u] = 0;
            stvGxMarkTexDirty();
        }
    }
    queue_dead_tex_locked(e->gl_tex);
    memset(e, 0, sizeof(*e));
}

static inline u64 efb_bloom_bit(uintptr_t ptr) {
    u32 h = (u32)((ptr >> 4) * 2654435761u);
    return 1ULL << (h & 63u);
}
static void rebuild_efb_bloom(void) {
    u64 b = 0;
    for (int i = 0; i < sEfbCapCount; i++) {
        b |= efb_bloom_bit(sEfbCaps[i].dest_ptr);
    }
    sEfbBloom = b;
}
static inline u32 tex_hash_key(uintptr_t ptr, int w, int h, u32 fmt, u32 tlut_key, uintptr_t tlut_ptr, u32 tlut_hash) {
    u32 x = (u32)((ptr >> 4) * 2654435761u);
    x ^= (u32)w * 0x9E3779B1u;
    x ^= (u32)h * 0x85EBCA77u;
    x ^= fmt * 0xC2B2AE3Du;
    x ^= tlut_key ^ (u32)(tlut_ptr >> 4) ^ tlut_hash;
    x ^= x >> 16;
    x *= 0x85EBCA6Bu;
    x ^= x >> 13;
    return x & (TEX_CACHE_SIZE - 1);
}

static inline u16 read_be16(const u8* p) {
    return (u16)(((u16)p[0] << 8) | p[1]);
}

static int gc_format_bpp(u32 fmt) {
    switch (fmt) {
    case GX_TF_I4:
    case GX_TF_C4:
    case GX_TF_CMPR:
        return 4;
    case GX_TF_I8:
    case GX_TF_IA4:
    case GX_TF_C8:
        return 8;
    case GX_TF_IA8:
    case GX_TF_RGB565:
    case GX_TF_RGB5A3:
        return 16;
    case GX_TF_RGBA8:
        return 32;
    default:
        return 16;
    }
}

static u32 fnv1a(const void* data, size_t bytes, u32 seed) {
    const u8* p = (const u8*)data;
    u32 h = seed;
    for (size_t i = 0; i < bytes; i++) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

static u32 tex_content_hash(const void* ptr, int w, int h, u32 fmt) {
    if (!ptr || w <= 0 || h <= 0) return 0;
    size_t sz = (size_t)GXGetTexBufferSize((u16)w, (u16)h, fmt, GX_FALSE, 0);
    const u8* p = (const u8*)ptr;
    u32 hash = 2166136261u ^ (u32)sz;
    if (sz <= 64) {
        return fnv1a(p, sz, hash);
    }
    /* Sample 16 strided 32-bit words (~64 bytes) for fast cache validation */
    size_t step = (sz - 4) / 15;
    if (step < 4) step = 4;
    for (size_t off = 0; off + 4 <= sz; off += step) {
        u32 w32;
        memcpy(&w32, p + off, 4);
        hash ^= w32;
        hash *= 16777619u;
    }
    return hash;
}

static u32 tlut_content_hash(const void* ptr, int fmt, int n_entries) {
    if (!ptr || n_entries <= 0) return 0;
    if (n_entries > 256) n_entries = 256;
    return fnv1a(ptr, (size_t)n_entries * 2, 2166136261u ^ (u32)fmt);
}

static void decode_I4(const u8* src, u8* dst, int w, int h) {
    int bw = (w + 7) / 8, bh = (h + 7) / 8;
    for (int by = 0; by < bh; by++) {
        for (int bx = 0; bx < bw; bx++) {
            for (int y = 0; y < 8; y++) {
                for (int x = 0; x < 8; x += 2) {
                    u8 val = *src++;
                    int px0 = bx * 8 + x, py = by * 8 + y;
                    int px1 = px0 + 1;
                    u8 i0 = (u8)((val >> 4) | (val & 0xF0));
                    u8 i1 = (u8)((val & 0x0F) | ((val & 0x0F) << 4));
                    if (px0 < w && py < h) {
                        int idx = (py * w + px0) * 4;
                        dst[idx] = dst[idx + 1] = dst[idx + 2] = dst[idx + 3] = i0;
                    }
                    if (px1 < w && py < h) {
                        int idx = (py * w + px1) * 4;
                        dst[idx] = dst[idx + 1] = dst[idx + 2] = dst[idx + 3] = i1;
                    }
                }
            }
        }
    }
}

static void decode_I8(const u8* src, u8* dst, int w, int h) {
    int bw = (w + 7) / 8, bh = (h + 3) / 4;
    for (int by = 0; by < bh; by++) {
        for (int bx = 0; bx < bw; bx++) {
            for (int y = 0; y < 4; y++) {
                for (int x = 0; x < 8; x++) {
                    u8 val = *src++;
                    int px = bx * 8 + x, py = by * 4 + y;
                    if (px < w && py < h) {
                        int idx = (py * w + px) * 4;
                        dst[idx] = dst[idx + 1] = dst[idx + 2] = dst[idx + 3] = val;
                    }
                }
            }
        }
    }
}

static void decode_IA4(const u8* src, u8* dst, int w, int h) {
    int bw = (w + 7) / 8, bh = (h + 3) / 4;
    for (int by = 0; by < bh; by++) {
        for (int bx = 0; bx < bw; bx++) {
            for (int y = 0; y < 4; y++) {
                for (int x = 0; x < 8; x++) {
                    u8 val = *src++;
                    int px = bx * 8 + x, py = by * 4 + y;
                    if (px < w && py < h) {
                        u8 a = (u8)((val >> 4) | (val & 0xF0));
                        u8 i = (u8)((val & 0x0F) | ((val & 0x0F) << 4));
                        int idx = (py * w + px) * 4;
                        dst[idx] = dst[idx + 1] = dst[idx + 2] = i;
                        dst[idx + 3] = a;
                    }
                }
            }
        }
    }
}

static void decode_IA8(const u8* src, u8* dst, int w, int h) {
    int bw = (w + 3) / 4, bh = (h + 3) / 4;
    for (int by = 0; by < bh; by++) {
        for (int bx = 0; bx < bw; bx++) {
            for (int y = 0; y < 4; y++) {
                for (int x = 0; x < 4; x++) {
                    u8 a = *src++;
                    u8 i = *src++;
                    int px = bx * 4 + x, py = by * 4 + y;
                    if (px < w && py < h) {
                        int idx = (py * w + px) * 4;
                        dst[idx] = dst[idx + 1] = dst[idx + 2] = i;
                        dst[idx + 3] = a;
                    }
                }
            }
        }
    }
}

static void decode_rgb565_entry(u16 val, u8* r, u8* g, u8* b, u8* a) {
    *r = (u8)(((val >> 11) & 0x1F) * 255 / 31);
    *g = (u8)(((val >> 5) & 0x3F) * 255 / 63);
    *b = (u8)((val & 0x1F) * 255 / 31);
    *a = 255;
}

static void decode_rgb5a3_entry(u16 val, u8* r, u8* g, u8* b, u8* a) {
    if (val & 0x8000) {
        *r = (u8)(((val >> 10) & 0x1F) * 255 / 31);
        *g = (u8)(((val >> 5) & 0x1F) * 255 / 31);
        *b = (u8)((val & 0x1F) * 255 / 31);
        *a = 255;
    } else {
        *a = (u8)(((val >> 12) & 0x07) * 255 / 7);
        *r = (u8)(((val >> 8) & 0x0F) * 255 / 15);
        *g = (u8)(((val >> 4) & 0x0F) * 255 / 15);
        *b = (u8)((val & 0x0F) * 255 / 15);
    }
}

static void decode_RGB565(const u8* src, u8* dst, int w, int h) {
    int bw = (w + 3) / 4, bh = (h + 3) / 4;
    for (int by = 0; by < bh; by++) {
        for (int bx = 0; bx < bw; bx++) {
            for (int y = 0; y < 4; y++) {
                for (int x = 0; x < 4; x++) {
                    u16 val = read_be16(src);
                    src += 2;
                    int px = bx * 4 + x, py = by * 4 + y;
                    if (px < w && py < h) {
                        int idx = (py * w + px) * 4;
                        decode_rgb565_entry(val, &dst[idx], &dst[idx + 1], &dst[idx + 2], &dst[idx + 3]);
                    }
                }
            }
        }
    }
}

static void decode_RGB5A3(const u8* src, u8* dst, int w, int h) {
    int bw = (w + 3) / 4, bh = (h + 3) / 4;
    for (int by = 0; by < bh; by++) {
        for (int bx = 0; bx < bw; bx++) {
            for (int y = 0; y < 4; y++) {
                for (int x = 0; x < 4; x++) {
                    u16 val = read_be16(src);
                    src += 2;
                    int px = bx * 4 + x, py = by * 4 + y;
                    if (px < w && py < h) {
                        int idx = (py * w + px) * 4;
                        decode_rgb5a3_entry(val, &dst[idx], &dst[idx + 1], &dst[idx + 2], &dst[idx + 3]);
                    }
                }
            }
        }
    }
}

static void decode_RGBA8(const u8* src, u8* dst, int w, int h) {
    int bw = (w + 3) / 4, bh = (h + 3) / 4;
    for (int by = 0; by < bh; by++) {
        for (int bx = 0; bx < bw; bx++) {
            u8 ar[16][2];
            for (int i = 0; i < 16; i++) {
                ar[i][0] = *src++;
                ar[i][1] = *src++;
            }
            for (int i = 0; i < 16; i++) {
                int x = i % 4, y = i / 4;
                int px = bx * 4 + x, py = by * 4 + y;
                u8 g = *src++;
                u8 b = *src++;
                if (px < w && py < h) {
                    int idx = (py * w + px) * 4;
                    dst[idx] = ar[i][1];
                    dst[idx + 1] = g;
                    dst[idx + 2] = b;
                    dst[idx + 3] = ar[i][0];
                }
            }
        }
    }
}

static void decode_CMPR(const u8* src, u8* dst, int w, int h) {
    int bw = (w + 7) / 8, bh = (h + 7) / 8;
    for (int by = 0; by < bh; by++) {
        for (int bx = 0; bx < bw; bx++) {
            for (int sub = 0; sub < 4; sub++) {
                int sx = (sub & 1) * 4, sy = (sub >> 1) * 4;
                u16 c0 = read_be16(src);
                u16 c1 = read_be16(src + 2);
                src += 4;
                u8 pal[4][4];
                pal[0][0] = (u8)(((c0 >> 11) & 0x1F) * 255 / 31);
                pal[0][1] = (u8)(((c0 >> 5) & 0x3F) * 255 / 63);
                pal[0][2] = (u8)((c0 & 0x1F) * 255 / 31);
                pal[0][3] = 255;
                pal[1][0] = (u8)(((c1 >> 11) & 0x1F) * 255 / 31);
                pal[1][1] = (u8)(((c1 >> 5) & 0x3F) * 255 / 63);
                pal[1][2] = (u8)((c1 & 0x1F) * 255 / 31);
                pal[1][3] = 255;
                if (c0 > c1) {
                    for (int c = 0; c < 3; c++) {
                        pal[2][c] = (u8)((2 * pal[0][c] + pal[1][c]) / 3);
                        pal[3][c] = (u8)((pal[0][c] + 2 * pal[1][c]) / 3);
                    }
                    pal[2][3] = pal[3][3] = 255;
                } else {
                    for (int c = 0; c < 3; c++) {
                        pal[2][c] = (u8)((pal[0][c] + pal[1][c]) / 2);
                    }
                    pal[2][3] = 255;
                    pal[3][0] = pal[3][1] = pal[3][2] = pal[3][3] = 0;
                }
                for (int y = 0; y < 4; y++) {
                    u8 row = *src++;
                    for (int x = 0; x < 4; x++) {
                        int ci = (row >> (6 - x * 2)) & 3;
                        int px = bx * 8 + sx + x, py = by * 8 + sy + y;
                        if (px < w && py < h) {
                            int idx = (py * w + px) * 4;
                            dst[idx] = pal[ci][0];
                            dst[idx + 1] = pal[ci][1];
                            dst[idx + 2] = pal[ci][2];
                            dst[idx + 3] = pal[ci][3];
                        }
                    }
                }
            }
        }
    }
}

static void build_palette(const void* data, int fmt, int n_entries, u8 pal[256][4]) {
    for (int i = 0; i < 256; i++) {
        pal[i][0] = pal[i][1] = pal[i][2] = (u8)i;
        pal[i][3] = 255;
    }
    if (!data || n_entries <= 0) return;
    if (n_entries > 256) n_entries = 256;
    const u8* bytes = (const u8*)data;
    for (int i = 0; i < n_entries; i++) {
        u16 val = read_be16(bytes + i * 2);
        if (fmt == GX_TL_RGB5A3) {
            decode_rgb5a3_entry(val, &pal[i][0], &pal[i][1], &pal[i][2], &pal[i][3]);
        } else if (fmt == GX_TL_RGB565) {
            decode_rgb565_entry(val, &pal[i][0], &pal[i][1], &pal[i][2], &pal[i][3]);
        } else {
            /* GX_TL_IA8: high byte = alpha, low byte = intensity */
            pal[i][0] = pal[i][1] = pal[i][2] = (u8)(val & 0xFF);
            pal[i][3] = (u8)(val >> 8);
        }
    }
}

static void decode_CI4(const u8* src, u8* dst, int w, int h, const u8 pal[256][4]) {
    int bw = (w + 7) / 8, bh = (h + 7) / 8;
    for (int by = 0; by < bh; by++) {
        for (int bx = 0; bx < bw; bx++) {
            for (int y = 0; y < 8; y++) {
                for (int x = 0; x < 8; x += 2) {
                    u8 val = *src++;
                    int px0 = bx * 8 + x, py = by * 8 + y;
                    int px1 = px0 + 1;
                    int ci0 = (val >> 4) & 0xF, ci1 = val & 0xF;
                    if (px0 < w && py < h) {
                        int idx = (py * w + px0) * 4;
                        memcpy(&dst[idx], pal[ci0], 4);
                    }
                    if (px1 < w && py < h) {
                        int idx = (py * w + px1) * 4;
                        memcpy(&dst[idx], pal[ci1], 4);
                    }
                }
            }
        }
    }
}

static void decode_CI8(const u8* src, u8* dst, int w, int h, const u8 pal[256][4]) {
    int bw = (w + 7) / 8, bh = (h + 3) / 4;
    for (int by = 0; by < bh; by++) {
        for (int bx = 0; bx < bw; bx++) {
            for (int y = 0; y < 4; y++) {
                for (int x = 0; x < 8; x++) {
                    u8 ci = *src++;
                    int px = bx * 8 + x, py = by * 4 + y;
                    if (px < w && py < h) {
                        int idx = (py * w + px) * 4;
                        memcpy(&dst[idx], pal[ci], 4);
                    }
                }
            }
        }
    }
}

static void decode_gc_texture(const void* src, u8* dst, int w, int h, u32 fmt, const u8 pal[256][4]) {
    memset(dst, 0, (size_t)w * (size_t)h * 4);
    switch (fmt) {
    case GX_TF_I4:     decode_I4((const u8*)src, dst, w, h); break;
    case GX_TF_I8:     decode_I8((const u8*)src, dst, w, h); break;
    case GX_TF_IA4:    decode_IA4((const u8*)src, dst, w, h); break;
    case GX_TF_IA8:    decode_IA8((const u8*)src, dst, w, h); break;
    case GX_TF_RGB565: decode_RGB565((const u8*)src, dst, w, h); break;
    case GX_TF_RGB5A3: decode_RGB5A3((const u8*)src, dst, w, h); break;
    case GX_TF_RGBA8:  decode_RGBA8((const u8*)src, dst, w, h); break;
    case GX_TF_C4:     decode_CI4((const u8*)src, dst, w, h, pal); break;
    case GX_TF_C8:     decode_CI8((const u8*)src, dst, w, h, pal); break;
    case GX_TF_CMPR:   decode_CMPR((const u8*)src, dst, w, h); break;
    default: break;
    }
}

static int is_pow2(int v) {
    return v > 0 && (v & (v - 1)) == 0;
}

static GLenum wrap_to_gl(u8 wrap, int pot) {
    if (!pot) return GL_CLAMP_TO_EDGE; /* GLES2 requires CLAMP_TO_EDGE for NPOT textures */
    switch (wrap) {
    case GX_REPEAT: return GL_REPEAT;
    case GX_MIRROR: return GL_MIRRORED_REPEAT;
    default:        return GL_CLAMP_TO_EDGE;
    }
}

static GLenum filt_to_gl(u8 filt) {
    return (filt == GX_NEAR || filt == GX_NEAR_MIP_NEAR || filt == GX_NEAR_MIP_LIN)
               ? GL_NEAREST
               : GL_LINEAR;
}

void stvGxTexInit(void) {
    memset(sTexCache, 0, sizeof(sTexCache));
    memset(sLastTexEntry, 0, sizeof(sLastTexEntry));
    memset(sEfbCaps, 0, sizeof(sEfbCaps));
    memset(sBoundTex, 0, sizeof(sBoundTex));
    memset(sBoundIsEfb, 0, sizeof(sBoundIsEfb));
    sEfbCapCount = 0;
    sEfbBloom = 0;
    sTexUseTick = 0;

    u8 white[4] = {255, 255, 255, 255};
    glGenTextures(1, &sWhiteTex);
    glBindTexture(GL_TEXTURE_2D, sWhiteTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
}

void stvGxTexShutdown(void) {
    pthread_mutex_lock(&sTexLock);
    for (int i = 0; i < TEX_CACHE_SIZE; i++) {
        if (sTexCache[i].occupied) {
            evict_tex_cache_slot_locked(&sTexCache[i]);
        }
    }
    memset(sLastTexEntry, 0, sizeof(sLastTexEntry));
    while (sEfbCapCount > 0) {
        evict_efb_slot_locked(0);
    }
    sEfbBloom = 0;
    memset(sBoundTex, 0, sizeof(sBoundTex));
    memset(sBoundIsEfb, 0, sizeof(sBoundIsEfb));
    pthread_mutex_unlock(&sTexLock);
    flush_dead_tex();
    if (sWhiteTex) {
        glDeleteTextures(1, &sWhiteTex);
        sWhiteTex = 0;
    }
    if (sEfbReadFbo) {
        glDeleteFramebuffers(1, &sEfbReadFbo);
        sEfbReadFbo = 0;
    }
}

void stvGxTexOnStateLoad(void) {
    pthread_mutex_lock(&sTexLock);
    for (int i = 0; i < TEX_CACHE_SIZE; i++) {
        if (sTexCache[i].occupied) {
            evict_tex_cache_slot_locked(&sTexCache[i]);
        }
    }
    memset(sLastTexEntry, 0, sizeof(sLastTexEntry));
    while (sEfbCapCount > 0) {
        evict_efb_slot_locked(0);
    }
    sEfbBloom = 0;
    memset(sTluts, 0, sizeof(sTluts));
    memset(sBoundTex, 0, sizeof(sBoundTex));
    memset(sBoundIsEfb, 0, sizeof(sBoundIsEfb));
    sTexUseTick = 0;
    pthread_mutex_unlock(&sTexLock);
    flush_dead_tex();
}

size_t stvGxTexSnapSize(void) {
    size_t sz = sizeof(sTluts) + sizeof(u32);
    for (int i = 0; i < sEfbCapCount; i++) {
        sz += sizeof(u64) + sizeof(u32) * 2;
        if (sEfbCaps[i].w > 0 && sEfbCaps[i].h > 0 && sEfbCaps[i].gl_tex) {
            sz += (size_t)sEfbCaps[i].w * (size_t)sEfbCaps[i].h * 4u;
        }
    }
    return sz;
}

int stvGxTexSnapWrite(u8* dst, size_t cap) {
    size_t need = stvGxTexSnapSize();
    size_t off = 0;
    u32 cnt = (u32)sEfbCapCount;
    if (need > cap) return 0;
    memcpy(dst + off, sTluts, sizeof(sTluts)); off += sizeof(sTluts);
    memcpy(dst + off, &cnt, sizeof(u32)); off += sizeof(u32);
    if (sEfbCapCount > 0) {
        if (!sEfbReadFbo) glGenFramebuffers(1, &sEfbReadFbo);
        glBindFramebuffer(GL_FRAMEBUFFER, sEfbReadFbo);
        for (int i = 0; i < sEfbCapCount; i++) {
            u64 dptr = (u64)sEfbCaps[i].dest_ptr;
            u32 w = (u32)(sEfbCaps[i].gl_tex && sEfbCaps[i].w > 0 ? sEfbCaps[i].w : 0);
            u32 h = (u32)(sEfbCaps[i].gl_tex && sEfbCaps[i].h > 0 ? sEfbCaps[i].h : 0);
            memcpy(dst + off, &dptr, sizeof(u64)); off += sizeof(u64);
            memcpy(dst + off, &w, sizeof(u32)); off += sizeof(u32);
            memcpy(dst + off, &h, sizeof(u32)); off += sizeof(u32);
            if (w > 0 && h > 0) {
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, sEfbCaps[i].gl_tex, 0);
                glReadPixels(0, 0, (GLsizei)w, (GLsizei)h, GL_RGBA, GL_UNSIGNED_BYTE, dst + off);
                off += (size_t)w * (size_t)h * 4u;
            }
        }
        stvBindEfb();
    }
    return off == need;
}

int stvGxTexSnapRead(const u8* src, size_t len) {
    size_t off = 0;
    u32 cnt = 0;
    if (len < sizeof(sTluts) + sizeof(u32)) return 0;
    memcpy(sTluts, src + off, sizeof(sTluts)); off += sizeof(sTluts);
    memcpy(&cnt, src + off, sizeof(u32)); off += sizeof(u32);
    if (cnt > MAX_EFB_CAPTURES) return 0;
    for (u32 i = 0; i < cnt; i++) {
        u64 dptr = 0;
        u32 w = 0, h = 0;
        if (off + sizeof(u64) + sizeof(u32) * 2 > len) return 0;
        memcpy(&dptr, src + off, sizeof(u64)); off += sizeof(u64);
        memcpy(&w, src + off, sizeof(u32)); off += sizeof(u32);
        memcpy(&h, src + off, sizeof(u32)); off += sizeof(u32);
        if (w > 1024 || h > 1024) return 0;
        size_t pxSz = (size_t)w * (size_t)h * 4u;
        if (off + pxSz > len) return 0;
        sEfbCaps[i].dest_ptr = (uintptr_t)dptr;
        sEfbCaps[i].w = (int)w;
        sEfbCaps[i].h = (int)h;
        if (w > 0 && h > 0) {
            glGenTextures(1, &sEfbCaps[i].gl_tex);
            glBindTexture(GL_TEXTURE_2D, sEfbCaps[i].gl_tex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, (GLsizei)w, (GLsizei)h, 0, GL_RGBA, GL_UNSIGNED_BYTE, src + off);
            off += pxSz;
        }
        sEfbCapCount = (int)(i + 1);
    }
    rebuild_efb_bloom();
    return off == len;
}

GLuint stvGxGetBoundTex(int unit, int* out_is_efb) {
    if (unit < 0 || unit >= 8) {
        if (out_is_efb) *out_is_efb = 0;
        return sWhiteTex;
    }
    if (out_is_efb) *out_is_efb = sBoundIsEfb[unit];
    return sBoundTex[unit] ? sBoundTex[unit] : sWhiteTex;
}

static inline GLuint find_efb_capture(uintptr_t ptr) {
    if (sEfbCapCount == 0 || !(sEfbBloom & efb_bloom_bit(ptr))) return 0;
    for (int i = 0; i < sEfbCapCount; i++) {
        if (sEfbCaps[i].dest_ptr == ptr) return sEfbCaps[i].gl_tex;
    }
    return 0;
}

void stvGxCopyTexExecute(void* dest, GXBool clear, u16 left, u16 top, u16 wd, u16 ht, u32 fmt) {
    (void)fmt;
    u64 t0 = g_stvProfileGx ? stvProfClockNs() : 0;
    u64 f0 = g_stvProfileGx ? g_stvProfFlushNs : 0;
    stvGxFlush();
    stvGxFlushBatch();
    flush_dead_tex();
    if (g_stvProfileGx) g_stvProfCtexCalls++;
    if (!dest || wd == 0 || ht == 0) return;
    if (fmt & _GX_TF_ZTF) {
        if (clear) {
            stvClearEfb(g_stvClearColor[0], g_stvClearColor[1], g_stvClearColor[2], g_stvClearColor[3],
                        g_stvClearDepth, 1, 1);
        }
        stvGxInvalidateGl();
        return;
    }

    int efbW = 0, efbH = 0;
    stvGetEfbSize(&efbW, &efbH);
    if (left >= (u16)efbW || top >= (u16)efbH) return;
    int rLeft = left, rTop = top, rW = wd, rH = ht;
    if (rLeft + rW > efbW) rW = efbW - rLeft;
    if (rTop + rH > efbH) rH = efbH - rTop;
    if (rW <= 0 || rH <= 0) return;
    int glY = efbH - (rTop + rH);
    if (glY < 0) glY = 0;

    uintptr_t key = (uintptr_t)dest;
    GLuint capTex = 0;
    int capW = 0, capH = 0;
    pthread_mutex_lock(&sTexLock);
    int slot = -1;
    for (int i = 0; i < sEfbCapCount; i++) {
        if (sEfbCaps[i].dest_ptr == key) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        if (sEfbCapCount >= MAX_EFB_CAPTURES) {
            evict_efb_slot_locked(0);
        }
        slot = sEfbCapCount++;
        memset(&sEfbCaps[slot], 0, sizeof(sEfbCaps[slot]));
        sEfbCaps[slot].dest_ptr = key;
        rebuild_efb_bloom();
    } else if (sEfbCaps[slot].gl_tex && efb_tex_refcount_locked(sEfbCaps[slot].gl_tex) > 1) {
        /* Copy-on-write: detach from shared alias texture so kept captures stay intact */
        sEfbCaps[slot].gl_tex = 0;
        sEfbCaps[slot].w = 0;
        sEfbCaps[slot].h = 0;
    }
    capTex = sEfbCaps[slot].gl_tex;
    capW = sEfbCaps[slot].w;
    capH = sEfbCaps[slot].h;
    pthread_mutex_unlock(&sTexLock);
    flush_dead_tex();

    if (!capTex) {
        glGenTextures(1, &capTex);
    }

    stvBindEfb();
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, capTex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    if (capW == rW && capH == rH) {
        glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, rLeft, glY, rW, rH);
    } else {
        glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, rLeft, glY, rW, rH, 0);
        capW = rW;
        capH = rH;
    }

    pthread_mutex_lock(&sTexLock);
    for (int i = 0; i < sEfbCapCount; i++) {
        if (sEfbCaps[i].dest_ptr == key) {
            sEfbCaps[i].gl_tex = capTex;
            sEfbCaps[i].w = capW;
            sEfbCaps[i].h = capH;
            break;
        }
    }
    pthread_mutex_unlock(&sTexLock);

    if (clear) {
        stvClearEfb(g_stvClearColor[0], g_stvClearColor[1], g_stvClearColor[2], g_stvClearColor[3],
                    g_stvClearDepth, 1, 1);
    }
    stvGxInvalidateGl();
    if (g_stvProfileGx) {
        u64 dt = stvProfClockNs() - t0;
        u64 df = g_stvProfFlushNs - f0;
        if (dt > df) g_stvProfCtexNs += dt - df;
    }
}

void stvGxAliasCopyTex(const void* src, const void* dest) {
    if (!src || !dest || src == dest) return;
    stvGxFlush();
    stvGxFlushBatch();

    uintptr_t skey = (uintptr_t)src;
    uintptr_t dkey = (uintptr_t)dest;
    pthread_mutex_lock(&sTexLock);
    int srcSlot = -1;
    for (int i = 0; i < sEfbCapCount; i++) {
        if (sEfbCaps[i].dest_ptr == skey) {
            srcSlot = i;
            break;
        }
    }
    if (srcSlot < 0 || !sEfbCaps[srcSlot].gl_tex || sEfbCaps[srcSlot].w <= 0 || sEfbCaps[srcSlot].h <= 0) {
        pthread_mutex_unlock(&sTexLock);
        return;
    }

    GLuint srcTex = sEfbCaps[srcSlot].gl_tex;
    int srcW = sEfbCaps[srcSlot].w;
    int srcH = sEfbCaps[srcSlot].h;

    int dstSlot = -1;
    for (int i = 0; i < sEfbCapCount; i++) {
        if (sEfbCaps[i].dest_ptr == dkey) {
            dstSlot = i;
            break;
        }
    }
    if (dstSlot >= 0) {
        if (sEfbCaps[dstSlot].gl_tex && sEfbCaps[dstSlot].gl_tex != srcTex &&
            efb_tex_refcount_locked(sEfbCaps[dstSlot].gl_tex) == 1) {
            queue_dead_tex_locked(sEfbCaps[dstSlot].gl_tex);
        }
    } else {
        if (sEfbCapCount >= MAX_EFB_CAPTURES) {
            int ev = (srcSlot == 0) ? 1 : 0;
            evict_efb_slot_locked(ev);
        }
        dstSlot = sEfbCapCount++;
        memset(&sEfbCaps[dstSlot], 0, sizeof(sEfbCaps[dstSlot]));
        sEfbCaps[dstSlot].dest_ptr = dkey;
    }

    sEfbCaps[dstSlot].gl_tex = srcTex;
    sEfbCaps[dstSlot].w = srcW;
    sEfbCaps[dstSlot].h = srcH;
    rebuild_efb_bloom();

    for (int i = 0; i < TEX_CACHE_SIZE; i++) {
        if (sTexCache[i].occupied && sTexCache[i].ptr == dkey) {
            evict_tex_cache_slot_locked(&sTexCache[i]);
        }
    }
    pthread_mutex_unlock(&sTexLock);
}

void GXAliasCopyTex(const void* src, const void* dest) {
    stvGxAliasCopyTex(src, dest);
}

void stvGxForgetMemory(const void* lo, const void* hi) {
    uintptr_t alo = (uintptr_t)lo;
    uintptr_t ahi = (uintptr_t)hi;
    if (ahi <= alo) return;

    pthread_mutex_lock(&sTexLock);
    int changedEfb = 0;
    for (int i = 0; i < sEfbCapCount;) {
        if (sEfbCaps[i].dest_ptr >= alo && sEfbCaps[i].dest_ptr < ahi) {
            evict_efb_slot_locked(i);
            changedEfb = 1;
        } else {
            i++;
        }
    }
    if (changedEfb) rebuild_efb_bloom();

    for (int i = 0; i < TEX_CACHE_SIZE; i++) {
        if (sTexCache[i].occupied && sTexCache[i].ptr >= alo && sTexCache[i].ptr < ahi) {
            evict_tex_cache_slot_locked(&sTexCache[i]);
        }
    }
    pthread_mutex_unlock(&sTexLock);
}

void stvGxMoveMemory(const void* from, const void* to, unsigned int size) {
    uintptr_t f0 = (uintptr_t)from;
    uintptr_t f1 = f0 + (uintptr_t)size;
    uintptr_t t0 = (uintptr_t)to;
    uintptr_t t1 = t0 + (uintptr_t)size;
    if (!size) return;

    pthread_mutex_lock(&sTexLock);
    int changedEfb = 0;
    for (int i = 0; i < sEfbCapCount;) {
        uintptr_t p = sEfbCaps[i].dest_ptr;
        if (p >= t0 && p < t1 && !(p >= f0 && p < f1)) {
            evict_efb_slot_locked(i);
            changedEfb = 1;
        } else {
            i++;
        }
    }
    for (int i = 0; i < sEfbCapCount; i++) {
        uintptr_t p = sEfbCaps[i].dest_ptr;
        if (p >= f0 && p < f1) {
            sEfbCaps[i].dest_ptr = t0 + (p - f0);
            changedEfb = 1;
        }
    }
    if (changedEfb) rebuild_efb_bloom();

    for (int i = 0; i < TEX_CACHE_SIZE; i++) {
        if (sTexCache[i].occupied) {
            uintptr_t p = sTexCache[i].ptr;
            if ((p >= f0 && p < f1) || (p >= t0 && p < t1)) {
                evict_tex_cache_slot_locked(&sTexCache[i]);
            }
        }
    }
    pthread_mutex_unlock(&sTexLock);
}

void GXInitTexObjLOD(GXTexObj* obj, GXTexFilter min_filt, GXTexFilter mag_filt, f32 min_lod, f32 max_lod,
                     f32 lod_bias, GXBool bias_clamp, GXBool do_edge_lod, GXAnisotropy max_aniso) {
    (void)min_lod; (void)max_lod; (void)lod_bias; (void)bias_clamp; (void)do_edge_lod; (void)max_aniso;
    PortTexObj* t = (PortTexObj*)obj;
    t->minFilt = (u8)min_filt;
    t->magFilt = (u8)mag_filt;
}

void GXInitTlutObj(GXTlutObj* tlut_obj, void* lut, GXTlutFmt fmt, u16 n_entries) {
    u16 f = (u16)fmt;
    u8* raw = (u8*)tlut_obj;
    memcpy(raw, &lut, sizeof(void*));
    memcpy(raw + 8, &f, 2);
    memcpy(raw + 10, &n_entries, 2);
}

void GXLoadTlut(GXTlutObj* tlut_obj, u32 tlut_name) {
    if (stvGxIsRecordingDL()) {
        if (tlut_obj) stvGxRecordTlut(tlut_obj, tlut_name);
        return;
    }
    if (tlut_name >= MAX_TLUT_SLOTS || !tlut_obj) return;
    const u8* raw = (const u8*)tlut_obj;
    void* lut = NULL;
    u16 fmt = 0, n_entries = 0;
    memcpy(&lut, raw, sizeof(void*));
    memcpy(&fmt, raw + 8, 2);
    memcpy(&n_entries, raw + 10, 2);
    StvTlutSlot* ts = &sTluts[tlut_name];
    if (ts->data == lut && ts->format == fmt && ts->n_entries == n_entries && ts->checked_frame == g_stvFrameCount) {
        return;
    }
    ts->data = lut;
    ts->format = fmt;
    ts->n_entries = n_entries;
    if (g_stvProfileGx) g_stvProfTlutHashCalls++;
    ts->hash = tlut_content_hash(lut, fmt, n_entries);
    ts->checked_frame = g_stvFrameCount;
}

void GXInitTexPreLoadRegion(GXTexRegion* region, u32 tmem_even, u32 size_even, u32 tmem_odd, u32 size_odd) {
    (void)region; (void)tmem_even; (void)size_even; (void)tmem_odd; (void)size_odd;
}

void GXPreLoadEntireTexture(GXTexObj* tex_obj, GXTexRegion* region) {
    (void)tex_obj; (void)region;
}

void GXInvalidateTexAll(void) {
    /* Keep cached GL textures; GXLoadTexObj verifies content hashes on bind. */
}

void GXLoadTexObj(GXTexObj* obj, GXTexMapID id) {
    if (stvGxIsRecordingDL()) {
        if (obj) stvGxRecordTexObj(obj, id);
        return;
    }
    u64 t0 = g_stvProfileGx ? stvProfClockNs() : 0;
    u64 f0 = g_stvProfileGx ? g_stvProfFlushNs : 0;
    if (g_stvProfileGx) g_stvProfTexCalls++;
    stvEnsureInit();
    if (!obj || (u32)id >= 8) return;
    flush_dead_tex();
    const PortTexObj* t = (const PortTexObj*)obj;
    uintptr_t ptr = (uintptr_t)t->data;

    pthread_mutex_lock(&sTexLock);
    GLuint efbTex = find_efb_capture(ptr);
    pthread_mutex_unlock(&sTexLock);
    if (efbTex) {
        if (sBoundTex[id] != efbTex || sBoundIsEfb[id] != 1) {
            stvGxFlush();
            stvGxFlushBatch();
            sBoundTex[id] = efbTex;
            sBoundIsEfb[id] = 1;
            stvGxMarkTexDirty();
        }
        if (g_stvProfileGx) {
            u64 dt = stvProfClockNs() - t0;
            u64 df = g_stvProfFlushNs - f0;
            if (dt > df) g_stvProfTexNs += dt - df;
        }
        return;
    }

    u32 fmt = t->format;
    int w = t->width, h = t->height;
    u32 tlut_key = (fmt == GX_TF_C4 || fmt == GX_TF_C8) ? t->tlut : 0xFFFFFFFFu;
    uintptr_t tlut_ptr = 0;
    u32 tlut_hash = 0;
    if ((fmt == GX_TF_C4 || fmt == GX_TF_C8) && t->tlut < MAX_TLUT_SLOTS && sTluts[t->tlut].data) {
        StvTlutSlot* ts = &sTluts[t->tlut];
        tlut_ptr = (uintptr_t)ts->data;
        if (ts->checked_frame != g_stvFrameCount) {
            if (g_stvProfileGx) g_stvProfTlutHashCalls++;
            ts->hash = tlut_content_hash(ts->data, ts->format, ts->n_entries);
            ts->checked_frame = g_stvFrameCount;
        }
        tlut_hash = ts->hash;
    }

    pthread_mutex_lock(&sTexLock);
    StvTexEntry* mru = sLastTexEntry[id];
    if (mru && mru->occupied && mru->ptr == ptr && mru->w == w && mru->h == h && mru->fmt == fmt &&
        mru->tlut_key == tlut_key && mru->tlut_ptr == tlut_ptr && mru->tlut_hash == tlut_hash &&
        mru->checked_frame == g_stvFrameCount &&
        mru->wrap_s == t->wrapS && mru->wrap_t == t->wrapT &&
        mru->min_filt == t->minFilt && mru->mag_filt == t->magFilt) {
        mru->last_used = ++sTexUseTick;
        GLuint mruTex = mru->gl_tex;
        pthread_mutex_unlock(&sTexLock);
        if (sBoundTex[id] != mruTex || sBoundIsEfb[id] != 0) {
            stvGxFlush();
            stvGxFlushBatch();
            sBoundTex[id] = mruTex;
            sBoundIsEfb[id] = 0;
            stvGxMarkTexDirty();
        }
        if (g_stvProfileGx) {
            u64 dt = stvProfClockNs() - t0;
            u64 df = g_stvProfFlushNs - f0;
            if (dt > df) g_stvProfTexNs += dt - df;
        }
        return;
    }

    u32 chash = 0;
    int chashDone = 0;
    sTexUseTick++;
    u32 baseSlot = tex_hash_key(ptr, w, h, fmt, tlut_key, tlut_ptr, tlut_hash);
    int empty = -1, lru = (int)baseSlot;
    for (int p = 0; p < TEX_PROBE_LIMIT; p++) {
        int idx = (int)((baseSlot + (u32)p) & (TEX_CACHE_SIZE - 1));
        StvTexEntry* e = &sTexCache[idx];
        if (!e->occupied) {
            if (empty < 0) empty = idx;
            break;
        }
        if (e->ptr == ptr && e->w == w && e->h == h && e->fmt == fmt &&
            e->tlut_key == tlut_key && e->tlut_ptr == tlut_ptr &&
            e->tlut_hash == tlut_hash) {
            if (e->checked_frame != g_stvFrameCount) {
                if (!chashDone) { chash = tex_content_hash(t->data, w, h, fmt); chashDone = 1; }
                if (e->content_hash != chash) {
                    if (e->last_used < sTexCache[lru].last_used) lru = idx;
                    continue;
                }
                e->checked_frame = g_stvFrameCount;
            }
            e->last_used = sTexUseTick;
            sLastTexEntry[id] = e;
            int needParams = (e->wrap_s != t->wrapS || e->wrap_t != t->wrapT ||
                              e->min_filt != t->minFilt || e->mag_filt != t->magFilt);
            GLuint hitTex = e->gl_tex;
            if (needParams) {
                e->wrap_s = t->wrapS;
                e->wrap_t = t->wrapT;
                e->min_filt = t->minFilt;
                e->mag_filt = t->magFilt;
            }
            pthread_mutex_unlock(&sTexLock);
            if (needParams) {
                int pot = is_pow2(w) && is_pow2(h);
                stvGxFlush();
                stvGxFlushBatch();
                glBindTexture(GL_TEXTURE_2D, hitTex);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap_to_gl(t->wrapS, pot));
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap_to_gl(t->wrapT, pot));
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filt_to_gl(t->minFilt));
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filt_to_gl(t->magFilt));
                stvGxMarkTexDirty();
            }
            if (sBoundTex[id] != hitTex || sBoundIsEfb[id] != 0) {
                stvGxFlush();
                stvGxFlushBatch();
                sBoundTex[id] = hitTex;
                sBoundIsEfb[id] = 0;
                stvGxMarkTexDirty();
            }
            if (g_stvProfileGx) {
                u64 dt = stvProfClockNs() - t0;
                u64 df = g_stvProfFlushNs - f0;
                if (dt > df) g_stvProfTexNs += dt - df;
            }
            return;
        }
        if (e->last_used < sTexCache[lru].last_used) {
            lru = idx;
        }
    }
    if (!chashDone) chash = tex_content_hash(t->data, w, h, fmt);

    int slot = (empty >= 0) ? empty : lru;
    StvTexEntry* dst = &sTexCache[slot];
    if (dst->occupied) {
        evict_tex_cache_slot_locked(dst);
    } else {
        memset(dst, 0, sizeof(*dst));
    }
    pthread_mutex_unlock(&sTexLock);
    flush_dead_tex();

    stvGxFlush();
    stvGxFlushBatch();
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

    if (t->data && w > 0 && h > 0 && w <= 1024 && h <= 1024) {
        u8* rgba = (u8*)malloc((size_t)w * (size_t)h * 4);
        if (rgba) {
            u8 pal[256][4];
            if ((fmt == GX_TF_C4 || fmt == GX_TF_C8) && t->tlut < MAX_TLUT_SLOTS && sTluts[t->tlut].data) {
                build_palette(sTluts[t->tlut].data, sTluts[t->tlut].format, sTluts[t->tlut].n_entries, pal);
            } else {
                build_palette(NULL, 0, 0, pal);
            }
            decode_gc_texture(t->data, rgba, w, h, fmt, pal);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
            free(rgba);
        }
    } else {
        u8 white[4] = {255, 255, 255, 255};
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    }

    int pot = is_pow2(w) && is_pow2(h);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap_to_gl(t->wrapS, pot));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap_to_gl(t->wrapT, pot));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filt_to_gl(t->minFilt));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filt_to_gl(t->magFilt));

    pthread_mutex_lock(&sTexLock);
    dst->occupied = 1;
    dst->ptr = ptr;
    dst->w = (u16)w;
    dst->h = (u16)h;
    dst->fmt = fmt;
    dst->tlut_key = tlut_key;
    dst->tlut_ptr = tlut_ptr;
    dst->tlut_hash = tlut_hash;
    dst->content_hash = chash;
    dst->checked_frame = g_stvFrameCount;
    dst->wrap_s = t->wrapS;
    dst->wrap_t = t->wrapT;
    dst->min_filt = t->minFilt;
    dst->mag_filt = t->magFilt;
    dst->gl_tex = tex;
    dst->last_used = sTexUseTick;
    sLastTexEntry[id] = dst;
    pthread_mutex_unlock(&sTexLock);

    sBoundTex[id] = tex;
    sBoundIsEfb[id] = 0;
    stvGxMarkTexDirty();
    if (g_stvProfileGx) {
        u64 dt = stvProfClockNs() - t0;
        u64 df = g_stvProfFlushNs - f0;
        if (dt > df) g_stvProfTexNs += dt - df;
    }
}

void GXLoadTexObjPreLoaded(GXTexObj* obj, GXTexRegion* region, GXTexMapID id) {
    (void)region;
    GXLoadTexObj(obj, id);
}
