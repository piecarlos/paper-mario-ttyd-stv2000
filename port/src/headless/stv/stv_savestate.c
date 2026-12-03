/* Persistent 2-slot native Save States for STV-2000 (no rewind).
 * Reuses upstream Paper Cut's LZ77 block codec, disc-busy guard, snapshot
 * ELF sections (ttyd_snapd/ttyd_snapb), and save-state heap (snapheap_pc.c),
 * extended with fixed-VA arena/ARAM/dynamic-REL support and atomic CRC32 disk
 * persistence under $TTYD_USER_DIR/savestates/slot{1,2}.pms. */
#include "stv_internal.h"
#include "port/savestate.h"
#include "port/platform.h"
#include "port/snapheap.h"
#include "driver/seqdrv.h"
#include "manager/cardmgr.h"
#include "manager/dvdmgr.h"
#include "mario/mariost.h"

#include <SDL2/SDL.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define STV_SAVE_SLOTS 2
#define STV_SAVE_MAGIC 0x53545631u /* "STV1" */
#define STV_SAVE_VERSION 1u
#define STV_CHUNK_SIZE (1u << 20)
#define STV_LZ_HASH_BITS 14

/* Snapshot section bounds (port_prefix.h / snapshot_bounds_pc.c) */
extern char __start_ttyd_snapd[] __attribute__((visibility("hidden")));
extern char __stop_ttyd_snapd[] __attribute__((visibility("hidden")));
extern char __start_ttyd_snapb[] __attribute__((visibility("hidden")));
extern char __stop_ttyd_snapb[] __attribute__((visibility("hidden")));

/* External port & SDK snapshot helpers */
int ttyd_main(void);
const char* portSettingsUserPath(void);
void portHeadlessArena(void** base, size_t* size);
void portOsSnapArenaGet(void** lo, void** hi);
void portOsSnapArenaSet(void* lo, void* hi);
void* portAramBase(void);
u32 ARGetSize(void);
void portAramSnapGet(u32* allocTop, u32** stack, u32* stackMax, u32* stackCount);
void portAramSnapSet(u32 allocTop, u32* stack, u32 stackMax, u32 stackCount);
uintptr_t portSnapHeapBaseAddr(void);
size_t portOsSnapAlarmsBytes(void);
void portOsSnapAlarmsGet(void* out);
void portOsSnapAlarmsSet(const void* in);
void portRelSnapInfo(char outName[16], uintptr_t* dataAddr, size_t* dataSize,
                     uintptr_t* bssAddr, size_t* bssSize, u64* fingerprint);
int portRelSnapVerifyFile(const char* areaName, u64 expectedFingerprint,
                          uintptr_t expectedDataAddr, size_t expectedDataSize,
                          uintptr_t expectedBssAddr, size_t expectedBssSize);
int portRelSnapPrepareLoad(const char* areaName);
s32 portDvdSnapEntryCount(void);
const char* portDvdSnapEntryPath(s32 i);
int portDvdSnapRestoreEntries(const char* const* paths, s32 count);
size_t portDtkSnapSize(void);
void portDtkSnapGet(void* dst);
void portDtkSnapSet(const void* src, size_t sz);
void portVIResetPacing(void);
void portVISnapGet(BOOL* black, VIRetraceCallback* preCb, VIRetraceCallback* postCb);
void portVISnapSet(BOOL black, VIRetraceCallback preCb, VIRetraceCallback postCb);
void portGxStateResyncStv(void);
int portBboxSnapSize(size_t* outBytes);
int portBboxSnapWrite(u8* dst, size_t cap);
int portBboxSnapRead(const u8* src, size_t len);
void portBatteryOnStateLoad(void);

extern DVDEntry* dvdq;

static char sLabels[PORT_SAVE_STATE_SLOTS][32];
static char sSlotInfo[STV_SAVE_SLOTS][96];
static int sSlotKnown[STV_SAVE_SLOTS];
static int sRequestSlot = -1;
static int sRequestLoad;
static char sStatus[256];
static Uint32 sStatusTime;

/* --- Upstream Paper Cut LZ77 block codec (from savestate_aurora.c) --- */

static int lzLength(uint8_t* dst, size_t cap, size_t* op, size_t len) {
    while (len >= 255) {
        if (*op >= cap) return 0;
        dst[(*op)++] = 255;
        len -= 255;
    }
    if (*op >= cap) return 0;
    dst[(*op)++] = (uint8_t)len;
    return 1;
}

static int lzSequence(uint8_t* dst, size_t cap, size_t* op, const uint8_t* lits, size_t lit, size_t ml, size_t offset) {
    const size_t mcode = ml != 0 ? ml - 4 : 0;
    if (*op >= cap) return 0;
    dst[(*op)++] = (uint8_t)((lit < 15 ? lit : 15) << 4 | (mcode < 15 ? mcode : 15));
    if (lit >= 15 && !lzLength(dst, cap, op, lit - 15)) return 0;
    if (*op + lit > cap) return 0;
    memcpy(dst + *op, lits, lit);
    *op += lit;
    if (ml == 0) return 1;
    if (*op + 2 > cap) return 0;
    dst[(*op)++] = (uint8_t)offset;
    dst[(*op)++] = (uint8_t)(offset >> 8);
    return mcode < 15 || lzLength(dst, cap, op, mcode - 15);
}

static size_t packChunk(uint8_t* dst, size_t cap, const uint8_t* src, size_t n) {
    static uint32_t table[1u << STV_LZ_HASH_BITS];
    size_t ip = 0, anchor = 0, op = 0;
    memset(table, 0xFF, sizeof(table));
    while (ip + 8 <= n) {
        uint32_t seq, h, ref;
        memcpy(&seq, src + ip, 4);
        h = (seq * 2654435761u) >> (32 - STV_LZ_HASH_BITS);
        ref = table[h];
        table[h] = (uint32_t)ip;
        if (ref != 0xFFFFFFFFu && ip - ref <= 0xFFFF && memcmp(src + ref, src + ip, 4) == 0) {
            size_t ml = 4;
            while (ip + ml < n && src[ref + ml] == src[ip + ml]) ml++;
            if (!lzSequence(dst, cap, &op, src + anchor, ip - anchor, ml, ip - ref)) return 0;
            ip += ml;
            anchor = ip;
        } else {
            ip++;
        }
    }
    if (!lzSequence(dst, cap, &op, src + anchor, n - anchor, 0, 0)) return 0;
    return op;
}

static void unpackChunk(uint8_t* dst, size_t n, const uint8_t* src, size_t packed) {
    size_t ip = 0, op = 0;
    while (ip < packed) {
        const uint8_t t = src[ip++];
        size_t lit = t >> 4, ml = (size_t)(t & 15) + 4, offset;
        uint8_t b;
        if (lit == 15) {
            do {
                b = src[ip++];
                lit += b;
            } while (b == 255 && ip < packed);
        }
        if (op + lit > n || ip + lit > packed) return;
        memcpy(dst + op, src + ip, lit);
        op += lit;
        ip += lit;
        if (ip >= packed) break;
        offset = (size_t)src[ip] | (size_t)src[ip + 1] << 8;
        ip += 2;
        if ((t & 15) == 15) {
            do {
                b = src[ip++];
                ml += b;
            } while (b == 255 && ip < packed);
        }
        if (offset == 0 || offset > op || op + ml > n) return;
        for (; ml != 0; ml--, op++) {
            dst[op] = dst[op - offset];
        }
    }
}

/* --- CRC32 & build fingerprint --- */

static u32 crc32Update(u32 crc, const void* data, size_t len) {
    const u8* p = (const u8*)data;
    crc = ~crc;
    for (size_t i = 0; i < len; i++) {
        crc ^= p[i];
        for (int k = 0; k < 8; k++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (u32)(-(s32)(crc & 1u)));
        }
    }
    return ~crc;
}

static u64 computeBuildFingerprint(void) {
    void* arenaBase = NULL;
    size_t arenaSize = 0;
    portHeadlessArena(&arenaBase, &arenaSize);
    u64 vals[10] = {
        (u64)(uintptr_t)&ttyd_main,
        (u64)(uintptr_t)__start_ttyd_snapd,
        (u64)(uintptr_t)__stop_ttyd_snapd,
        (u64)(uintptr_t)__start_ttyd_snapb,
        (u64)(uintptr_t)__stop_ttyd_snapb,
        (u64)(uintptr_t)arenaBase,
        (u64)arenaSize,
        (u64)(uintptr_t)portAramBase(),
        (u64)portSnapHeapBaseAddr(),
        (u64)portDtkSnapSize(),
    };
    u64 h = 14695981039346656037ULL;
    const u8* b = (const u8*)vals;
    for (size_t i = 0; i < sizeof(vals); i++) {
        h ^= b[i];
        h *= 1099511628211ULL;
    }
    const char* gid = PORT_GAME_ID;
    for (size_t i = 0; gid[i]; i++) {
        h ^= (u8)gid[i];
        h *= 1099511628211ULL;
    }
    return h;
}

/* --- On-disk format --- */

typedef struct StvSaveHeader {
    u32 magic;
    u32 version;
    u32 headerSize;
    u32 payloadCrc32;
    u64 payloadBytes;
    u64 buildFingerprint;
    u64 snapDataAddr, snapDataSize;
    u64 snapBssAddr, snapBssSize;
    u64 mem1Addr, mem1Size;
    u64 aramAddr, aramSize;
    u64 snapHeapAddr, snapHeapTop;
    char relName[16];
    u64 relFingerprint;
    u64 relDataAddr, relDataSize;
    u64 relBssAddr, relBssSize;
    s64 gameTime;
    s64 fastClock;
    u32 randState;
    u32 retraceCount;
    double audioDue;
    u64 arenaLo, arenaHi;
    u32 aramAllocTop, aramStackMax, aramStackCount;
    u32 viBlack;
    u64 aramStackAddr, viPreCb, viPostCb;
    u32 alarmsBytes;
    u32 dtkBytes;
    u32 dvdEntryCount;
    u32 bboxBytes;
    u32 gxStateBytes;
    u32 gxDlsBytes;
    u32 gxTexBytes;
    u32 regionCount;
    char info[96];
} StvSaveHeader;

static void setStatus(const char* toast, const char* fmt, ...) {
    char msg[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    fprintf(stdout, "[savestate] %s\n", msg);
    fflush(stdout);
    snprintf(sStatus, sizeof(sStatus), "%s", toast);
    sStatusTime = SDL_GetTicks();
}

static void stateDir(char* out, size_t cap) {
    snprintf(out, cap, "%s/savestates", portSettingsUserPath());
}

static void statePath(int slot, char* out, size_t cap) {
    char dir[1024];
    stateDir(dir, sizeof(dir));
    snprintf(out, cap, "%s/slot%d.pms", dir, slot + 1);
}

static int ensureStateDir(void) {
    char dir[1024];
    stateDir(dir, sizeof(dir));
    if (mkdir(dir, 0700) == 0 || errno == EEXIST) {
        return 1;
    }
    return 0;
}

static int discBusy(void) {
    int i;
    if (dvdq == NULL) return 0;
    for (i = 0; i < DVDEntryCount; i++) {
        if ((dvdq[i].status & DVDMGR_INUSE) && (dvdq[i].status & DVDMGR_READING) &&
            !(dvdq[i].status & DVDMGR_UNK_ERROR2)) {
            return 1;
        }
    }
    return 0;
}

static void drainIo(void) {
    for (int i = 0; i < 1000; i++) {
        portARQPoll();
        if (portARQPendingCount() == 0 && !discBusy()) {
            break;
        }
        SDL_Delay(1);
    }
}

static int allowed(int load, const char** why) {
    const s32 seq = (s32)seqGetSeq();
    if (!portThreadIsMain()) {
        *why = "not on main thread";
        return 0;
    }
    if (load) {
        if (seq != SEQ_GAME && seq != SEQ_BATTLE && seq != SEQ_GAME_OVER &&
            seq != SEQ_TITLE && seq != SEQ_LOAD) {
            *why = "invalid sequence for load";
            return 0;
        }
    } else {
        if (seq != SEQ_GAME && seq != SEQ_BATTLE) {
            *why = "only in field or battle";
            return 0;
        }
    }
    if (cardIsExec()) {
        *why = "memory card busy";
        return 0;
    }
    return 1;
}

typedef struct SnapReg {
    void* addr;
    size_t size;
} SnapReg;

static int collectRegions(SnapReg out[8], const StvSaveHeader* hdr) {
    int n = 0;
    out[n++] = (SnapReg){(void*)(uintptr_t)hdr->snapDataAddr, (size_t)hdr->snapDataSize};
    out[n++] = (SnapReg){(void*)(uintptr_t)hdr->snapBssAddr, (size_t)hdr->snapBssSize};
    if (hdr->relDataSize > 0) {
        out[n++] = (SnapReg){(void*)(uintptr_t)hdr->relDataAddr, (size_t)hdr->relDataSize};
    }
    if (hdr->relBssSize > 0) {
        out[n++] = (SnapReg){(void*)(uintptr_t)hdr->relBssAddr, (size_t)hdr->relBssSize};
    }
    out[n++] = (SnapReg){(void*)(uintptr_t)hdr->mem1Addr, (size_t)hdr->mem1Size};
    out[n++] = (SnapReg){(void*)(uintptr_t)hdr->aramAddr, (size_t)hdr->aramSize};
    out[n++] = (SnapReg){(void*)(uintptr_t)hdr->snapHeapAddr, (size_t)hdr->snapHeapTop};
    return n;
}

static int writeBlobStream(FILE* f, u32* crc, const void* buf, size_t len) {
    if (len == 0) return 1;
    if (fwrite(buf, 1, len, f) != len) return 0;
    *crc = crc32Update(*crc, buf, len);
    return 1;
}

static int saveSlot(int slot) {
    char path[1100], tmpPath[1120];
    StvSaveHeader hdr;
    SnapReg regs[8];
    void *arenaBase = NULL, *arenaLo = NULL, *arenaHi = NULL;
    void *heapBase = NULL;
    size_t arenaSize = 0, heapTop = 0;
    uintptr_t relDataAddr = 0, relBssAddr = 0;
    size_t relDataSize = 0, relBssSize = 0;
    u64 relFp = 0;
    u32 aramTop = 0, *aramStack = NULL, aramMax = 0, aramCnt = 0;
    BOOL viBlack = TRUE;
    VIRetraceCallback viPre = NULL, viPost = NULL;
    size_t bboxSz = 0, gxStateSz = 0, gxDlsSz = 0, gxTexSz = 0;
    size_t auxCap = 0;
    u8* auxBuf = NULL;
    u8* chunkBuf = NULL;
    FILE* f = NULL;
    u32 crc = 0;
    u64 payloadBytes = 0;
    const Uint32 t0 = SDL_GetTicks();

    if (!ensureStateDir()) {
        setStatus("SAVE ERR: DIR", "cannot create savestates dir");
        return 0;
    }

    memset(&hdr, 0, sizeof(hdr));
    hdr.magic = STV_SAVE_MAGIC;
    hdr.version = STV_SAVE_VERSION;
    hdr.headerSize = sizeof(hdr);
    hdr.buildFingerprint = computeBuildFingerprint();
    hdr.snapDataAddr = (u64)(uintptr_t)__start_ttyd_snapd;
    hdr.snapDataSize = (u64)(__stop_ttyd_snapd - __start_ttyd_snapd);
    hdr.snapBssAddr = (u64)(uintptr_t)__start_ttyd_snapb;
    hdr.snapBssSize = (u64)(__stop_ttyd_snapb - __start_ttyd_snapb);

    portHeadlessArena(&arenaBase, &arenaSize);
    hdr.mem1Addr = (u64)(uintptr_t)arenaBase;
    hdr.mem1Size = (u64)arenaSize;
    hdr.aramAddr = (u64)(uintptr_t)portAramBase();
    hdr.aramSize = (u64)ARGetSize();
    portSnapHeapExtent(&heapBase, &heapTop);
    hdr.snapHeapAddr = (u64)(uintptr_t)heapBase;
    hdr.snapHeapTop = (u64)heapTop;

    portRelSnapInfo(hdr.relName, &relDataAddr, &relDataSize, &relBssAddr, &relBssSize, &relFp);
    hdr.relFingerprint = relFp;
    hdr.relDataAddr = (u64)relDataAddr;
    hdr.relDataSize = (u64)relDataSize;
    hdr.relBssAddr = (u64)relBssAddr;
    hdr.relBssSize = (u64)relBssSize;

    hdr.gameTime = (s64)portGameClockPeek();
    hdr.fastClock = portFastClockGet();
    hdr.randState = portRandState();
    hdr.retraceCount = VIGetRetraceCount();
    hdr.audioDue = salPcPumpDue();

    portOsSnapArenaGet(&arenaLo, &arenaHi);
    hdr.arenaLo = (u64)(uintptr_t)arenaLo;
    hdr.arenaHi = (u64)(uintptr_t)arenaHi;
    portAramSnapGet(&aramTop, &aramStack, &aramMax, &aramCnt);
    hdr.aramAllocTop = aramTop;
    hdr.aramStackAddr = (u64)(uintptr_t)aramStack;
    hdr.aramStackMax = aramMax;
    hdr.aramStackCount = aramCnt;
    portVISnapGet(&viBlack, &viPre, &viPost);
    hdr.viBlack = (u32)(viBlack ? 1 : 0);
    hdr.viPreCb = (u64)(uintptr_t)viPre;
    hdr.viPostCb = (u64)(uintptr_t)viPost;

    hdr.alarmsBytes = (u32)portOsSnapAlarmsBytes();
    hdr.dtkBytes = (u32)portDtkSnapSize();
    hdr.dvdEntryCount = (u32)portDvdSnapEntryCount();
    portBboxSnapSize(&bboxSz);
    gxStateSz = stvGxSnapStateSize();
    gxDlsSz = stvGxSnapDlsSize();
    gxTexSz = stvGxTexSnapSize();
    hdr.bboxBytes = (u32)bboxSz;
    hdr.gxStateBytes = (u32)gxStateSz;
    hdr.gxDlsBytes = (u32)gxDlsSz;
    hdr.gxTexBytes = (u32)gxTexSz;

    {
        time_t now = time(NULL);
        struct tm tm;
        char when[16];
        localtime_r(&now, &tm);
        strftime(when, sizeof(when), "%H:%M:%S", &tm);
        snprintf(hdr.info, sizeof(hdr.info), "%s %s%.16s", when,
                 seqGetSeq() == SEQ_BATTLE ? "battle " : "",
                 gp != NULL ? gp->currentMapName : "?");
    }

    int nregs = collectRegions(regs, &hdr);
    hdr.regionCount = (u32)nregs;

    auxCap = hdr.alarmsBytes + hdr.dtkBytes + bboxSz + gxStateSz + gxDlsSz + gxTexSz + 4096;
    auxBuf = (u8*)malloc(auxCap);
    chunkBuf = (u8*)malloc(STV_CHUNK_SIZE);
    if (!auxBuf || !chunkBuf) {
        free(auxBuf);
        free(chunkBuf);
        setStatus("SAVE ERR: OOM", "out of memory saving slot %d", slot + 1);
        return 0;
    }

    statePath(slot, path, sizeof(path));
    snprintf(tmpPath, sizeof(tmpPath), "%s.tmp", path);
    f = fopen(tmpPath, "wb");
    if (!f) {
        free(auxBuf);
        free(chunkBuf);
        setStatus("SAVE ERR: OPEN", "cannot open %s for write", tmpPath);
        return 0;
    }

    if (fwrite(&hdr, 1, sizeof(hdr), f) != sizeof(hdr)) goto fail_io;

    /* 1. Alarms + DTK */
    portOsSnapAlarmsGet(auxBuf);
    if (!writeBlobStream(f, &crc, auxBuf, hdr.alarmsBytes)) goto fail_io;
    payloadBytes += hdr.alarmsBytes;

    portDtkSnapGet(auxBuf);
    if (!writeBlobStream(f, &crc, auxBuf, hdr.dtkBytes)) goto fail_io;
    payloadBytes += hdr.dtkBytes;

    /* 2. DVD entry path table */
    for (u32 i = 0; i < hdr.dvdEntryCount; i++) {
        const char* ep = portDvdSnapEntryPath((s32)i);
        u16 slen = ep ? (u16)strlen(ep) : 0;
        if (!writeBlobStream(f, &crc, &slen, sizeof(slen))) goto fail_io;
        if (slen > 0 && !writeBlobStream(f, &crc, ep, slen)) goto fail_io;
        payloadBytes += sizeof(slen) + slen;
    }

    /* 3. GX bbox, GX mirror state, GX built DLs, GX EFB/TLUT textures */
    if (!portBboxSnapWrite(auxBuf, auxCap)) goto fail_io;
    if (!writeBlobStream(f, &crc, auxBuf, bboxSz)) goto fail_io;
    payloadBytes += bboxSz;

    if (!stvGxSnapStateWrite(auxBuf, auxCap)) goto fail_io;
    if (!writeBlobStream(f, &crc, auxBuf, gxStateSz)) goto fail_io;
    payloadBytes += gxStateSz;

    if (!stvGxSnapDlsWrite(auxBuf, auxCap)) goto fail_io;
    if (!writeBlobStream(f, &crc, auxBuf, gxDlsSz)) goto fail_io;
    payloadBytes += gxDlsSz;

    if (!stvGxTexSnapWrite(auxBuf, auxCap)) goto fail_io;
    if (!writeBlobStream(f, &crc, auxBuf, gxTexSz)) goto fail_io;
    payloadBytes += gxTexSz;

    /* 4. Compressed memory regions */
    for (int i = 0; i < nregs; i++) {
        for (size_t off = 0; off < regs[i].size; off += STV_CHUNK_SIZE) {
            const size_t rawLen = regs[i].size - off < STV_CHUNK_SIZE ? regs[i].size - off : STV_CHUNK_SIZE;
            const uint8_t* src = (const uint8_t*)regs[i].addr + off;
            size_t packed = packChunk(chunkBuf, rawLen, src, rawLen);
            u32 chdr[2];
            if (packed >= rawLen) packed = 0;
            chdr[0] = (u32)rawLen;
            chdr[1] = (u32)packed;
            if (!writeBlobStream(f, &crc, chdr, sizeof(chdr))) goto fail_io;
            if (!writeBlobStream(f, &crc, packed ? chunkBuf : src, packed ? packed : rawLen)) goto fail_io;
            payloadBytes += sizeof(chdr) + (packed ? packed : rawLen);
        }
    }

    hdr.payloadCrc32 = crc;
    hdr.payloadBytes = payloadBytes;
    if (fseek(f, 0, SEEK_SET) != 0 || fwrite(&hdr, 1, sizeof(hdr), f) != sizeof(hdr) || fflush(f) != 0) {
        goto fail_io;
    }
    fsync(fileno(f));
    fclose(f);
    f = NULL;

    if (rename(tmpPath, path) != 0) {
        unlink(tmpPath);
        free(auxBuf);
        free(chunkBuf);
        setStatus("SAVE ERR: RENAME", "rename failed for slot %d", slot + 1);
        return 0;
    }

    free(auxBuf);
    free(chunkBuf);
    snprintf(sSlotInfo[slot], sizeof(sSlotInfo[slot]), "%s", hdr.info);
    sSlotKnown[slot] = 1;
    {
        size_t totalKiB = (sizeof(hdr) + (size_t)payloadBytes) >> 10;
        char toast[64];
        snprintf(toast, sizeof(toast), "SLOT %d SAVED", slot + 1);
        setStatus(toast, "Saved slot %d (%s, %zu KiB, %u ms)", slot + 1, hdr.info,
                  totalKiB, (unsigned)(SDL_GetTicks() - t0));
    }
    return 1;

fail_io:
    if (f) fclose(f);
    unlink(tmpPath);
    free(auxBuf);
    free(chunkBuf);
    setStatus("SAVE ERR: WRITE", "write error on slot %d", slot + 1);
    return 0;
}

static int verifyPayloadCrc(FILE* f, const StvSaveHeader* hdr, u8* scratch, size_t scratchSz) {
    u64 left = hdr->payloadBytes;
    u32 crc = 0;
    if (fseek(f, (long)sizeof(*hdr), SEEK_SET) != 0) return 0;
    while (left > 0) {
        size_t want = left < scratchSz ? (size_t)left : scratchSz;
        size_t got = fread(scratch, 1, want, f);
        if (got != want) return 0;
        crc = crc32Update(crc, scratch, got);
        left -= got;
    }
    return crc == hdr->payloadCrc32;
}

static int readExact(FILE* f, void* dst, size_t n) {
    return n == 0 || fread(dst, 1, n, f) == n;
}

static int loadSlot(int slot) {
    char path[1100];
    StvSaveHeader hdr;
    FILE* f = NULL;
    u8* scratch = NULL;
    char** dvdPaths = NULL;
    u8 *alarmsBuf = NULL, *dtkBuf = NULL, *bboxBuf = NULL, *gxStateBuf = NULL, *gxDlsBuf = NULL, *gxTexBuf = NULL;
    SnapReg regs[8];
    const Uint32 t0 = SDL_GetTicks();

    statePath(slot, path, sizeof(path));
    f = fopen(path, "rb");
    if (!f) {
        char toast[64];
        snprintf(toast, sizeof(toast), "SLOT %d EMPTY", slot + 1);
        setStatus(toast, "slot %d is empty", slot + 1);
        return 0;
    }
    if (fread(&hdr, 1, sizeof(hdr), f) != sizeof(hdr)) {
        fclose(f);
        setStatus("LOAD ERR: CORRUPT", "slot %d header truncated", slot + 1);
        return 0;
    }
    if (hdr.magic != STV_SAVE_MAGIC || hdr.version != STV_SAVE_VERSION || hdr.headerSize != sizeof(hdr)) {
        fclose(f);
        setStatus("LOAD ERR: FORMAT", "slot %d bad magic/version", slot + 1);
        return 0;
    }
    if (hdr.buildFingerprint != computeBuildFingerprint()) {
        fclose(f);
        setStatus("LOAD ERR: BUILD", "slot %d incompatible with this binary", slot + 1);
        return 0;
    }
    if (!portRelSnapVerifyFile(hdr.relName, hdr.relFingerprint,
                               (uintptr_t)hdr.relDataAddr, (size_t)hdr.relDataSize,
                               (uintptr_t)hdr.relBssAddr, (size_t)hdr.relBssSize)) {
        fclose(f);
        setStatus("LOAD ERR: REL", "slot %d REL mismatch (%s)", slot + 1, hdr.relName[0] ? hdr.relName : "none");
        return 0;
    }
    if (hdr.alarmsBytes != portOsSnapAlarmsBytes() || hdr.dtkBytes != portDtkSnapSize() ||
        hdr.gxStateBytes != stvGxSnapStateSize() || hdr.dvdEntryCount > 8192) {
        fclose(f);
        setStatus("LOAD ERR: SIZE", "slot %d struct size mismatch", slot + 1);
        return 0;
    }

    scratch = (u8*)malloc(STV_CHUNK_SIZE);
    if (!scratch || !verifyPayloadCrc(f, &hdr, scratch, STV_CHUNK_SIZE)) {
        free(scratch);
        fclose(f);
        setStatus("LOAD ERR: CRC", "slot %d checksum failed or truncated", slot + 1);
        return 0;
    }

    /* Pre-read auxiliary host tables into temporary buffers before touching live game memory. */
    if (fseek(f, (long)sizeof(hdr), SEEK_SET) != 0) goto fail_preflight;

    alarmsBuf = (u8*)malloc(hdr.alarmsBytes);
    dtkBuf = (u8*)malloc(hdr.dtkBytes);
    if (!alarmsBuf || !dtkBuf || !readExact(f, alarmsBuf, hdr.alarmsBytes) || !readExact(f, dtkBuf, hdr.dtkBytes)) {
        goto fail_preflight;
    }

    if (hdr.dvdEntryCount > 0) {
        dvdPaths = (char**)calloc(hdr.dvdEntryCount, sizeof(char*));
        if (!dvdPaths) goto fail_preflight;
        for (u32 i = 0; i < hdr.dvdEntryCount; i++) {
            u16 slen = 0;
            if (!readExact(f, &slen, sizeof(slen)) || slen >= 512) goto fail_preflight;
            dvdPaths[i] = (char*)malloc((size_t)slen + 1);
            if (!dvdPaths[i] || !readExact(f, dvdPaths[i], slen)) goto fail_preflight;
            dvdPaths[i][slen] = '\0';
        }
    }

    bboxBuf = hdr.bboxBytes ? (u8*)malloc(hdr.bboxBytes) : NULL;
    gxStateBuf = hdr.gxStateBytes ? (u8*)malloc(hdr.gxStateBytes) : NULL;
    gxDlsBuf = hdr.gxDlsBytes ? (u8*)malloc(hdr.gxDlsBytes) : NULL;
    gxTexBuf = hdr.gxTexBytes ? (u8*)malloc(hdr.gxTexBytes) : NULL;
    if ((hdr.bboxBytes && !bboxBuf) || (hdr.gxStateBytes && !gxStateBuf) ||
        (hdr.gxDlsBytes && !gxDlsBuf) || (hdr.gxTexBytes && !gxTexBuf)) {
        goto fail_preflight;
    }
    if (!readExact(f, bboxBuf, hdr.bboxBytes) || !readExact(f, gxStateBuf, hdr.gxStateBytes) ||
        !readExact(f, gxDlsBuf, hdr.gxDlsBytes) || !readExact(f, gxTexBuf, hdr.gxTexBytes)) {
        goto fail_preflight;
    }

    if (!portSnapHeapCommit((size_t)hdr.snapHeapTop)) {
        setStatus("LOAD ERR: OOM", "cannot commit %zu bytes for snapheap", (size_t)hdr.snapHeapTop);
        goto fail_preflight_silent;
    }

    /* Point of commit: drain I/O, pause clock, load target REL without _epilog/_prolog, restore RAM. */
    drainIo();
    portPause();
    stvGxFlushBatch();
    glFinish();

    if (!portRelSnapPrepareLoad(hdr.relName)) {
        fprintf(stderr, "[savestate] FATAL: failed to map REL '%s' during load\n", hdr.relName);
        abort();
    }

    {
        int nregs = collectRegions(regs, &hdr);
        if ((u32)nregs != hdr.regionCount) {
            fprintf(stderr, "[savestate] FATAL: region count mismatch\n");
            abort();
        }
        for (int i = 0; i < nregs; i++) {
            for (size_t off = 0; off < regs[i].size;) {
                u32 chdr[2];
                if (!readExact(f, chdr, sizeof(chdr))) {
                    fprintf(stderr, "[savestate] FATAL: truncated region chunk\n");
                    abort();
                }
                u32 rawLen = chdr[0];
                u32 packed = chdr[1];
                if (rawLen == 0 || off + rawLen > regs[i].size || packed > STV_CHUNK_SIZE || rawLen > STV_CHUNK_SIZE) {
                    fprintf(stderr, "[savestate] FATAL: corrupt chunk hdr\n");
                    abort();
                }
                if (packed == 0) {
                    if (!readExact(f, (uint8_t*)regs[i].addr + off, rawLen)) abort();
                } else {
                    if (!readExact(f, scratch, packed)) abort();
                    unpackChunk((uint8_t*)regs[i].addr + off, rawLen, scratch, packed);
                }
                off += rawLen;
            }
        }
    }

    portSnapHeapRestored();
    portOsSnapArenaSet((void*)(uintptr_t)hdr.arenaLo, (void*)(uintptr_t)hdr.arenaHi);
    {
        u32* stk = NULL;
        memcpy(&stk, &hdr.aramStackAddr, sizeof(stk));
        portAramSnapSet(hdr.aramAllocTop, stk, hdr.aramStackMax, hdr.aramStackCount);
    }
    portOsSnapAlarmsSet(alarmsBuf);
    portDtkSnapSet(dtkBuf, hdr.dtkBytes);
    portDvdSnapRestoreEntries((const char* const*)dvdPaths, (s32)hdr.dvdEntryCount);
    portBboxSnapRead(bboxBuf, hdr.bboxBytes);
    stvGxSnapStateRead(gxStateBuf, hdr.gxStateBytes);
    stvGxSnapDlsRead(gxDlsBuf, hdr.gxDlsBytes);
    stvGxOnStateLoad();
    stvGxTexSnapRead(gxTexBuf, hdr.gxTexBytes);
    portGxStateResyncStv();

    portClockSetGame(hdr.gameTime);
    portFastClockSet(hdr.fastClock);
    portRandSetState(hdr.randState);
    portVISetRetraceCount(hdr.retraceCount);
    {
        VIRetraceCallback preCb = NULL, postCb = NULL;
        memcpy(&preCb, &hdr.viPreCb, sizeof(preCb));
        memcpy(&postCb, &hdr.viPostCb, sizeof(postCb));
        portVISnapSet(hdr.viBlack ? TRUE : FALSE, preCb, postCb);
    }
    portVIResetPacing();
    salPcSetPumpDue(hdr.audioDue);
    stvAudioOnStateLoad();
    portBatteryOnStateLoad();

    portResume();

    snprintf(sSlotInfo[slot], sizeof(sSlotInfo[slot]), "%s", hdr.info);
    sSlotKnown[slot] = 1;

    if (dvdPaths) {
        for (u32 i = 0; i < hdr.dvdEntryCount; i++) free(dvdPaths[i]);
        free(dvdPaths);
    }
    free(alarmsBuf);
    free(dtkBuf);
    free(bboxBuf);
    free(gxStateBuf);
    free(gxDlsBuf);
    free(gxTexBuf);
    free(scratch);
    fclose(f);

    {
        char toast[64];
        snprintf(toast, sizeof(toast), "SLOT %d LOADED", slot + 1);
        setStatus(toast, "Loaded slot %d (%s, %u ms)", slot + 1, hdr.info, (unsigned)(SDL_GetTicks() - t0));
    }
    return 1;

fail_preflight:
    setStatus("LOAD ERR: READ", "failed reading slot %d", slot + 1);
fail_preflight_silent:
    if (dvdPaths) {
        for (u32 i = 0; i < hdr.dvdEntryCount; i++) free(dvdPaths[i]);
        free(dvdPaths);
    }
    free(alarmsBuf);
    free(dtkBuf);
    free(bboxBuf);
    free(gxStateBuf);
    free(gxDlsBuf);
    free(gxTexBuf);
    free(scratch);
    if (f) fclose(f);
    return 0;
}

/* --- Public savestate.h API --- */

const char* portSaveStateLabel(int slot) {
    return slot >= 0 && slot < PORT_SAVE_STATE_SLOTS ? sLabels[slot] : "";
}

void portSaveStateSetLabel(int slot, const char* label) {
    if (slot >= 0 && slot < PORT_SAVE_STATE_SLOTS) {
        snprintf(sLabels[slot], sizeof(sLabels[slot]), "%s", label);
    }
}

void portSaveStateRequest(int slot, int load) {
    if (slot < 0 || slot >= STV_SAVE_SLOTS) {
        return;
    }
    if (load && !portSaveStateHas(slot)) {
        char toast[64];
        snprintf(toast, sizeof(toast), "SLOT %d EMPTY", slot + 1);
        setStatus(toast, "slot %d is empty", slot + 1);
        return;
    }
    sRequestSlot = slot;
    sRequestLoad = load ? 1 : 0;
}

void portSaveStateFrame(void) {
    static int sTestParsed = 0;
    static int sSaveFrame = -1, sSaveSlot = 0, sSaveDone = 0;
    static int sLoadFrame = -1, sLoadSlot = 0, sLoadDone = 0;
    const char* why = "";
    int slot, isLoad;
    u32 frame = VIGetRetraceCount();

    if (!sTestParsed) {
        sTestParsed = 1;
        const char* st = getenv("TTYD_STATE_TEST");
        if (st) {
            sscanf(st, "%d:%d", &sSaveFrame, &sLoadFrame);
        }
        const char* sv = getenv("TTYD_STV_SAVE_TEST");
        if (sv) {
            sscanf(sv, "%d:%d", &sSaveFrame, &sSaveSlot);
        }
        const char* ld = getenv("TTYD_STV_LOAD_TEST");
        if (ld) {
            sscanf(ld, "%d:%d", &sLoadFrame, &sLoadSlot);
        }
    }
    if (!sSaveDone && sSaveFrame >= 0 && (int)frame >= sSaveFrame) {
        sSaveDone = 1;
        portSaveStateRequest(sSaveSlot, 0);
    } else if (!sLoadDone && sLoadFrame >= 0 && (int)frame >= sLoadFrame) {
        sLoadDone = 1;
        portSaveStateRequest(sLoadSlot, 1);
    }

    slot = sRequestSlot;
    if (slot < 0) {
        return;
    }
    {
        static int sWaited;
        if (discBusy() && sWaited++ < 300) {
            return;
        }
        sWaited = 0;
    }
    isLoad = sRequestLoad;
    sRequestSlot = -1;

    if (!allowed(isLoad, &why)) {
        setStatus(isLoad ? "LOAD BLOCKED" : "SAVE BLOCKED", "blocked: %s", why);
        return;
    }

    if (isLoad) {
        loadSlot(slot);
    } else {
        drainIo();
        portPause();
        stvGxFlushBatch();
        glFinish();
        saveSlot(slot);
        portResume();
    }
}

int portSaveStateSupported(void) {
    return 1;
}

int portSaveStateHas(int slot) {
    char path[1100];
    struct stat st;
    if (slot < 0 || slot >= STV_SAVE_SLOTS) return 0;
    statePath(slot, path, sizeof(path));
    return stat(path, &st) == 0 && S_ISREG(st.st_mode) && (size_t)st.st_size > sizeof(StvSaveHeader);
}

const char* portSaveStateInfo(int slot) {
    if (slot < 0 || slot >= STV_SAVE_SLOTS || !portSaveStateHas(slot)) {
        return NULL;
    }
    if (!sSlotKnown[slot]) {
        char path[1100];
        StvSaveHeader hdr;
        FILE* f;
        statePath(slot, path, sizeof(path));
        f = fopen(path, "rb");
        if (f && fread(&hdr, 1, sizeof(hdr), f) == sizeof(hdr) && hdr.magic == STV_SAVE_MAGIC) {
            snprintf(sSlotInfo[slot], sizeof(sSlotInfo[slot]), "%s", hdr.info);
            sSlotKnown[slot] = 1;
        }
        if (f) fclose(f);
    }
    return sSlotKnown[slot] ? sSlotInfo[slot] : "saved";
}

const char* portSaveStateStatus(void) {
    return sStatus[0] != '\0' && (SDL_GetTicks() - sStatusTime) < 3000u ? sStatus : NULL;
}

void portSaveStateNotice(const char* text) {
    snprintf(sStatus, sizeof(sStatus), "%s", text ? text : "");
    sStatusTime = SDL_GetTicks();
}
