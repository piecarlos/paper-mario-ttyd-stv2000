#ifndef STV_INTERNAL_H
#define STV_INTERNAL_H

#include <dolphin.h>
#include <dolphin/gx.h>
#include <GLES2/gl2.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

extern int g_stvProfileGx;
extern u64 g_stvProfFlushNs, g_stvProfTexNs, g_stvProfCtexNs;
extern u64 g_stvProfSetNs, g_stvProfDlNs, g_stvProfVtxNs, g_stvProfReplayNs, g_stvProfBboxNs;
extern u32 g_stvProfTexCalls, g_stvProfTlutHashCalls, g_stvProfCtexCalls;
extern u32 g_stvProfSetCalls, g_stvProfReplayDraws, g_stvProfBboxDraws;
u64 stvProfClockNs(void);

/* EFB native resolution (TTYD uses 608x480 or 640x480) */
#define STV_EFB_W 640
#define STV_EFB_H 480

/* stv_sdl2.c */
void stvEnsureInit(void);
void stvBindEfb(void);
void stvClearEfb(float r, float g, float b, float a, float depth, int clear_color, int clear_depth);
void stvPresentEfb(void);
void stvGetEfbSize(int* w, int* h);
void stvSetDispSize(int w, int h);
void stvAudioInit(void);
void stvAudioPush(const s16* frames, int num_frames);
int stvAudioQueuedBytes(void);
void stvAudioShutdown(void);
void stvAudioOnStateLoad(void);

/* stv_gx_tex.c */
void stvGxTexInit(void);
void stvGxTexShutdown(void);
void stvGxTexOnStateLoad(void);
size_t stvGxTexSnapSize(void);
int stvGxTexSnapWrite(u8* dst, size_t cap);
int stvGxTexSnapRead(const u8* src, size_t len);
GLuint stvGxGetBoundTex(int unit, int* out_is_efb);
void stvGxCopyTexExecute(void* dest, GXBool clear, u16 left, u16 top, u16 wd, u16 ht, u32 fmt);
void stvGxAliasCopyTex(const void* src, const void* dest);
void stvGxForgetMemory(const void* lo, const void* hi);
void stvGxMoveMemory(const void* from, const void* to, unsigned int size);

/* stv_gx.c */
void stvGxInit(void);
void stvGxOnStateLoad(void);
size_t stvGxSnapStateSize(void);
int stvGxSnapStateWrite(u8* dst, size_t cap);
int stvGxSnapStateRead(const u8* src, size_t len);
size_t stvGxSnapDlsSize(void);
int stvGxSnapDlsWrite(u8* dst, size_t cap);
int stvGxSnapDlsRead(const u8* src, size_t len);
void stvGxFlush(void);
void stvGxFlushBatch(void);
void stvGxInvalidateGl(void);
void stvGxMarkTexDirty(void);
int stvGxIsRecordingDL(void);
void stvGxRecordTexObj(const GXTexObj* obj, GXTexMapID id);
void stvGxRecordTlut(const GXTlutObj* obj, u32 name);
void stvGxSetVtxDesc(GXAttr attr, GXAttrType type);
void stvGxClearVtxDesc(void);
void stvGxSetVtxAttrFmt(GXVtxFmt fmt, GXAttr attr, GXCompCnt cnt, GXCompType type, u8 frac);
void stvGxSetArray(GXAttr attr, const void* data, u8 stride);
void stvGxLoadPosMtxImm(const f32 mtx[3][4], u32 id);
void stvGxSetCurrentMtx(u32 id);
void stvGxSetProjection(const f32 p[6], int ortho);
void stvGxSetViewport(f32 left, f32 top, f32 wd, f32 ht, f32 nearz, f32 farz);
void stvGxSetScissor(u32 left, u32 top, u32 wd, u32 ht);
void stvGxBegin(GXPrimitive prim, GXVtxFmt vtxfmt, u16 nverts);
void stvGxDrawImmediateSlots(const PPCWGPipe* slots, u32 nslots, GXPrimitive prim, GXVtxFmt fmt, u16 count,
                             const u8* desc, const void* vat_opaque);
void stvGxCallDiscDL(const u8* data, u32 nbytes);
void stvGxReplayDL(u32 id);
void stvGxBeginDL(void);
void stvGxRecordDraw(GXPrimitive prim, GXVtxFmt fmt, u16 count, u32 start_slot, u32 end_slot);
void stvGxEndDL(u32 id, const PPCWGPipe* slots, u32 total_slots);

#ifdef __cplusplus
}
#endif

#endif
