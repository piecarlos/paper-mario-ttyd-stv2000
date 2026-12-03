#include "stv_internal.h"
#include "port/gx_pc.h"
#include "port/gx_arrays.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#define MAX_PNMTX 10
#define MAX_TEXMTX 10
#define MAX_VERTS 65536
#define MAX_TEV_STAGES 4
#define NUM_ATTR 21

typedef struct {
    u8 cnt, type, frac;
} StvAttrFmt;

typedef struct {
    float pos[3];
    s8 nrm[4];
    u8 col0[4];
    float uv0[2];
    float uv1[2];
} StvVertex;
_Static_assert(sizeof(StvVertex) == 36, "StvVertex must be 36 bytes");

static inline void pack_nrm_s8(s8 dst[4], float x, float y, float z) {
    int ix = (int)(x * 127.0f);
    int iy = (int)(y * 127.0f);
    int iz = (int)(z * 127.0f);
    dst[0] = (s8)(ix > 127 ? 127 : (ix < -127 ? -127 : ix));
    dst[1] = (s8)(iy > 127 ? 127 : (iy < -127 ? -127 : iy));
    dst[2] = (s8)(iz > 127 ? 127 : (iz < -127 ? -127 : iz));
    dst[3] = 0;
}

typedef struct {
    int color_a, color_b, color_c, color_d;
    int alpha_a, alpha_b, alpha_c, alpha_d;
    int color_op, color_bias, color_scale, color_clamp, color_out;
    int alpha_op, alpha_bias, alpha_scale, alpha_clamp, alpha_out;
    int tex_coord, tex_map, color_chan;
    int k_color_sel, k_alpha_sel;
    int ras_swap, tex_swap;
} StvTevStage;

typedef struct {
    int r, g, b, a;
} StvSwapTable;

typedef struct {
    float pos[3];
    float dir[3];
    float color[4];
} StvLight;

float g_stvClearColor[4] = {0.0f, 0.0f, 0.0f, 1.0f};
float g_stvClearDepth = 1.0f;

static u8 sVtxDesc[NUM_ATTR];
static StvAttrFmt sVat[GX_MAX_VTXFMT][NUM_ATTR];
static struct {
    const u8* data;
    u32 size, stride;
    int le;
} sArrays[NUM_ATTR];

static float sProj[4][4];
static int sProjType = GX_PERSPECTIVE;
static float sPosMtx[MAX_PNMTX][3][4];
static float sNrmMtx[MAX_PNMTX][3][3];
static float sTexMtx[MAX_TEXMTX][3][4];
static u32 sCurMtx = 0;

static float sVp[6] = {0.0f, 0.0f, 640.0f, 480.0f, 0.0f, 1.0f};
static int sScissor[4] = {0, 0, 640, 480};

static int sNumTevStages = 1;
static StvTevStage sTev[16];
static float sTevColor[4][4];
static float sKColor[4][4];
static StvSwapTable sSwapTable[4];

static int sNumTexGens = 0;
static int sTexGenSrc[8];
static int sTexGenMtx[8];

static int sNumChans = 1;
static float sAmbColor[2][4];
static float sMatColor[2][4];
static int sChanEnable[4];
static int sChanAmbSrc[4];
static int sChanMatSrc[4];
static int sChanLightMask[4];
static StvLight sLights[8];

static int sBlendMode = GX_BM_NONE;
static int sBlendSrc = GX_BL_ONE;
static int sBlendDst = GX_BL_ZERO;
static int sZCompEnable = 1;
static int sZCompFunc = GX_LEQUAL;
static int sZUpdateEnable = 1;
static int sColorUpdate = 1;
static int sAlphaUpdate = 1;
static int sCullMode = GX_CULL_NONE;

static int sAlphaComp0 = GX_ALWAYS;
static int sAlphaRef0 = 0;
static int sAlphaOp = GX_AOP_AND;
static int sAlphaComp1 = GX_ALWAYS;
static int sAlphaRef1 = 0;

static int sFogType = GX_FOG_NONE;
static float sFogStart = 0.0f, sFogEnd = 1.0f;
static float sFogColor[4] = {0.0f, 0.0f, 0.0f, 0.0f};

static u16 sTexCopySrc[4] = {0, 0, 640, 480};
static u16 sTexCopyDst[2] = {640, 480};
static u32 sTexCopyFmt = GX_TF_RGBA8;

static GLuint sVertShader = 0;
static GLuint sVertShaderCpu = 0;
static GLuint sVbo = 0;
static GLuint sEbo = 0;
static int sClientArrays = 0;
static StvVertex sVerts[MAX_VERTS];
static GLushort sQuadIdx[(MAX_VERTS / 4) * 6];
static int sGxInited = 0;

enum {
    GEN_PROJ = 0,
    GEN_TEXGEN,
    GEN_TEV,
    GEN_LIGHT,
    GEN_ALPHA,
    GEN_FOG,
    GEN_TEXFLIP,
    GEN_COUNT
};
static u32 sStateGen[GEN_COUNT];

/* Cached uniform locations per shader variant */
typedef struct {
    GLint proj, mv, nrm_mtx;
    GLint texmtx_en[2], texmtx_r0[2], texmtx_r1[2], texgen_src[2];
    GLint tex_flip;
    GLint tev_prev, tev_reg0, tev_reg1, tev_reg2;
    GLint kcolor, swap_table;
    GLint tev_cin[MAX_TEV_STAGES], tev_ain[MAX_TEV_STAGES];
    GLint tev_op[MAX_TEV_STAGES], tev_bsc[MAX_TEV_STAGES], tev_out[MAX_TEV_STAGES];
    GLint tev_ksel[MAX_TEV_STAGES], tev_swap[MAX_TEV_STAGES];
    GLint tev_tc_src[MAX_TEV_STAGES], tev_use_tex[MAX_TEV_STAGES];
    GLint tex[3];
    GLint mat_col, amb_col, mat_src, amb_src, alpha_light_en, alpha_mat_src;
    GLint light_mask, light_pos[8], light_col[8];
    GLint alpha_comp0, alpha_ref0, alpha_op, alpha_comp1, alpha_ref1;
    GLint fog_type, fog_start, fog_end, fog_color;
} StvLoc;

#define MAX_SHADER_VARIANTS 256
typedef struct {
    u64 hash;
    GLuint prog;
    StvLoc loc;
    u32 lastGen[GEN_COUNT];
} StvProg;
static StvProg sProgs[MAX_SHADER_VARIANTS];
static u64 sCurKey = 0xFFFFFFFFFFFFFFFFULL;
static StvProg* sCurProg = NULL;
static int sNumProgsBuilt = 0;
u32 g_stvFrameCount = 1;
static int sProfileGx;
int g_stvProfileGx = 0;
static u64 sGxStateNs, sGxSubmitNs;
u64 g_stvProfFlushNs, g_stvProfTexNs, g_stvProfCtexNs;
u64 g_stvProfSetNs, g_stvProfDlNs, g_stvProfVtxNs, g_stvProfReplayNs, g_stvProfBboxNs;
u32 g_stvProfTexCalls, g_stvProfTlutHashCalls, g_stvProfCtexCalls;
u32 g_stvProfSetCalls, g_stvProfReplayDraws, g_stvProfBboxDraws;
static u64 stvClockNs(clockid_t clock);
u64 stvProfClockNs(void) { return stvClockNs(CLOCK_MONOTONIC); }

static const char* kVertSrc =
    "#version 100\n"
    "precision highp float;\n"
    "attribute vec3 a_pos;\n"
    "attribute vec3 a_nrm;\n"
    "attribute vec4 a_col0;\n"
    "attribute vec2 a_uv0;\n"
    "attribute vec2 a_uv1;\n"
    "uniform mat4 u_proj;\n"
    "uniform mat4 u_mv;\n"
    "uniform mat3 u_nrm_mtx;\n"
    "uniform int u_texmtx_en0;\n"
    "uniform vec4 u_texmtx_r0_0;\n"
    "uniform vec4 u_texmtx_r1_0;\n"
    "uniform int u_texgen_src0;\n"
    "uniform int u_texmtx_en1;\n"
    "uniform vec4 u_texmtx_r0_1;\n"
    "uniform vec4 u_texmtx_r1_1;\n"
    "uniform int u_texgen_src1;\n"
    "uniform vec2 u_tex_flip;\n"
    "varying vec4 v_col;\n"
    "varying vec2 v_uv0;\n"
    "varying vec2 v_uv1;\n"
    "varying vec3 v_nrm;\n"
    "varying float v_fogz;\n"
    "void main() {\n"
    "    vec4 eyePos = u_mv * vec4(a_pos, 1.0);\n"
    "    vec4 clip = u_proj * eyePos;\n"
    "    /* GX NDC Z is [-1, 0]; remap to GL NDC [-1, 1] */\n"
    "    clip.z = 2.0 * clip.z + clip.w;\n"
    "    gl_Position = clip;\n"
    "    v_fogz = -eyePos.z;\n"
    "    v_col = a_col0;\n"
    "    float nlen = length(a_nrm);\n"
    "    vec3 n = nlen > 0.0001 ? normalize(u_nrm_mtx * a_nrm) : vec3(0.0, 0.0, 1.0);\n"
    "    v_nrm = n;\n"
    "    vec4 tc0 = (u_texgen_src0 == 1) ? vec4(n, 1.0) : ((u_texgen_src0 == 0) ? vec4(a_pos, 1.0) : ((u_texgen_src0 == 5) ? vec4(a_uv1, 0.0, 1.0) : vec4(a_uv0, 0.0, 1.0)));\n"
    "    v_uv0 = (u_texmtx_en0 != 0) ? vec2(dot(u_texmtx_r0_0, tc0), dot(u_texmtx_r1_0, tc0)) : tc0.xy;\n"
    "    if (u_tex_flip.x > 0.5) v_uv0.y = 1.0 - v_uv0.y;\n"
    "    vec4 tc1 = (u_texgen_src1 == 1) ? vec4(n, 1.0) : ((u_texgen_src1 == 0) ? vec4(a_pos, 1.0) : ((u_texgen_src1 == 4) ? vec4(a_uv0, 0.0, 1.0) : vec4(a_uv1, 0.0, 1.0)));\n"
    "    v_uv1 = (u_texmtx_en1 != 0) ? vec2(dot(u_texmtx_r0_1, tc1), dot(u_texmtx_r1_1, tc1)) : tc1.xy;\n"
    "    if (u_tex_flip.y > 0.5) v_uv1.y = 1.0 - v_uv1.y;\n"
    "}\n";

static const char* kVertSrcCpu =
    "#version 100\n"
    "precision highp float;\n"
    "attribute vec3 a_pos;\n"
    "attribute vec3 a_nrm;\n"
    "attribute vec4 a_col0;\n"
    "attribute vec2 a_uv0;\n"
    "attribute vec2 a_uv1;\n"
    "uniform mat4 u_proj;\n"
    "uniform int u_texmtx_en0;\n"
    "uniform vec4 u_texmtx_r0_0;\n"
    "uniform vec4 u_texmtx_r1_0;\n"
    "uniform int u_texgen_src0;\n"
    "uniform int u_texmtx_en1;\n"
    "uniform vec4 u_texmtx_r0_1;\n"
    "uniform vec4 u_texmtx_r1_1;\n"
    "uniform int u_texgen_src1;\n"
    "uniform vec2 u_tex_flip;\n"
    "varying vec4 v_col;\n"
    "varying vec2 v_uv0;\n"
    "varying vec2 v_uv1;\n"
    "varying vec3 v_nrm;\n"
    "varying float v_fogz;\n"
    "void main() {\n"
    "    vec4 clip = u_proj * vec4(a_pos, 1.0);\n"
    "    clip.z = 2.0 * clip.z + clip.w;\n"
    "    gl_Position = clip;\n"
    "    v_fogz = -a_pos.z;\n"
    "    v_col = a_col0;\n"
    "    v_nrm = a_nrm;\n"
    "    vec4 tc0 = (u_texgen_src0 == 5) ? vec4(a_uv1, 0.0, 1.0) : vec4(a_uv0, 0.0, 1.0);\n"
    "    v_uv0 = (u_texmtx_en0 != 0) ? vec2(dot(u_texmtx_r0_0, tc0), dot(u_texmtx_r1_0, tc0)) : tc0.xy;\n"
    "    if (u_tex_flip.x > 0.5) v_uv0.y = 1.0 - v_uv0.y;\n"
    "    vec4 tc1 = (u_texgen_src1 == 4) ? vec4(a_uv0, 0.0, 1.0) : vec4(a_uv1, 0.0, 1.0);\n"
    "    v_uv1 = (u_texmtx_en1 != 0) ? vec2(dot(u_texmtx_r0_1, tc1), dot(u_texmtx_r1_1, tc1)) : tc1.xy;\n"
    "    if (u_tex_flip.y > 0.5) v_uv1.y = 1.0 - v_uv1.y;\n"
    "}\n";

static const char* kFragCommon =
    "#version 100\n"
    "precision mediump float;\n"
    "varying vec4 v_col;\n"
    "varying vec2 v_uv0;\n"
    "varying vec2 v_uv1;\n"
    "varying vec3 v_nrm;\n"
    "varying float v_fogz;\n"
    "uniform vec4 u_tev_prev;\n"
    "uniform vec4 u_tev_reg0;\n"
    "uniform vec4 u_tev_reg1;\n"
    "uniform vec4 u_tev_reg2;\n"
    "uniform vec4 u_kcolor[4];\n"
    "uniform ivec4 u_swap_table[4];\n"
    "uniform ivec4 u_tev0_cin, u_tev0_ain, u_tev0_bsc, u_tev0_out;\n"
    "uniform ivec4 u_tev1_cin, u_tev1_ain, u_tev1_bsc, u_tev1_out;\n"
    "uniform ivec4 u_tev2_cin, u_tev2_ain, u_tev2_bsc, u_tev2_out;\n"
    "uniform ivec4 u_tev3_cin, u_tev3_ain, u_tev3_bsc, u_tev3_out;\n"
    "uniform ivec2 u_tev0_op, u_tev0_ksel, u_tev0_swap;\n"
    "uniform ivec2 u_tev1_op, u_tev1_ksel, u_tev1_swap;\n"
    "uniform ivec2 u_tev2_op, u_tev2_ksel, u_tev2_swap;\n"
    "uniform ivec2 u_tev3_op, u_tev3_ksel, u_tev3_swap;\n"
    "uniform int u_tev0_tc, u_tev1_tc, u_tev2_tc, u_tev3_tc;\n"
    "uniform int u_use_tex0, u_use_tex1, u_use_tex2, u_use_tex3;\n"
    "uniform sampler2D u_tex0, u_tex1, u_tex2;\n"
    "uniform int u_mat_src, u_amb_src, u_alpha_light_en, u_alpha_mat_src;\n"
    "uniform vec4 u_mat_col, u_amb_col;\n"
    "uniform int u_light_mask;\n"
    "uniform vec3 u_light_pos[8];\n"
    "uniform vec4 u_light_col[8];\n"
    "uniform int u_alpha_comp0, u_alpha_ref0, u_alpha_op, u_alpha_comp1, u_alpha_ref1;\n"
    "uniform int u_fog_type;\n"
    "uniform float u_fog_start, u_fog_end;\n"
    "uniform vec4 u_fog_color;\n"
    "\n"
    "float pickCh(vec4 v, int c) {\n"
    "    if (c == 0) return v.r;\n"
    "    if (c == 1) return v.g;\n"
    "    if (c == 2) return v.b;\n"
    "    return v.a;\n"
    "}\n"
    "vec4 applySwap(vec4 v, ivec4 sw) {\n"
    "    return vec4(pickCh(v, sw.x), pickCh(v, sw.y), pickCh(v, sw.z), pickCh(v, sw.w));\n"
    "}\n"
    "vec4 getKColor(int ki) {\n"
    "    if (ki == 0) return u_kcolor[0];\n"
    "    if (ki == 1) return u_kcolor[1];\n"
    "    if (ki == 2) return u_kcolor[2];\n"
    "    return u_kcolor[3];\n"
    "}\n"
    "vec3 getKonstC(int sel) {\n"
    "    if (sel <= 7) return vec3(float(8 - sel) / 8.0);\n"
    "    if (sel <= 11) return vec3(0.0);\n"
    "    if (sel == 12) return u_kcolor[0].rgb;\n"
    "    if (sel == 13) return u_kcolor[1].rgb;\n"
    "    if (sel == 14) return u_kcolor[2].rgb;\n"
    "    if (sel == 15) return u_kcolor[3].rgb;\n"
    "    int s = sel - 16;\n"
    "    int ch = s / 4;\n"
    "    int ki = s - ch * 4;\n"
    "    return vec3(pickCh(getKColor(ki), ch));\n"
    "}\n"
    "float getKonstA(int sel) {\n"
    "    if (sel <= 7) return float(8 - sel) / 8.0;\n"
    "    if (sel <= 15) return 0.0;\n"
    "    int s = sel - 16;\n"
    "    int ch = s / 4;\n"
    "    int ki = s - ch * 4;\n"
    "    return pickCh(getKColor(ki), ch);\n"
    "}\n"
    "vec3 getTevC(int id, vec4 prev, vec4 tex, vec4 ras, vec4 r0, vec4 r1, vec4 r2, vec3 kc) {\n"
    "    if (id == 0) return prev.rgb;\n"
    "    if (id == 1) return vec3(prev.a);\n"
    "    if (id == 2) return r0.rgb;\n"
    "    if (id == 3) return vec3(r0.a);\n"
    "    if (id == 4) return r1.rgb;\n"
    "    if (id == 5) return vec3(r1.a);\n"
    "    if (id == 6) return r2.rgb;\n"
    "    if (id == 7) return vec3(r2.a);\n"
    "    if (id == 8) return tex.rgb;\n"
    "    if (id == 9) return vec3(tex.a);\n"
    "    if (id == 10) return ras.rgb;\n"
    "    if (id == 11) return vec3(ras.a);\n"
    "    if (id == 12) return vec3(1.0);\n"
    "    if (id == 13) return vec3(0.5);\n"
    "    if (id == 14) return kc;\n"
    "    return vec3(0.0);\n"
    "}\n"
    "float getTevA(int id, float prev, float tex, float ras, float r0, float r1, float r2, float ka) {\n"
    "    if (id == 0) return prev;\n"
    "    if (id == 1) return r0;\n"
    "    if (id == 2) return r1;\n"
    "    if (id == 3) return r2;\n"
    "    if (id == 4) return tex;\n"
    "    if (id == 5) return ras;\n"
    "    if (id == 6) return ka;\n"
    "    return 0.0;\n"
    "}\n"
    "void runStage(ivec4 cin, ivec4 ain, ivec2 op, ivec4 bsc, ivec4 outc, ivec2 ksel, ivec2 sw,\n"
    "              vec4 tex, vec4 ras, inout vec4 prev, inout vec4 r0, inout vec4 r1, inout vec4 r2) {\n"
    "    ivec4 swR = (sw.x == 0) ? u_swap_table[0] : ((sw.x == 1) ? u_swap_table[1] : ((sw.x == 2) ? u_swap_table[2] : u_swap_table[3]));\n"
    "    ivec4 swT = (sw.y == 0) ? u_swap_table[0] : ((sw.y == 1) ? u_swap_table[1] : ((sw.y == 2) ? u_swap_table[2] : u_swap_table[3]));\n"
    "    vec4 sTex = applySwap(tex, swT);\n"
    "    vec4 sRas = applySwap(ras, swR);\n"
    "    vec3 kc = getKonstC(ksel.x);\n"
    "    float ka = getKonstA(ksel.y);\n"
    "    vec3 ca = getTevC(cin.x, prev, sTex, sRas, r0, r1, r2, kc);\n"
    "    vec3 cb = getTevC(cin.y, prev, sTex, sRas, r0, r1, r2, kc);\n"
    "    vec3 cc = getTevC(cin.z, prev, sTex, sRas, r0, r1, r2, kc);\n"
    "    vec3 cd = getTevC(cin.w, prev, sTex, sRas, r0, r1, r2, kc);\n"
    "    vec3 cRes = (op.x == 1) ? (cd - mix(ca, cb, cc)) : (cd + mix(ca, cb, cc));\n"
    "    float aa = getTevA(ain.x, prev.a, sTex.a, sRas.a, r0.a, r1.a, r2.a, ka);\n"
    "    float ab = getTevA(ain.y, prev.a, sTex.a, sRas.a, r0.a, r1.a, r2.a, ka);\n"
    "    float ac = getTevA(ain.z, prev.a, sTex.a, sRas.a, r0.a, r1.a, r2.a, ka);\n"
    "    float ad = getTevA(ain.w, prev.a, sTex.a, sRas.a, r0.a, r1.a, r2.a, ka);\n"
    "    float aRes = (op.y == 1) ? (ad - mix(aa, ab, ac)) : (ad + mix(aa, ab, ac));\n"
    "    if (bsc.x == 1) cRes += 0.5; else if (bsc.x == 2) cRes -= 0.5;\n"
    "    if (bsc.y == 1) cRes *= 2.0; else if (bsc.y == 2) cRes *= 4.0; else if (bsc.y == 3) cRes *= 0.5;\n"
    "    if (bsc.z == 1) aRes += 0.5; else if (bsc.z == 2) aRes -= 0.5;\n"
    "    if (bsc.w == 1) aRes *= 2.0; else if (bsc.w == 2) aRes *= 4.0; else if (bsc.w == 3) aRes *= 0.5;\n"
    "    vec3 rgb = (outc.x != 0) ? clamp(cRes, 0.0, 1.0) : cRes;\n"
    "    float a  = (outc.y != 0) ? clamp(aRes, 0.0, 1.0) : aRes;\n"
    "    if (outc.z == 0) prev.rgb = rgb; else if (outc.z == 1) r0.rgb = rgb; else if (outc.z == 2) r1.rgb = rgb; else r2.rgb = rgb;\n"
    "    if (outc.w == 0) prev.a = a; else if (outc.w == 1) r0.a = a; else if (outc.w == 2) r1.a = a; else r2.a = a;\n"
    "}\n";

static const char* kFragAlphaHelper =
    "bool alphaTest(int comp, float val, float ref) {\n"
    "    float eps = 0.5 / 255.0;\n"
    "    if (comp == 0) return false;\n"
    "    if (comp == 1) return val < ref;\n"
    "    if (comp == 2) return abs(val - ref) < eps;\n"
    "    if (comp == 3) return val <= ref;\n"
    "    if (comp == 4) return val > ref;\n"
    "    if (comp == 5) return abs(val - ref) >= eps;\n"
    "    if (comp == 6) return val >= ref;\n"
    "    return true;\n"
    "}\n";

static GLuint compileShader(GLenum type, const char* src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetShaderInfoLog(s, sizeof(log), NULL, log);
        fprintf(stderr, "STV GX shader error: %s\n", log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

static void cacheLocations(GLuint p, StvLoc* l) {
    char name[48];
    l->proj = glGetUniformLocation(p, "u_proj");
    l->mv = glGetUniformLocation(p, "u_mv");
    l->nrm_mtx = glGetUniformLocation(p, "u_nrm_mtx");
    l->texmtx_en[0] = glGetUniformLocation(p, "u_texmtx_en0");
    l->texmtx_r0[0] = glGetUniformLocation(p, "u_texmtx_r0_0");
    l->texmtx_r1[0] = glGetUniformLocation(p, "u_texmtx_r1_0");
    l->texgen_src[0] = glGetUniformLocation(p, "u_texgen_src0");
    l->texmtx_en[1] = glGetUniformLocation(p, "u_texmtx_en1");
    l->texmtx_r0[1] = glGetUniformLocation(p, "u_texmtx_r0_1");
    l->texmtx_r1[1] = glGetUniformLocation(p, "u_texmtx_r1_1");
    l->texgen_src[1] = glGetUniformLocation(p, "u_texgen_src1");
    l->tex_flip = glGetUniformLocation(p, "u_tex_flip");

    l->tev_prev = glGetUniformLocation(p, "u_tev_prev");
    l->tev_reg0 = glGetUniformLocation(p, "u_tev_reg0");
    l->tev_reg1 = glGetUniformLocation(p, "u_tev_reg1");
    l->tev_reg2 = glGetUniformLocation(p, "u_tev_reg2");
    l->kcolor = glGetUniformLocation(p, "u_kcolor");
    l->swap_table = glGetUniformLocation(p, "u_swap_table");
    for (int i = 0; i < MAX_TEV_STAGES; i++) {
        snprintf(name, sizeof(name), "u_tev%d_cin", i); l->tev_cin[i] = glGetUniformLocation(p, name);
        snprintf(name, sizeof(name), "u_tev%d_ain", i); l->tev_ain[i] = glGetUniformLocation(p, name);
        snprintf(name, sizeof(name), "u_tev%d_op", i); l->tev_op[i] = glGetUniformLocation(p, name);
        snprintf(name, sizeof(name), "u_tev%d_bsc", i); l->tev_bsc[i] = glGetUniformLocation(p, name);
        snprintf(name, sizeof(name), "u_tev%d_out", i); l->tev_out[i] = glGetUniformLocation(p, name);
        snprintf(name, sizeof(name), "u_tev%d_ksel", i); l->tev_ksel[i] = glGetUniformLocation(p, name);
        snprintf(name, sizeof(name), "u_tev%d_swap", i); l->tev_swap[i] = glGetUniformLocation(p, name);
        snprintf(name, sizeof(name), "u_tev%d_tc", i); l->tev_tc_src[i] = glGetUniformLocation(p, name);
        snprintf(name, sizeof(name), "u_use_tex%d", i); l->tev_use_tex[i] = glGetUniformLocation(p, name);
    }
    l->tex[0] = glGetUniformLocation(p, "u_tex0");
    l->tex[1] = glGetUniformLocation(p, "u_tex1");
    l->tex[2] = glGetUniformLocation(p, "u_tex2");

    l->mat_col = glGetUniformLocation(p, "u_mat_col");
    l->amb_col = glGetUniformLocation(p, "u_amb_col");
    l->mat_src = glGetUniformLocation(p, "u_mat_src");
    l->amb_src = glGetUniformLocation(p, "u_amb_src");
    l->alpha_light_en = glGetUniformLocation(p, "u_alpha_light_en");
    l->alpha_mat_src = glGetUniformLocation(p, "u_alpha_mat_src");
    l->light_mask = glGetUniformLocation(p, "u_light_mask");
    for (int i = 0; i < 8; i++) {
        snprintf(name, sizeof(name), "u_light_pos[%d]", i); l->light_pos[i] = glGetUniformLocation(p, name);
        snprintf(name, sizeof(name), "u_light_col[%d]", i); l->light_col[i] = glGetUniformLocation(p, name);
    }
    l->alpha_comp0 = glGetUniformLocation(p, "u_alpha_comp0");
    l->alpha_ref0 = glGetUniformLocation(p, "u_alpha_ref0");
    l->alpha_op = glGetUniformLocation(p, "u_alpha_op");
    l->alpha_comp1 = glGetUniformLocation(p, "u_alpha_comp1");
    l->alpha_ref1 = glGetUniformLocation(p, "u_alpha_ref1");
    l->fog_type = glGetUniformLocation(p, "u_fog_type");
    l->fog_start = glGetUniformLocation(p, "u_fog_start");
    l->fog_end = glGetUniformLocation(p, "u_fog_end");
    l->fog_color = glGetUniformLocation(p, "u_fog_color");
}

static const char* tevCExpr(int id, const char* texName, const char* rasName, const char* kcName) {
    switch (id) {
    case 0:  return "prev.rgb";
    case 1:  return "vec3(prev.a)";
    case 2:  return "r0.rgb";
    case 3:  return "vec3(r0.a)";
    case 4:  return "r1.rgb";
    case 5:  return "vec3(r1.a)";
    case 6:  return "r2.rgb";
    case 7:  return "vec3(r2.a)";
    case 8:  return texName;
    case 9:  return "vec3(sTexA)";
    case 10: return rasName;
    case 11: return "vec3(sRasA)";
    case 12: return "vec3(1.0)";
    case 13: return "vec3(0.5)";
    case 14: return kcName;
    default: return "vec3(0.0)";
    }
}

static const char* tevAExpr(int id, const char* kaName) {
    switch (id) {
    case 0: return "prev.a";
    case 1: return "r0.a";
    case 2: return "r1.a";
    case 3: return "r2.a";
    case 4: return "sTexA";
    case 5: return "sRasA";
    case 6: return kaName;
    default: return "0.0";
    }
}

static const char* swizCh(int c) {
    return c == 0 ? "r" : (c == 1 ? "g" : (c == 2 ? "b" : "a"));
}

static const char* dstRegName(int reg) {
    return reg == 0 ? "prev" : (reg == 1 ? "r0" : (reg == 2 ? "r1" : "r2"));
}

static u64 computeShaderHash(int nStages, int alphaTest, int fogOn, int chansOn, int lightEn, int cpuFast) {
    u64 h = 14695981039346656037ULL;
    u32 flags = (u32)(nStages - 1) | ((u32)alphaTest << 2) | ((u32)fogOn << 3) | ((u32)chansOn << 4) | ((u32)lightEn << 5) | ((u32)cpuFast << 6);
    h ^= flags; h *= 1099511628211ULL;
    for (int s = 0; s < nStages; s++) {
        const StvTevStage* ts = &sTev[s];
        int useTex = (ts->tex_map >= 0 && ts->tex_map < 8) ? 1 : 0;
        int tc = (ts->tex_coord >= 0 && ts->tex_coord < 8 && ts->tex_coord != 0) ? 1 : 0;
        u64 v = ((u64)(ts->color_a & 15)) | ((u64)(ts->color_b & 15) << 4) |
                ((u64)(ts->color_c & 15) << 8) | ((u64)(ts->color_d & 15) << 12) |
                ((u64)(ts->alpha_a & 7) << 16) | ((u64)(ts->alpha_b & 7) << 19) |
                ((u64)(ts->alpha_c & 7) << 22) | ((u64)(ts->alpha_d & 7) << 25) |
                ((u64)(ts->color_op & 15) << 28) | ((u64)(ts->alpha_op & 15) << 32) |
                ((u64)(ts->color_bias & 3) << 36) | ((u64)(ts->color_scale & 3) << 38) |
                ((u64)(ts->alpha_bias & 3) << 40) | ((u64)(ts->alpha_scale & 3) << 42) |
                ((u64)(ts->color_clamp & 1) << 44) | ((u64)(ts->alpha_clamp & 1) << 45) |
                ((u64)(ts->color_out & 3) << 46) | ((u64)(ts->alpha_out & 3) << 48) |
                ((u64)(ts->k_color_sel & 31) << 50) | ((u64)(ts->k_alpha_sel & 31) << 55) |
                ((u64)useTex << 60) | ((u64)tc << 61);
        h ^= v; h *= 1099511628211ULL;
        const StvSwapTable* rs = &sSwapTable[ts->ras_swap & 3];
        const StvSwapTable* xs = &sSwapTable[ts->tex_swap & 3];
        u32 swv = (u32)(rs->r | (rs->g << 2) | (rs->b << 4) | (rs->a << 6) |
                       (xs->r << 8) | (xs->g << 10) | (xs->b << 12) | (xs->a << 14));
        h ^= swv; h *= 1099511628211ULL;
    }
    return h;
}

static void emitBakedKonstC(char* dst, size_t sz, int* pos, int sel, int stIdx) {
    if (sel <= 7) {
        *pos += snprintf(dst + *pos, sz - (size_t)*pos, "vec3(%.4f)", (float)(8 - sel) / 8.0f);
    } else if (sel <= 11) {
        *pos += snprintf(dst + *pos, sz - (size_t)*pos, "vec3(0.0)");
    } else if (sel <= 15) {
        *pos += snprintf(dst + *pos, sz - (size_t)*pos, "u_kcolor[%d].rgb", sel - 12);
    } else {
        int s = sel - 16, ch = s / 4, ki = s & 3;
        *pos += snprintf(dst + *pos, sz - (size_t)*pos, "vec3(u_kcolor[%d].%s)", ki, swizCh(ch));
    }
    (void)stIdx;
}

static void emitBakedKonstA(char* dst, size_t sz, int* pos, int sel) {
    if (sel <= 7) {
        *pos += snprintf(dst + *pos, sz - (size_t)*pos, "%.4f", (float)(8 - sel) / 8.0f);
    } else if (sel <= 15) {
        *pos += snprintf(dst + *pos, sz - (size_t)*pos, "0.0");
    } else {
        int s = sel - 16, ch = s / 4, ki = s & 3;
        *pos += snprintf(dst + *pos, sz - (size_t)*pos, "u_kcolor[%d].%s", ki, swizCh(ch));
    }
}

static StvProg* getOrCompileProg(u64 hash, int nStages, int alphaTest, int fogOn, int chansOn, int lightEn, int cpuFast) {
    int slot = -1;
    int canBake = 1;
    for (int i = 0; i < MAX_SHADER_VARIANTS - 1; i++) {
        if (sProgs[i].prog && sProgs[i].hash == hash) return &sProgs[i];
        if (!sProgs[i].prog && slot < 0) slot = i;
    }
    if (slot < 0) {
        /* Fallback to last generic slot if cache full */
        slot = MAX_SHADER_VARIANTS - 1;
        canBake = 0;
        if (sProgs[slot].prog && sProgs[slot].hash == hash) return &sProgs[slot];
    }

    u64 buildStart = sProfileGx ? stvClockNs(CLOCK_MONOTONIC) : 0;
    char src[12288];
    int pos = 0;
    if (canBake) {
        pos = snprintf(src, sizeof(src),
            "#version 100\n"
            "precision mediump float;\n"
            "varying vec4 v_col;\n"
            "varying vec2 v_uv0;\n"
            "varying vec2 v_uv1;\n"
            "varying vec3 v_nrm;\n"
            "varying float v_fogz;\n"
            "uniform vec4 u_tev_prev, u_tev_reg0, u_tev_reg1, u_tev_reg2;\n"
            "uniform vec4 u_kcolor[4];\n"
            "uniform sampler2D u_tex0, u_tex1, u_tex2;\n"
            "uniform int u_mat_src, u_amb_src, u_alpha_light_en, u_alpha_mat_src;\n"
            "uniform vec4 u_mat_col, u_amb_col;\n"
            "uniform int u_light_mask;\n"
            "uniform vec3 u_light_pos[8];\n"
            "uniform vec4 u_light_col[8];\n"
            "uniform int u_alpha_comp0, u_alpha_ref0, u_alpha_op, u_alpha_comp1, u_alpha_ref1;\n"
            "uniform float u_fog_start, u_fog_end;\n"
            "uniform vec4 u_fog_color;\n%s"
            "void main() {\n", alphaTest ? kFragAlphaHelper : "");
    } else {
        pos = snprintf(src, sizeof(src), "%s%svoid main() {\n",
                       kFragCommon, alphaTest ? kFragAlphaHelper : "");
    }

    if (!chansOn) {
        pos += snprintf(src + pos, sizeof(src) - (size_t)pos, "    vec4 ras = vec4(1.0);\n");
    } else if (!lightEn) {
        pos += snprintf(src + pos, sizeof(src) - (size_t)pos,
            "    vec4 ras = vec4((u_mat_src != 0) ? v_col.rgb : u_mat_col.rgb,\n"
            "                    (u_alpha_mat_src != 0) ? v_col.a : u_mat_col.a);\n");
    } else {
        pos += snprintf(src + pos, sizeof(src) - (size_t)pos,
            "    vec3 matC = (u_mat_src != 0) ? v_col.rgb : u_mat_col.rgb;\n"
            "    vec3 ambC = (u_amb_src != 0) ? v_col.rgb : u_amb_col.rgb;\n"
            "    vec3 acc = ambC;\n"
            "    int m = u_light_mask;\n"
            "    for (int i = 0; i < 8; i++) {\n"
            "        int nextM = m / 2;\n"
            "        if ((m - nextM * 2) != 0) {\n"
            "            vec3 L = normalize(u_light_pos[i]);\n"
            "            acc += clamp(dot(v_nrm, L), 0.0, 1.0) * u_light_col[i].rgb;\n"
            "        }\n"
            "        m = nextM;\n"
            "    }\n"
            "    float matA = (u_alpha_mat_src != 0) ? v_col.a : u_mat_col.a;\n"
            "    vec4 ras = vec4(matC * clamp(acc, 0.0, 1.0), (u_alpha_light_en != 0) ? (matA * u_amb_col.a) : matA);\n");
    }
    pos += snprintf(src + pos, sizeof(src) - (size_t)pos,
        "    vec4 prev = u_tev_prev;\n"
        "    vec4 r0 = u_tev_reg0;\n"
        "    vec4 r1 = u_tev_reg1;\n"
        "    vec4 r2 = u_tev_reg2;\n");

    if (canBake) {
        for (int s = 0; s < nStages; s++) {
            const StvTevStage* ts = &sTev[s];
            const int tu = (s < 3) ? s : 0;
            const int useTex = (ts->tex_map >= 0 && ts->tex_map < 8);
            const int tc = (ts->tex_coord >= 0 && ts->tex_coord < 8 && ts->tex_coord != 0) ? 1 : 0;
            const StvSwapTable* rs = &sSwapTable[ts->ras_swap & 3];
            const StvSwapTable* xs = &sSwapTable[ts->tex_swap & 3];

            pos += snprintf(src + pos, sizeof(src) - (size_t)pos, "    {\n");
            if (useTex) {
                pos += snprintf(src + pos, sizeof(src) - (size_t)pos,
                    "    vec4 rawT = texture2D(u_tex%d, %s);\n", tu, tc ? "v_uv1" : "v_uv0");
                if (xs->r == 0 && xs->g == 1 && xs->b == 2 && xs->a == 3) {
                    pos += snprintf(src + pos, sizeof(src) - (size_t)pos,
                        "    vec3 sTexC = rawT.rgb; float sTexA = rawT.a;\n");
                } else {
                    pos += snprintf(src + pos, sizeof(src) - (size_t)pos,
                        "    vec3 sTexC = vec3(rawT.%s, rawT.%s, rawT.%s); float sTexA = rawT.%s;\n",
                        swizCh(xs->r), swizCh(xs->g), swizCh(xs->b), swizCh(xs->a));
                }
            } else {
                pos += snprintf(src + pos, sizeof(src) - (size_t)pos,
                    "    vec3 sTexC = vec3(1.0); float sTexA = 1.0;\n");
            }
            if (rs->r == 0 && rs->g == 1 && rs->b == 2 && rs->a == 3) {
                pos += snprintf(src + pos, sizeof(src) - (size_t)pos,
                    "    vec3 sRasC = ras.rgb; float sRasA = ras.a;\n");
            } else {
                pos += snprintf(src + pos, sizeof(src) - (size_t)pos,
                    "    vec3 sRasC = vec3(ras.%s, ras.%s, ras.%s); float sRasA = ras.%s;\n",
                    swizCh(rs->r), swizCh(rs->g), swizCh(rs->b), swizCh(rs->a));
            }
            if (ts->color_a == 14 || ts->color_b == 14 || ts->color_c == 14 || ts->color_d == 14) {
                pos += snprintf(src + pos, sizeof(src) - (size_t)pos, "    vec3 kc = ");
                emitBakedKonstC(src, sizeof(src), &pos, ts->k_color_sel, s);
                pos += snprintf(src + pos, sizeof(src) - (size_t)pos, ";\n");
            }
            if (ts->alpha_a == 6 || ts->alpha_b == 6 || ts->alpha_c == 6 || ts->alpha_d == 6) {
                pos += snprintf(src + pos, sizeof(src) - (size_t)pos, "    float ka = ");
                emitBakedKonstA(src, sizeof(src), &pos, ts->k_alpha_sel);
                pos += snprintf(src + pos, sizeof(src) - (size_t)pos, ";\n");
            }
            const char* ca = tevCExpr(ts->color_a, "sTexC", "sRasC", "kc");
            const char* cb = tevCExpr(ts->color_b, "sTexC", "sRasC", "kc");
            const char* cc = tevCExpr(ts->color_c, "sTexC", "sRasC", "kc");
            const char* cd = tevCExpr(ts->color_d, "sTexC", "sRasC", "kc");
            static const char* const kCompCond[6] = {
                "_ca.r > _cb.r",
                "abs(_ca.r - _cb.r) < 0.002",
                "(_ca.g * 256.0 + _ca.r) > (_cb.g * 256.0 + _cb.r)",
                "abs((_ca.g * 256.0 + _ca.r) - (_cb.g * 256.0 + _cb.r)) < 0.002",
                "(_ca.b * 65536.0 + _ca.g * 256.0 + _ca.r) > (_cb.b * 65536.0 + _cb.g * 256.0 + _cb.r)",
                "abs((_ca.b * 65536.0 + _ca.g * 256.0 + _ca.r) - (_cb.b * 65536.0 + _cb.g * 256.0 + _cb.r)) < 0.002",
            };
            if (ts->color_op >= 8 || (ts->alpha_op >= 8 && ts->alpha_op <= 13)) {
                pos += snprintf(src + pos, sizeof(src) - (size_t)pos, "    vec3 _ca = %s; vec3 _cb = %s;\n", ca, cb);
            }
            if (ts->color_op >= 8 && ts->color_op <= 13) {
                pos += snprintf(src + pos, sizeof(src) - (size_t)pos,
                    "    vec3 cRes = (%s) + ((%s) ? (%s) : vec3(0.0));\n",
                    cd, kCompCond[ts->color_op - 8], cc);
            } else if (ts->color_op == 14) {
                pos += snprintf(src + pos, sizeof(src) - (size_t)pos,
                    "    vec3 _cc = %s;\n"
                    "    vec3 cRes = (%s) + vec3(_ca.r > _cb.r ? _cc.r : 0.0, _ca.g > _cb.g ? _cc.g : 0.0, _ca.b > _cb.b ? _cc.b : 0.0);\n",
                    cc, cd);
            } else if (ts->color_op >= 15) {
                pos += snprintf(src + pos, sizeof(src) - (size_t)pos,
                    "    vec3 _cc = %s;\n"
                    "    vec3 cRes = (%s) + vec3(abs(_ca.r - _cb.r) < 0.002 ? _cc.r : 0.0, abs(_ca.g - _cb.g) < 0.002 ? _cc.g : 0.0, abs(_ca.b - _cb.b) < 0.002 ? _cc.b : 0.0);\n",
                    cc, cd);
            } else {
                if (ts->color_op == 0 && ts->color_a == 15 && ts->color_d == 15) {
                    pos += snprintf(src + pos, sizeof(src) - (size_t)pos, "    vec3 cRes = (%s) * (%s);\n", cb, cc);
                } else if (ts->color_op == 0 && ts->color_a == 15 && ts->color_b == 15) {
                    pos += snprintf(src + pos, sizeof(src) - (size_t)pos, "    vec3 cRes = %s;\n", cd);
                } else {
                    pos += snprintf(src + pos, sizeof(src) - (size_t)pos,
                        "    vec3 cRes = (%s) %s mix(%s, %s, %s);\n",
                        cd, (ts->color_op == 1) ? "-" : "+", ca, cb, cc);
                }
                if (ts->color_bias == 1) pos += snprintf(src + pos, sizeof(src) - (size_t)pos, "    cRes += 0.5;\n");
                else if (ts->color_bias == 2) pos += snprintf(src + pos, sizeof(src) - (size_t)pos, "    cRes -= 0.5;\n");
                if (ts->color_scale == 1) pos += snprintf(src + pos, sizeof(src) - (size_t)pos, "    cRes *= 2.0;\n");
                else if (ts->color_scale == 2) pos += snprintf(src + pos, sizeof(src) - (size_t)pos, "    cRes *= 4.0;\n");
                else if (ts->color_scale == 3) pos += snprintf(src + pos, sizeof(src) - (size_t)pos, "    cRes *= 0.5;\n");
            }

            const char* aa = tevAExpr(ts->alpha_a, "ka");
            const char* ab = tevAExpr(ts->alpha_b, "ka");
            const char* ac = tevAExpr(ts->alpha_c, "ka");
            const char* ad = tevAExpr(ts->alpha_d, "ka");
            if (ts->alpha_op >= 8 && ts->alpha_op <= 13) {
                pos += snprintf(src + pos, sizeof(src) - (size_t)pos,
                    "    float aRes = (%s) + ((%s) ? (%s) : 0.0);\n",
                    ad, kCompCond[ts->alpha_op - 8], ac);
            } else if (ts->alpha_op == 14) {
                pos += snprintf(src + pos, sizeof(src) - (size_t)pos,
                    "    float _aa = %s; float _ab = %s;\n"
                    "    float aRes = (%s) + ((_aa > _ab) ? (%s) : 0.0);\n",
                    aa, ab, ad, ac);
            } else if (ts->alpha_op >= 15) {
                pos += snprintf(src + pos, sizeof(src) - (size_t)pos,
                    "    float _aa = %s; float _ab = %s;\n"
                    "    float aRes = (%s) + ((abs(_aa - _ab) < 0.002) ? (%s) : 0.0);\n",
                    aa, ab, ad, ac);
            } else {
                if (ts->alpha_op == 0 && ts->alpha_a == 7 && ts->alpha_d == 7) {
                    pos += snprintf(src + pos, sizeof(src) - (size_t)pos, "    float aRes = (%s) * (%s);\n", ab, ac);
                } else if (ts->alpha_op == 0 && ts->alpha_a == 7 && ts->alpha_b == 7) {
                    pos += snprintf(src + pos, sizeof(src) - (size_t)pos, "    float aRes = %s;\n", ad);
                } else {
                    pos += snprintf(src + pos, sizeof(src) - (size_t)pos,
                        "    float aRes = (%s) %s mix(%s, %s, %s);\n",
                        ad, (ts->alpha_op == 1) ? "-" : "+", aa, ab, ac);
                }
                if (ts->alpha_bias == 1) pos += snprintf(src + pos, sizeof(src) - (size_t)pos, "    aRes += 0.5;\n");
                else if (ts->alpha_bias == 2) pos += snprintf(src + pos, sizeof(src) - (size_t)pos, "    aRes -= 0.5;\n");
                if (ts->alpha_scale == 1) pos += snprintf(src + pos, sizeof(src) - (size_t)pos, "    aRes *= 2.0;\n");
                else if (ts->alpha_scale == 2) pos += snprintf(src + pos, sizeof(src) - (size_t)pos, "    aRes *= 4.0;\n");
                else if (ts->alpha_scale == 3) pos += snprintf(src + pos, sizeof(src) - (size_t)pos, "    aRes *= 0.5;\n");
            }

            pos += snprintf(src + pos, sizeof(src) - (size_t)pos,
                "    %s.rgb = %s;\n"
                "    %s.a = %s;\n"
                "    }\n",
                dstRegName(ts->color_out), ts->color_clamp ? "clamp(cRes, 0.0, 1.0)" : "cRes",
                dstRegName(ts->alpha_out), ts->alpha_clamp ? "clamp(aRes, 0.0, 1.0)" : "aRes");
        }
    } else {
        for (int s = 0; s < nStages; s++) {
            const int tu = (s < 3) ? s : 0;
            pos += snprintf(src + pos, sizeof(src) - (size_t)pos,
                "    vec4 tex%d = (u_use_tex%d != 0) ? texture2D(u_tex%d, (u_tev%d_tc == 0) ? v_uv0 : v_uv1) : vec4(1.0);\n"
                "    runStage(u_tev%d_cin, u_tev%d_ain, u_tev%d_op, u_tev%d_bsc, u_tev%d_out, u_tev%d_ksel, u_tev%d_swap, tex%d, ras, prev, r0, r1, r2);\n",
                s, s, tu, s, s, s, s, s, s, s, s, s);
        }
    }
    if (alphaTest) {
        pos += snprintf(src + pos, sizeof(src) - (size_t)pos,
            "    float rf0 = float(u_alpha_ref0) / 255.0;\n"
            "    float rf1 = float(u_alpha_ref1) / 255.0;\n"
            "    bool p0 = alphaTest(u_alpha_comp0, prev.a, rf0);\n"
            "    bool p1 = alphaTest(u_alpha_comp1, prev.a, rf1);\n"
            "    bool pass = (u_alpha_op == 0) ? (p0 && p1) : ((u_alpha_op == 1) ? (p0 || p1) : ((u_alpha_op == 2) ? (p0 != p1) : (p0 == p1)));\n"
            "    if (!pass) discard;\n");
    }
    if (fogOn) {
        pos += snprintf(src + pos, sizeof(src) - (size_t)pos,
            "    float fd = max(u_fog_end - u_fog_start, 0.00001);\n"
            "    float ff = clamp((v_fogz - u_fog_start) / fd, 0.0, 1.0);\n"
            "    prev.rgb = mix(prev.rgb, u_fog_color.rgb, ff);\n");
    }
    snprintf(src + pos, sizeof(src) - (size_t)pos, "    gl_FragColor = prev;\n}\n");

    StvProg* sp = &sProgs[slot];
    if (sp->prog) glDeleteProgram(sp->prog);
    u64 compileStart = sProfileGx ? stvClockNs(CLOCK_MONOTONIC) : 0;
    GLuint fs = compileShader(GL_FRAGMENT_SHADER, src);
    u64 compileEnd = sProfileGx ? stvClockNs(CLOCK_MONOTONIC) : 0;
    GLuint p = glCreateProgram();
    glAttachShader(p, cpuFast ? sVertShaderCpu : sVertShader);
    glAttachShader(p, fs);
    glBindAttribLocation(p, 0, "a_pos");
    glBindAttribLocation(p, 1, "a_nrm");
    glBindAttribLocation(p, 2, "a_col0");
    glBindAttribLocation(p, 3, "a_uv0");
    glBindAttribLocation(p, 4, "a_uv1");
    u64 linkStart = sProfileGx ? stvClockNs(CLOCK_MONOTONIC) : 0;
    glLinkProgram(p);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    u64 linkEnd = sProfileGx ? stvClockNs(CLOCK_MONOTONIC) : 0;
    if (!ok) {
        char log[1024];
        glGetProgramInfoLog(p, sizeof(log), NULL, log);
        fprintf(stderr, "STV GX link err (hash=0x%llx): %s\n", (unsigned long long)hash, log);
    }
    glDeleteShader(fs);
    cacheLocations(p, &sp->loc);
    glUseProgram(p);
    if (sp->loc.tex[0] >= 0) glUniform1i(sp->loc.tex[0], 0);
    if (sp->loc.tex[1] >= 0) glUniform1i(sp->loc.tex[1], 1);
    if (sp->loc.tex[2] >= 0) glUniform1i(sp->loc.tex[2], 2);
    sp->hash = hash;
    sp->prog = p;
    memset(sp->lastGen, 0, sizeof(sp->lastGen));
    sNumProgsBuilt++;
    if (sProfileGx) {
        u64 buildEnd = stvClockNs(CLOCK_MONOTONIC);
        fprintf(stderr, "STV shader f=%u key=%016llx compile_us=%llu link_us=%llu build_us=%llu ok=%d\n",
                g_stvFrameCount, (unsigned long long)hash, (unsigned long long)((compileEnd - compileStart) / 1000),
                (unsigned long long)((linkEnd - linkStart) / 1000),
                (unsigned long long)((buildEnd - buildStart) / 1000), ok);
    }
    return sp;
}

void stvGxInit(void) {
    if (sGxInited) return;
    sGxInited = 1;
    sProfileGx = getenv("TTYD_STV_GX_TIMES") != NULL;
    sClientArrays = getenv("TTYD_STV_USE_VBO") == NULL;
    g_stvProfileGx = sProfileGx;
    for (int i = 0; i < GEN_COUNT; i++) sStateGen[i] = 1;

    for (int i = 0; i < 4; i++) sProj[i][i] = 1.0f;
    for (int i = 0; i < MAX_PNMTX; i++) {
        sPosMtx[i][0][0] = sPosMtx[i][1][1] = sPosMtx[i][2][2] = 1.0f;
        sNrmMtx[i][0][0] = sNrmMtx[i][1][1] = sNrmMtx[i][2][2] = 1.0f;
    }
    for (int i = 0; i < MAX_TEXMTX; i++) {
        sTexMtx[i][0][0] = sTexMtx[i][1][1] = sTexMtx[i][2][2] = 1.0f;
    }
    for (int i = 0; i < 4; i++) {
        sSwapTable[i] = (StvSwapTable){0, 1, 2, 3};
        sTevColor[i][0] = sTevColor[i][1] = sTevColor[i][2] = sTevColor[i][3] = 1.0f;
        sKColor[i][0] = sKColor[i][1] = sKColor[i][2] = sKColor[i][3] = 1.0f;
    }
    for (int i = 0; i < 2; i++) {
        sMatColor[i][0] = sMatColor[i][1] = sMatColor[i][2] = sMatColor[i][3] = 1.0f;
        sAmbColor[i][0] = sAmbColor[i][1] = sAmbColor[i][2] = 0.0f; sAmbColor[i][3] = 1.0f;
    }
    for (int i = 0; i < 8; i++) {
        sTexGenSrc[i] = GX_TG_TEX0 + i;
        sTexGenMtx[i] = GX_IDENTITY;
    }
    for (int q = 0; q < MAX_VERTS / 4; q++) {
        int b = q * 4;
        sQuadIdx[q * 6 + 0] = (GLushort)(b + 0);
        sQuadIdx[q * 6 + 1] = (GLushort)(b + 1);
        sQuadIdx[q * 6 + 2] = (GLushort)(b + 2);
        sQuadIdx[q * 6 + 3] = (GLushort)(b + 0);
        sQuadIdx[q * 6 + 4] = (GLushort)(b + 2);
        sQuadIdx[q * 6 + 5] = (GLushort)(b + 3);
    }

    sVertShader = compileShader(GL_VERTEX_SHADER, kVertSrc);
    sVertShaderCpu = compileShader(GL_VERTEX_SHADER, kVertSrcCpu);
    memset(sProgs, 0, sizeof(sProgs));
    sCurKey = computeShaderHash(1, 0, 0, 1, 0, 1);
    sCurProg = getOrCompileProg(sCurKey, 1, 0, 0, 1, 0, 1);

    glGenBuffers(1, &sVbo);
    glGenBuffers(1, &sEbo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, sEbo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(sQuadIdx), sQuadIdx, GL_STATIC_DRAW);
}

static void transpose4x4(const float src[4][4], float dst[16]) {
    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 4; c++) {
            dst[c * 4 + r] = src[r][c];
        }
    }
}

static void transpose3x3(const float src[3][3], float dst[9]) {
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) {
            dst[c * 3 + r] = src[r][c];
        }
    }
}

static GLenum blend_factor_gl(int f, int is_src) {
    switch (f) {
    case GX_BL_ZERO:        return GL_ZERO;
    case GX_BL_ONE:         return GL_ONE;
    case GX_BL_SRCCLR:      return GL_SRC_COLOR; /* == GX_BL_DSTCLR */
    case GX_BL_INVSRCCLR:   return GL_ONE_MINUS_SRC_COLOR; /* == GX_BL_INVDSTCLR */
    case GX_BL_SRCALPHA:    return GL_SRC_ALPHA;
    case GX_BL_INVSRCALPHA: return GL_ONE_MINUS_SRC_ALPHA;
    case GX_BL_DSTALPHA:    return is_src ? GL_SRC_ALPHA : GL_DST_ALPHA;
    case GX_BL_INVDSTALPHA: return is_src ? GL_ONE_MINUS_SRC_ALPHA : GL_ONE_MINUS_DST_ALPHA;
    default:                return is_src ? GL_ONE : GL_ZERO;
    }
}

static void applyViewportAndScissor(void) {
    int efbW, efbH;
    stvGetEfbSize(&efbW, &efbH);
    glViewport((GLint)sVp[0], efbH - (GLint)sVp[1] - (GLint)sVp[3], (GLsizei)sVp[2], (GLsizei)sVp[3]);
    glDepthRangef(sVp[4], sVp[5]);
    glEnable(GL_SCISSOR_TEST);
    glScissor(sScissor[0], efbH - sScissor[1] - sScissor[3], sScissor[2], sScissor[3]);
}

static u32 sDbgDraws = 0, sDbgGlDraws = 0, sDbgVerts = 0, sDbgFrames = 0;
static u32 sDbgDlHit = 0, sDbgDlMiss = 0;
static u64 sDbgLastNs = 0;
static u32 sDbgLastRetrace = 0;
extern u32 VIGetRetraceCount(void);
extern int g_stvImmPending;

enum {
    DIRTY_GL_CTX = 1u << 0,
    DIRTY_VP     = 1u << 1,
    DIRTY_PROJ   = 1u << 2,
    DIRTY_MV     = 1u << 3,
    DIRTY_TEXGEN = 1u << 4,
    DIRTY_TEV    = 1u << 5,
    DIRTY_TEX    = 1u << 6,
    DIRTY_LIGHT  = 1u << 7,
    DIRTY_ALPHA  = 1u << 8,
    DIRTY_FOG    = 1u << 9,
    DIRTY_RAST   = 1u << 10,
    DIRTY_ALL    = 0x7FFu
};

#define MAX_BATCH_VERTS 65536
static StvVertex sBatch[MAX_BATCH_VERTS];
static int sBatchCount = 0;
static int sBatchCpuXform = 1;
static u32 sBatchMtx = 0;
static u32 sDirty = DIRTY_ALL;
static GLuint sGlBoundTex[3] = {0, 0, 0};

static int stvDbgOn(void) {
    static int sDbg = -1;
    if (sDbg < 0) sDbg = getenv("TTYD_STV_DEBUG") != NULL;
    return sDbg;
}

static int stvSkipRedundantState(void) {
    static int enabled = -1;
    if (enabled < 0) enabled = getenv("TTYD_STV_KEEP_REDUNDANT_STATE") == NULL;
    return enabled;
}

static u64 stvClockNs(clockid_t clock) {
    struct timespec ts;
    clock_gettime(clock, &ts);
    return (u64)ts.tv_sec * 1000000000ULL + (u64)ts.tv_nsec;
}

static void setVertexAttribPtrs(const void* base) {
    const u8* p = (const u8*)base;
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(StvVertex), p + offsetof(StvVertex, pos));
    glVertexAttribPointer(1, 3, GL_BYTE, GL_TRUE, sizeof(StvVertex), p + offsetof(StvVertex, nrm));
    glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(StvVertex), p + offsetof(StvVertex, col0));
    glVertexAttribPointer(3, 2, GL_FLOAT, GL_FALSE, sizeof(StvVertex), p + offsetof(StvVertex, uv0));
    glVertexAttribPointer(4, 2, GL_FLOAT, GL_FALSE, sizeof(StvVertex), p + offsetof(StvVertex, uv1));
}

static void bindVboAndAttribs(void) {
    glBindBuffer(GL_ARRAY_BUFFER, sClientArrays ? 0 : sVbo);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glEnableVertexAttribArray(2);
    glEnableVertexAttribArray(3);
    glEnableVertexAttribArray(4);
    if (!sClientArrays) {
        setVertexAttribPtrs(NULL);
    }
}

static void applyDirtyState(int cpu_xformed, u32 mtx) {
    int nStages = sNumTevStages < 1 ? 1 : (sNumTevStages > MAX_TEV_STAGES ? MAX_TEV_STAGES : sNumTevStages);
    int alphaTest = (sAlphaComp0 != GX_ALWAYS || sAlphaComp1 != GX_ALWAYS) ? 1 : 0;
    int fogOn = (sFogType != GX_FOG_NONE) ? 1 : 0;
    int chansOn = (sNumChans > 0) ? 1 : 0;
    int lightEn = (sNumChans > 0 && sChanEnable[0]) ? 1 : 0;
    int cpuFast = (cpu_xformed && sTexGenSrc[0] >= 4 && (sNumTexGens <= 1 || sTexGenSrc[1] >= 4)) ? 1 : 0;
    u64 wantKey = computeShaderHash(nStages, alphaTest, fogOn, chansOn, lightEn, cpuFast);
    if (sCurKey != wantKey || !sCurProg) {
        sCurProg = getOrCompileProg(wantKey, nStages, alphaTest, fogOn, chansOn, lightEn, cpuFast);
        sCurKey = wantKey;
        glUseProgram(sCurProg->prog);
        if (!cpuFast) sDirty |= DIRTY_MV;
        if (sCurProg->lastGen[GEN_PROJ] != sStateGen[GEN_PROJ]) sDirty |= DIRTY_PROJ;
        if (sCurProg->lastGen[GEN_TEXGEN] != sStateGen[GEN_TEXGEN]) sDirty |= DIRTY_TEXGEN;
        if (sCurProg->lastGen[GEN_TEV] != sStateGen[GEN_TEV]) sDirty |= DIRTY_TEV;
        if (sCurProg->lastGen[GEN_LIGHT] != sStateGen[GEN_LIGHT]) sDirty |= DIRTY_LIGHT;
        if (sCurProg->lastGen[GEN_ALPHA] != sStateGen[GEN_ALPHA]) sDirty |= DIRTY_ALPHA;
        if (sCurProg->lastGen[GEN_FOG] != sStateGen[GEN_FOG]) sDirty |= DIRTY_FOG;
        if (sCurProg->lastGen[GEN_TEXFLIP] != sStateGen[GEN_TEXFLIP]) sDirty |= DIRTY_TEX;
    }
    const StvLoc* loc = &sCurProg->loc;

    if (sDirty & DIRTY_GL_CTX) {
        stvBindEfb();
        glFrontFace(GL_CW); /* GC GX front faces are clockwise */
        glUseProgram(sCurProg->prog);
        bindVboAndAttribs();
        sGlBoundTex[0] = sGlBoundTex[1] = sGlBoundTex[2] = 0;
        sDirty |= DIRTY_VP | DIRTY_TEX | DIRTY_RAST;
    }
    if (sDirty & DIRTY_VP) {
        applyViewportAndScissor();
    }
    if (sDirty & DIRTY_PROJ) {
        float projT[16];
        transpose4x4(sProj, projT);
        glUniformMatrix4fv(loc->proj, 1, GL_FALSE, projT);
        sCurProg->lastGen[GEN_PROJ] = sStateGen[GEN_PROJ];
    }
    if ((sDirty & DIRTY_MV) && (loc->mv >= 0 || loc->nrm_mtx >= 0)) {
        float mv44[4][4], mvT[16], nrmT[9];
        if (cpu_xformed) {
            memset(mv44, 0, sizeof(mv44));
            mv44[0][0] = mv44[1][1] = mv44[2][2] = mv44[3][3] = 1.0f;
            memset(nrmT, 0, sizeof(nrmT));
            nrmT[0] = nrmT[4] = nrmT[8] = 1.0f;
        } else {
            memcpy(mv44[0], sPosMtx[mtx][0], 16);
            memcpy(mv44[1], sPosMtx[mtx][1], 16);
            memcpy(mv44[2], sPosMtx[mtx][2], 16);
            mv44[3][0] = mv44[3][1] = mv44[3][2] = 0.0f;
            mv44[3][3] = 1.0f;
            transpose3x3(sNrmMtx[mtx], nrmT);
        }
        if (loc->mv >= 0) {
            transpose4x4(mv44, mvT);
            glUniformMatrix4fv(loc->mv, 1, GL_FALSE, mvT);
        }
        if (loc->nrm_mtx >= 0) {
            glUniformMatrix3fv(loc->nrm_mtx, 1, GL_FALSE, nrmT);
        }
    }
    if (sDirty & DIRTY_TEXGEN) {
        for (int tg = 0; tg < 2; tg++) {
            int mid = sTexGenMtx[tg];
            int slot = (mid >= GX_TEXMTX0 && mid < GX_IDENTITY) ? (mid - GX_TEXMTX0) / 3 : -1;
            if (loc->texmtx_en[tg] >= 0) glUniform1i(loc->texmtx_en[tg], slot >= 0 && slot < MAX_TEXMTX ? 1 : 0);
            if (slot >= 0 && slot < MAX_TEXMTX) {
                if (loc->texmtx_r0[tg] >= 0) glUniform4fv(loc->texmtx_r0[tg], 1, sTexMtx[slot][0]);
                if (loc->texmtx_r1[tg] >= 0) glUniform4fv(loc->texmtx_r1[tg], 1, sTexMtx[slot][1]);
            }
            if (loc->texgen_src[tg] >= 0) glUniform1i(loc->texgen_src[tg], sTexGenSrc[tg]);
        }
        sCurProg->lastGen[GEN_TEXGEN] = sStateGen[GEN_TEXGEN];
    }
    if (sDirty & DIRTY_TEV) {
        if (loc->tev_prev >= 0) glUniform4fv(loc->tev_prev, 1, sTevColor[0]);
        if (loc->tev_reg0 >= 0) glUniform4fv(loc->tev_reg0, 1, sTevColor[1]);
        if (loc->tev_reg1 >= 0) glUniform4fv(loc->tev_reg1, 1, sTevColor[2]);
        if (loc->tev_reg2 >= 0) glUniform4fv(loc->tev_reg2, 1, sTevColor[3]);
        if (loc->kcolor >= 0) glUniform4fv(loc->kcolor, 4, &sKColor[0][0]);
        if (loc->swap_table >= 0) {
            int sw[16];
            for (int i = 0; i < 4; i++) {
                sw[i * 4 + 0] = sSwapTable[i].r;
                sw[i * 4 + 1] = sSwapTable[i].g;
                sw[i * 4 + 2] = sSwapTable[i].b;
                sw[i * 4 + 3] = sSwapTable[i].a;
            }
            glUniform4iv(loc->swap_table, 4, sw);
        }
        if (loc->tev_cin[0] >= 0) {
            for (int s = 0; s < nStages; s++) {
                const StvTevStage* ts = &sTev[s];
                glUniform4i(loc->tev_cin[s], ts->color_a, ts->color_b, ts->color_c, ts->color_d);
                glUniform4i(loc->tev_ain[s], ts->alpha_a, ts->alpha_b, ts->alpha_c, ts->alpha_d);
                glUniform2i(loc->tev_op[s], ts->color_op, ts->alpha_op);
                glUniform4i(loc->tev_bsc[s], ts->color_bias, ts->color_scale, ts->alpha_bias, ts->alpha_scale);
                glUniform4i(loc->tev_out[s], ts->color_clamp, ts->alpha_clamp, ts->color_out, ts->alpha_out);
                glUniform2i(loc->tev_ksel[s], ts->k_color_sel, ts->k_alpha_sel);
                glUniform2i(loc->tev_swap[s], ts->ras_swap, ts->tex_swap);
            }
        }
        sCurProg->lastGen[GEN_TEV] = sStateGen[GEN_TEV];
    }
    if (sDirty & (DIRTY_TEV | DIRTY_TEX)) {
        int efbFlip[2] = {0, 0};
        for (int s = 0; s < nStages; s++) {
            const StvTevStage* ts = &sTev[s];
            int tc = (ts->tex_coord >= 0 && ts->tex_coord < 8) ? ts->tex_coord : 0;
            int useTex = (ts->tex_map >= 0 && ts->tex_map < 8) ? 1 : 0;
            if (loc->tev_tc_src[s] >= 0) glUniform1i(loc->tev_tc_src[s], tc ? 1 : 0);
            if (loc->tev_use_tex[s] >= 0) glUniform1i(loc->tev_use_tex[s], useTex);
            if (s < 3 && useTex) {
                int isEfb = 0;
                GLuint glTex = stvGxGetBoundTex(ts->tex_map, &isEfb);
                if (sGlBoundTex[s] != glTex) {
                    glActiveTexture(GL_TEXTURE0 + s);
                    glBindTexture(GL_TEXTURE_2D, glTex);
                    sGlBoundTex[s] = glTex;
                }
                if (tc == 0) efbFlip[0] |= isEfb;
                else efbFlip[1] |= isEfb;
            }
        }
        glUniform2f(loc->tex_flip, (float)efbFlip[0], (float)efbFlip[1]);
        sCurProg->lastGen[GEN_TEXFLIP] = sStateGen[GEN_TEXFLIP];
    }
    if ((sDirty & DIRTY_LIGHT) && sNumChans > 0) {
        if (loc->mat_col >= 0) glUniform4fv(loc->mat_col, 1, sMatColor[0]);
        if (loc->mat_src >= 0) glUniform1i(loc->mat_src, sChanMatSrc[0]);
        if (loc->alpha_mat_src >= 0) glUniform1i(loc->alpha_mat_src, sChanMatSrc[1]);
        if (sChanEnable[0]) {
            if (loc->amb_col >= 0) glUniform4fv(loc->amb_col, 1, sAmbColor[0]);
            if (loc->amb_src >= 0) glUniform1i(loc->amb_src, sChanAmbSrc[0]);
            if (loc->alpha_light_en >= 0) glUniform1i(loc->alpha_light_en, sChanEnable[1]);
            if (loc->light_mask >= 0) glUniform1i(loc->light_mask, sChanLightMask[0]);
            if (sChanLightMask[0]) {
                for (int i = 0; i < 8; i++) {
                    if (sChanLightMask[0] & (1 << i)) {
                        if (loc->light_pos[i] >= 0) glUniform3fv(loc->light_pos[i], 1, sLights[i].pos);
                        if (loc->light_col[i] >= 0) glUniform4fv(loc->light_col[i], 1, sLights[i].color);
                    }
                }
            }
        }
        sCurProg->lastGen[GEN_LIGHT] = sStateGen[GEN_LIGHT];
    }
    if ((sDirty & DIRTY_ALPHA) && alphaTest) {
        glUniform1i(loc->alpha_comp0, sAlphaComp0);
        glUniform1i(loc->alpha_ref0, sAlphaRef0);
        glUniform1i(loc->alpha_op, sAlphaOp);
        glUniform1i(loc->alpha_comp1, sAlphaComp1);
        glUniform1i(loc->alpha_ref1, sAlphaRef1);
        sCurProg->lastGen[GEN_ALPHA] = sStateGen[GEN_ALPHA];
    }
    if ((sDirty & DIRTY_FOG) && fogOn) {
        glUniform1f(loc->fog_start, sFogStart);
        glUniform1f(loc->fog_end, sFogEnd);
        glUniform4fv(loc->fog_color, 1, sFogColor);
        sCurProg->lastGen[GEN_FOG] = sStateGen[GEN_FOG];
    }
    if (sDirty & DIRTY_RAST) {
        if (sZCompEnable) {
            glEnable(GL_DEPTH_TEST);
            static const GLenum zf[] = {GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS};
            glDepthFunc(zf[sZCompFunc & 7]);
        } else {
            glDisable(GL_DEPTH_TEST);
        }
        glDepthMask(sZUpdateEnable ? GL_TRUE : GL_FALSE);
        glColorMask(sColorUpdate ? GL_TRUE : GL_FALSE, sColorUpdate ? GL_TRUE : GL_FALSE,
                    sColorUpdate ? GL_TRUE : GL_FALSE, sAlphaUpdate ? GL_TRUE : GL_FALSE);
        switch (sCullMode) {
        case GX_CULL_FRONT: glEnable(GL_CULL_FACE); glCullFace(GL_FRONT); break;
        case GX_CULL_BACK:  glEnable(GL_CULL_FACE); glCullFace(GL_BACK); break;
        case GX_CULL_ALL:   glEnable(GL_CULL_FACE); glCullFace(GL_FRONT_AND_BACK); break;
        default:            glDisable(GL_CULL_FACE); break;
        }
        if (sBlendMode == GX_BM_BLEND) {
            glEnable(GL_BLEND);
            glBlendEquation(GL_FUNC_ADD);
            glBlendFunc(blend_factor_gl(sBlendSrc, 1), blend_factor_gl(sBlendDst, 0));
        } else if (sBlendMode == GX_BM_SUBTRACT) {
            glEnable(GL_BLEND);
            glBlendEquation(GL_FUNC_REVERSE_SUBTRACT);
            glBlendFunc(GL_ONE, GL_ONE);
        } else {
            glDisable(GL_BLEND);
        }
    }
    sDirty = 0;
}

static inline void setDirty(u32 bits) {
    sDirty |= bits;
    if (bits & DIRTY_PROJ)   sStateGen[GEN_PROJ]++;
    if (bits & DIRTY_TEXGEN) sStateGen[GEN_TEXGEN]++;
    if (bits & DIRTY_TEV)    sStateGen[GEN_TEV]++;
    if (bits & DIRTY_LIGHT)  sStateGen[GEN_LIGHT]++;
    if (bits & DIRTY_ALPHA)  sStateGen[GEN_ALPHA]++;
    if (bits & DIRTY_FOG)    sStateGen[GEN_FOG]++;
    if (bits & DIRTY_TEX)    sStateGen[GEN_TEXFLIP]++;
}

void stvGxInvalidateGl(void) {
    setDirty(DIRTY_GL_CTX | DIRTY_VP | DIRTY_TEX | DIRTY_RAST);
    sGlBoundTex[0] = sGlBoundTex[1] = sGlBoundTex[2] = 0;
}

void stvGxMarkTexDirty(void) {
    setDirty(DIRTY_TEX);
    sGlBoundTex[0] = 0;
}

void stvGxFlushBatch(void) {
    if (sBatchCount <= 0) return;
    u64 f0 = sProfileGx ? stvClockNs(CLOCK_MONOTONIC) : 0;
    stvEnsureInit();
    u64 stateStart = sProfileGx ? stvClockNs(CLOCK_MONOTONIC) : 0;
    applyDirtyState(sBatchCpuXform, sBatchMtx);
    u64 submitStart = sProfileGx ? stvClockNs(CLOCK_MONOTONIC) : 0;
    if (sClientArrays) {
        setVertexAttribPtrs(sBatch);
        glDrawArrays(GL_TRIANGLES, 0, sBatchCount);
    } else {
        glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(sBatchCount * (int)sizeof(StvVertex)), sBatch, GL_STREAM_DRAW);
        glDrawArrays(GL_TRIANGLES, 0, sBatchCount);
    }
    if (sProfileGx) {
        u64 now = stvClockNs(CLOCK_MONOTONIC);
        sGxStateNs += submitStart - stateStart;
        sGxSubmitNs += now - submitStart;
        g_stvProfFlushNs += now - f0;
    }
    sDbgGlDraws++;
    sBatchCount = 0;
}

static inline void markDirty(u32 bits) {
    if (sBatchCount > 0) stvGxFlushBatch();
    setDirty(bits);
}

static void drawVertices(GXPrimitive prim, const StvVertex* verts, int count, int cpu_xformed) {
    if (count <= 0) return;
    u64 v0 = sProfileGx ? stvClockNs(CLOCK_MONOTONIC) : 0;
    u64 f0 = sProfileGx ? g_stvProfFlushNs : 0;
    sDbgDraws++;
    sDbgVerts += (u32)count;

    int can_batch_tri = (prim == GX_TRIANGLES || prim == GX_TRIANGLESTRIP || prim == GX_TRIANGLEFAN || prim == GX_QUADS);
    int need_gpu_mv = (!cpu_xformed) && (sTexGenSrc[0] < 4 || (sNumTexGens > 1 && sTexGenSrc[1] < 4));

    if (can_batch_tri && !need_gpu_mv) {
        int tri_verts = 0;
        if (prim == GX_TRIANGLES) tri_verts = (count / 3) * 3;
        else if (prim == GX_QUADS) tri_verts = (count / 4) * 6;
        else if (count >= 3) tri_verts = (count - 2) * 3;

        if (tri_verts <= 0) {
            return;
        }
        if (sBatchCount > 0 && (!sBatchCpuXform || sBatchCount + tri_verts > MAX_BATCH_VERTS)) {
            stvGxFlushBatch();
        }
        if (sBatchCount == 0 && !sBatchCpuXform) {
            sDirty |= DIRTY_MV;
        }
        sBatchCpuXform = 1;
        if (tri_verts <= MAX_BATCH_VERTS) {
            StvVertex* dst = &sBatch[sBatchCount];
            const int lit = (sNumChans > 0 && sChanEnable[0]);
            if (prim == GX_TRIANGLES && !cpu_xformed) {
                const float (*m)[4] = sPosMtx[sCurMtx];
                const float (*nm)[3] = sNrmMtx[sCurMtx];
#if defined(__aarch64__)
                const float32x4_t c0 = {m[0][0], m[1][0], m[2][0], 0.0f};
                const float32x4_t c1 = {m[0][1], m[1][1], m[2][1], 0.0f};
                const float32x4_t c2 = {m[0][2], m[1][2], m[2][2], 0.0f};
                const float32x4_t c3 = {m[0][3], m[1][3], m[2][3], 0.0f};
#else
                const float m00 = m[0][0], m01 = m[0][1], m02 = m[0][2], m03 = m[0][3];
                const float m10 = m[1][0], m11 = m[1][1], m12 = m[1][2], m13 = m[1][3];
                const float m20 = m[2][0], m21 = m[2][1], m22 = m[2][2], m23 = m[2][3];
#endif
                if (lit) {
                    const float r0l = nm[0][0]*nm[0][0] + nm[0][1]*nm[0][1] + nm[0][2]*nm[0][2];
                    const float r1l = nm[1][0]*nm[1][0] + nm[1][1]*nm[1][1] + nm[1][2]*nm[1][2];
                    const float r2l = nm[2][0]*nm[2][0] + nm[2][1]*nm[2][1] + nm[2][2]*nm[2][2];
                    const float d01 = nm[0][0]*nm[1][0] + nm[0][1]*nm[1][1] + nm[0][2]*nm[1][2];
                    const float d02 = nm[0][0]*nm[2][0] + nm[0][1]*nm[2][1] + nm[0][2]*nm[2][2];
                    const float d12 = nm[1][0]*nm[2][0] + nm[1][1]*nm[2][1] + nm[1][2]*nm[2][2];
                    const float tol = r0l * 1e-3f;
                    if (r0l > 1e-6f && fabsf(r1l - r0l) < tol && fabsf(r2l - r0l) < tol &&
                        fabsf(d01) < tol && fabsf(d02) < tol && fabsf(d12) < tol) {
                        const float invS = 1.0f / sqrtf(r0l);
                        const float sn00 = nm[0][0] * invS, sn01 = nm[0][1] * invS, sn02 = nm[0][2] * invS;
                        const float sn10 = nm[1][0] * invS, sn11 = nm[1][1] * invS, sn12 = nm[1][2] * invS;
                        const float sn20 = nm[2][0] * invS, sn21 = nm[2][1] * invS, sn22 = nm[2][2] * invS;
                        for (int i = 0; i < tri_verts; i++) {
                            const StvVertex* sv = &verts[i];
                            StvVertex* dv = &dst[i];
#if defined(__aarch64__)
                            float32x4_t p = vmlaq_n_f32(c3, c0, sv->pos[0]);
                            p = vmlaq_n_f32(p, c1, sv->pos[1]);
                            p = vmlaq_n_f32(p, c2, sv->pos[2]);
                            vst1q_f32(dv->pos, p);
#else
                            float x = sv->pos[0], y = sv->pos[1], z = sv->pos[2];
                            dv->pos[0] = m00 * x + m01 * y + m02 * z + m03;
                            dv->pos[1] = m10 * x + m11 * y + m12 * z + m13;
                            dv->pos[2] = m20 * x + m21 * y + m22 * z + m23;
#endif
                            float nx = (float)sv->nrm[0], ny = (float)sv->nrm[1], nz = (float)sv->nrm[2];
                            int ix = (int)(sn00 * nx + sn01 * ny + sn02 * nz);
                            int iy = (int)(sn10 * nx + sn11 * ny + sn12 * nz);
                            int iz = (int)(sn20 * nx + sn21 * ny + sn22 * nz);
                            dv->nrm[0] = (s8)(ix > 127 ? 127 : (ix < -127 ? -127 : ix));
                            dv->nrm[1] = (s8)(iy > 127 ? 127 : (iy < -127 ? -127 : iy));
                            dv->nrm[2] = (s8)(iz > 127 ? 127 : (iz < -127 ? -127 : iz));
                            dv->nrm[3] = 0;
                            memcpy(dv->col0, sv->col0, 20);
                        }
                    } else {
                        const float n00 = nm[0][0], n01 = nm[0][1], n02 = nm[0][2];
                        const float n10 = nm[1][0], n11 = nm[1][1], n12 = nm[1][2];
                        const float n20 = nm[2][0], n21 = nm[2][1], n22 = nm[2][2];
                        for (int i = 0; i < tri_verts; i++) {
                            const StvVertex* sv = &verts[i];
                            StvVertex* dv = &dst[i];
#if defined(__aarch64__)
                            float32x4_t p = vmlaq_n_f32(c3, c0, sv->pos[0]);
                            p = vmlaq_n_f32(p, c1, sv->pos[1]);
                            p = vmlaq_n_f32(p, c2, sv->pos[2]);
                            vst1q_f32(dv->pos, p);
#else
                            float x = sv->pos[0], y = sv->pos[1], z = sv->pos[2];
                            dv->pos[0] = m00 * x + m01 * y + m02 * z + m03;
                            dv->pos[1] = m10 * x + m11 * y + m12 * z + m13;
                            dv->pos[2] = m20 * x + m21 * y + m22 * z + m23;
#endif
                            float nx = sv->nrm[0] * (1.0f / 127.0f);
                            float ny = sv->nrm[1] * (1.0f / 127.0f);
                            float nz = sv->nrm[2] * (1.0f / 127.0f);
                            float tx = n00 * nx + n01 * ny + n02 * nz;
                            float ty = n10 * nx + n11 * ny + n12 * nz;
                            float tz = n20 * nx + n21 * ny + n22 * nz;
                            float len2 = tx * tx + ty * ty + tz * tz;
                            if (len2 > 1e-8f) {
                                float inv = 127.0f / sqrtf(len2);
                                int ix = (int)(tx * inv), iy = (int)(ty * inv), iz = (int)(tz * inv);
                                dv->nrm[0] = (s8)(ix > 127 ? 127 : (ix < -127 ? -127 : ix));
                                dv->nrm[1] = (s8)(iy > 127 ? 127 : (iy < -127 ? -127 : iy));
                                dv->nrm[2] = (s8)(iz > 127 ? 127 : (iz < -127 ? -127 : iz));
                                dv->nrm[3] = 0;
                            } else {
                                dv->nrm[0] = dv->nrm[1] = dv->nrm[2] = dv->nrm[3] = 0;
                            }
                            memcpy(dv->col0, sv->col0, 20);
                        }
                    }
                } else {
                    for (int i = 0; i < tri_verts; i++) {
                        const StvVertex* sv = &verts[i];
                        StvVertex* dv = &dst[i];
#if defined(__aarch64__)
                        float32x4_t p = vmlaq_n_f32(c3, c0, sv->pos[0]);
                        p = vmlaq_n_f32(p, c1, sv->pos[1]);
                        p = vmlaq_n_f32(p, c2, sv->pos[2]);
                        vst1q_f32(dv->pos, p);
#else
                        float x = sv->pos[0], y = sv->pos[1], z = sv->pos[2];
                        dv->pos[0] = m00 * x + m01 * y + m02 * z + m03;
                        dv->pos[1] = m10 * x + m11 * y + m12 * z + m13;
                        dv->pos[2] = m20 * x + m21 * y + m22 * z + m23;
#endif
                        memcpy(dv->nrm, sv->nrm, 24);
                    }
                }
            } else {
                if (prim == GX_TRIANGLES) {
                    memcpy(dst, verts, (size_t)tri_verts * sizeof(StvVertex));
                } else if (prim == GX_QUADS) {
                    int nq = count / 4;
                    for (int q = 0; q < nq; q++) {
                        const StvVertex* qv = verts + q * 4;
                        dst[0] = qv[0]; dst[1] = qv[1]; dst[2] = qv[2];
                        dst[3] = qv[0]; dst[4] = qv[2]; dst[5] = qv[3];
                        dst += 6;
                    }
                } else if (prim == GX_TRIANGLESTRIP) {
                    for (int i = 2; i < count; i++) {
                        if ((i & 1) == 0) {
                            dst[0] = verts[i - 2]; dst[1] = verts[i - 1]; dst[2] = verts[i];
                        } else {
                            dst[0] = verts[i - 1]; dst[1] = verts[i - 2]; dst[2] = verts[i];
                        }
                        dst += 3;
                    }
                } else { /* GX_TRIANGLEFAN */
                    for (int i = 2; i < count; i++) {
                        dst[0] = verts[0]; dst[1] = verts[i - 1]; dst[2] = verts[i];
                        dst += 3;
                    }
                }
                if (!cpu_xformed) {
                    StvVertex* xv = &sBatch[sBatchCount];
                    const float (*m)[4] = sPosMtx[sCurMtx];
                    const float m00 = m[0][0], m01 = m[0][1], m02 = m[0][2], m03 = m[0][3];
                    const float m10 = m[1][0], m11 = m[1][1], m12 = m[1][2], m13 = m[1][3];
                    const float m20 = m[2][0], m21 = m[2][1], m22 = m[2][2], m23 = m[2][3];
                    for (int i = 0; i < tri_verts; i++) {
                        float x = xv[i].pos[0], y = xv[i].pos[1], z = xv[i].pos[2];
                        xv[i].pos[0] = m00 * x + m01 * y + m02 * z + m03;
                        xv[i].pos[1] = m10 * x + m11 * y + m12 * z + m13;
                        xv[i].pos[2] = m20 * x + m21 * y + m22 * z + m23;
                        if (lit) {
                            const float (*nm)[3] = sNrmMtx[sCurMtx];
                            float nx = xv[i].nrm[0] * (1.0f / 127.0f);
                            float ny = xv[i].nrm[1] * (1.0f / 127.0f);
                            float nz = xv[i].nrm[2] * (1.0f / 127.0f);
                            float tx = nm[0][0] * nx + nm[0][1] * ny + nm[0][2] * nz;
                            float ty = nm[1][0] * nx + nm[1][1] * ny + nm[1][2] * nz;
                            float tz = nm[2][0] * nx + nm[2][1] * ny + nm[2][2] * nz;
                            float len2 = tx * tx + ty * ty + tz * tz;
                            if (len2 > 1e-8f) {
                                float inv = 127.0f / sqrtf(len2);
                                int ix = (int)(tx * inv), iy = (int)(ty * inv), iz = (int)(tz * inv);
                                xv[i].nrm[0] = (s8)(ix > 127 ? 127 : (ix < -127 ? -127 : ix));
                                xv[i].nrm[1] = (s8)(iy > 127 ? 127 : (iy < -127 ? -127 : iy));
                                xv[i].nrm[2] = (s8)(iz > 127 ? 127 : (iz < -127 ? -127 : iz));
                                xv[i].nrm[3] = 0;
                            } else {
                                xv[i].nrm[0] = xv[i].nrm[1] = xv[i].nrm[2] = xv[i].nrm[3] = 0;
                            }
                        }
                    }
                }
            }
            sBatchCount += tri_verts;
            if (sProfileGx) {
                u64 dt = stvClockNs(CLOCK_MONOTONIC) - v0;
                u64 df = g_stvProfFlushNs - f0;
                if (dt > df) g_stvProfVtxNs += dt - df;
            }
            return;
        }
    }

    /* Non-batchable fallback (lines, points, or GPU-MV texgen) */
    stvGxFlushBatch();
    stvEnsureInit();
    if (sBatchCpuXform != cpu_xformed || sBatchMtx != sCurMtx) {
        sDirty |= DIRTY_MV;
    }
    sBatchCpuXform = cpu_xformed;
    sBatchMtx = sCurMtx;
    u64 stateStart = sProfileGx ? stvClockNs(CLOCK_MONOTONIC) : 0;
    applyDirtyState(cpu_xformed, sCurMtx);
    u64 submitStart = sProfileGx ? stvClockNs(CLOCK_MONOTONIC) : 0;

    if (sClientArrays) {
        glBindBuffer(GL_ARRAY_BUFFER, sVbo);
        setVertexAttribPtrs(NULL);
        setDirty(DIRTY_GL_CTX);
    }
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(count * (int)sizeof(StvVertex)), verts, GL_STREAM_DRAW);
    if (prim == GX_QUADS) {
        int nq = count / 4;
        if (nq > 0) {
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, sEbo);
            glDrawElements(GL_TRIANGLES, nq * 6, GL_UNSIGNED_SHORT, 0);
        }
    } else {
        GLenum gp = GL_TRIANGLES;
        switch (prim) {
        case GX_TRIANGLES:     gp = GL_TRIANGLES; break;
        case GX_TRIANGLESTRIP: gp = GL_TRIANGLE_STRIP; break;
        case GX_TRIANGLEFAN:   gp = GL_TRIANGLE_FAN; break;
        case GX_LINES:         gp = GL_LINES; break;
        case GX_LINESTRIP:     gp = GL_LINE_STRIP; break;
        case GX_POINTS:        gp = GL_POINTS; break;
        default:               gp = GL_TRIANGLES; break;
        }
        glDrawArrays(gp, 0, count);
    }
    if (sProfileGx) {
        u64 now = stvClockNs(CLOCK_MONOTONIC);
        sGxStateNs += submitStart - stateStart;
        sGxSubmitNs += now - submitStart;
        u64 df = now - v0;
        u64 gl = now - stateStart;
        if (df > gl) g_stvProfVtxNs += df - gl;
    }
    sDbgGlDraws++;
}

/* --- Vertex decoding helpers (both stream BE and FIFO slots) --- */
static u32 read_be32_u(const u8* p) {
    return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3];
}
static u16 read_be16_u(const u8* p) {
    return (u16)(((u16)p[0] << 8) | p[1]);
}

static f32 read_comp(const u8* src, u32 type, u32 c, int le, f32 scale) {
    switch (type) {
    case GX_U8:  return (f32)src[c] * scale;
    case GX_S8:  return (f32)(s8)src[c] * scale;
    case GX_U16:
    case GX_S16: {
        u16 v;
        memcpy(&v, src + 2 * c, 2);
        if (!le) v = (u16)(v >> 8 | v << 8);
        return (type == GX_U16 ? (f32)v : (f32)(s16)v) * scale;
    }
    default: {
        u32 v;
        f32 f;
        memcpy(&v, src + 4 * c, 4);
        if (!le) v = v >> 24 | (v >> 8 & 0xFF00) | (v << 8 & 0xFF0000) | v << 24;
        memcpy(&f, &v, 4);
        return f;
    }
    }
}

static void read_color_bytes(const u8* src, u32 type, int le, u8 out[4]) {
    switch (type) {
    case GX_RGB565: {
        u16 v; memcpy(&v, src, 2);
        if (!le) v = (u16)(v >> 8 | v << 8);
        out[0] = (u8)(((v >> 11) & 0x1F) * 255 / 31);
        out[1] = (u8)(((v >> 5) & 0x3F) * 255 / 63);
        out[2] = (u8)((v & 0x1F) * 255 / 31);
        out[3] = 255;
        break;
    }
    case GX_RGB8:
        out[0] = src[0]; out[1] = src[1]; out[2] = src[2]; out[3] = 255;
        break;
    case GX_RGBX8:
        out[0] = src[0]; out[1] = src[1]; out[2] = src[2]; out[3] = 255;
        break;
    case GX_RGBA4: {
        u16 v; memcpy(&v, src, 2);
        if (!le) v = (u16)(v >> 8 | v << 8);
        out[0] = (u8)(((v >> 12) & 0xF) * 17);
        out[1] = (u8)(((v >> 8) & 0xF) * 17);
        out[2] = (u8)(((v >> 4) & 0xF) * 17);
        out[3] = (u8)((v & 0xF) * 17);
        break;
    }
    case GX_RGBA6: {
        u32 v = ((u32)src[0] << 16) | ((u32)src[1] << 8) | src[2];
        out[0] = (u8)(((v >> 18) & 0x3F) * 255 / 63);
        out[1] = (u8)(((v >> 12) & 0x3F) * 255 / 63);
        out[2] = (u8)(((v >> 6) & 0x3F) * 255 / 63);
        out[3] = (u8)((v & 0x3F) * 255 / 63);
        break;
    }
    case GX_RGBA8:
    default:
        out[0] = src[0]; out[1] = src[1]; out[2] = src[2]; out[3] = src[3];
        break;
    }
}

static u32 stream_type_size(u32 attr, u32 type) {
    if (attr < GX_VA_POS) return 1;
    if (attr == GX_VA_CLR0 || attr == GX_VA_CLR1) {
        switch (type) {
        case GX_RGB565:
        case GX_RGBA4: return 2;
        case GX_RGB8:
        case GX_RGBA6: return 3;
        default: return 4;
        }
    }
    switch (type) {
    case GX_U8:
    case GX_S8: return 1;
    case GX_U16:
    case GX_S16: return 2;
    case GX_F32: return 4;
    default: return 0;
    }
}

static u32 attr_cnt_count(u32 attr, u32 cnt) {
    if (attr < GX_VA_POS) return 1;
    if (attr == GX_VA_POS) return cnt == GX_POS_XY ? 2 : 3;
    if (attr == GX_VA_NRM) return cnt == GX_NRM_XYZ ? 3 : 9;
    if (attr == GX_VA_CLR0 || attr == GX_VA_CLR1) return 1;
    return cnt == GX_TEX_S ? 1 : 2;
}

static u32 stream_vtx_size(u32 fmt) {
    u32 sz = 0;
    for (u32 i = 0; i < NUM_ATTR; i++) {
        const StvAttrFmt* af = &sVat[fmt][i];
        switch (sVtxDesc[i]) {
        case GX_DIRECT:  sz += stream_type_size(i, af->type) * attr_cnt_count(i, af->cnt); break;
        case GX_INDEX8:  sz += (i == GX_VA_NRM && af->cnt == GX_NRM_NBT3) ? 3 : 1; break;
        case GX_INDEX16: sz += (i == GX_VA_NRM && af->cnt == GX_NRM_NBT3) ? 6 : 2; break;
        default: break;
        }
    }
    return sz;
}

static void xform_pos_nrm(u32 mtx, StvVertex* v) {
    if (mtx >= MAX_PNMTX) mtx = 0;
    const float (*m)[4] = sPosMtx[mtx];
    float x = v->pos[0], y = v->pos[1], z = v->pos[2];
    v->pos[0] = m[0][0] * x + m[0][1] * y + m[0][2] * z + m[0][3];
    v->pos[1] = m[1][0] * x + m[1][1] * y + m[1][2] * z + m[1][3];
    v->pos[2] = m[2][0] * x + m[2][1] * y + m[2][2] * z + m[2][3];
    const float (*nm)[3] = sNrmMtx[mtx];
    float nx = v->nrm[0] * (1.0f / 127.0f), ny = v->nrm[1] * (1.0f / 127.0f), nz = v->nrm[2] * (1.0f / 127.0f);
    float tx = nm[0][0] * nx + nm[0][1] * ny + nm[0][2] * nz;
    float ty = nm[1][0] * nx + nm[1][1] * ny + nm[1][2] * nz;
    float tz = nm[2][0] * nx + nm[2][1] * ny + nm[2][2] * nz;
    float len2 = tx * tx + ty * ty + tz * tz;
    if (len2 > 1e-8f) {
        float inv = 127.0f / sqrtf(len2);
        pack_nrm_s8(v->nrm, tx * inv * (1.0f / 127.0f), ty * inv * (1.0f / 127.0f), tz * inv * (1.0f / 127.0f));
    } else {
        v->nrm[0] = v->nrm[1] = v->nrm[2] = v->nrm[3] = 0;
    }
}

void stvGxDrawImmediateSlots(const PPCWGPipe* slots, u32 nslots, GXPrimitive prim, GXVtxFmt fmt, u16 count,
                             const u8* desc, const void* vat_opaque) {
    if (count == 0 || nslots == 0) return;
    u64 t0 = sProfileGx ? stvClockNs(CLOCK_MONOTONIC) : 0;
    u64 v0 = sProfileGx ? g_stvProfVtxNs : 0;
    u64 f0 = sProfileGx ? g_stvProfFlushNs : 0;
    if (count > MAX_VERTS) count = MAX_VERTS;
    const StvAttrFmt (*vat)[NUM_ATTR] = (const StvAttrFmt (*)[NUM_ATTR])vat_opaque;
    if (!vat) vat = sVat;
    if (!desc) desc = sVtxDesc;

    u32 per = nslots / count;
    if (per == 0) return;

    /* Determine how many slots direct color attributes occupy (4 for GXColor4u8/u8, 1 for GXColor1u32, 3 for GXColor3u8) */
    u32 non_clr_slots = 0;
    int clr_direct_cnt = 0;
    for (u32 a = 0; a < NUM_ATTR; a++) {
        if (desc[a] == GX_NONE) continue;
        if (a == GX_VA_CLR0 || a == GX_VA_CLR1) {
            if (desc[a] == GX_DIRECT) clr_direct_cnt++;
            else non_clr_slots += 1;
        } else if (desc[a] == GX_DIRECT) {
            non_clr_slots += attr_cnt_count(a, vat[fmt][a].cnt);
        } else {
            non_clr_slots += 1;
        }
    }
    u32 clr_slots = 1;
    if (clr_direct_cnt > 0 && per > non_clr_slots) {
        clr_slots = (per - non_clr_slots) / (u32)clr_direct_cnt;
        if (clr_slots == 0) clr_slots = 1;
    }

    int has_pnmtxidx = (desc[GX_VA_PNMTXIDX] == GX_DIRECT);
    for (u16 v = 0; v < count; v++) {
        const PPCWGPipe* s = slots + (u32)v * per;
        StvVertex* out = &sVerts[v];
        memset(out, 0, sizeof(*out));
        out->col0[0] = out->col0[1] = out->col0[2] = out->col0[3] = 255;
        u32 off = 0;
        u32 mtx = sCurMtx;

        for (u32 a = 0; a < NUM_ATTR && off < per; a++) {
            u8 d = desc[a];
            if (d == GX_NONE) continue;
            const StvAttrFmt* af = &vat[fmt][a];

            if (a < GX_VA_POS) {
                if (a == GX_VA_PNMTXIDX && d == GX_DIRECT) mtx = s[off].u8 / 3;
                off++;
                continue;
            }
            if (a == GX_VA_POS) {
                if (d == GX_DIRECT) {
                    u32 n = af->cnt == GX_POS_XY ? 2 : 3;
                    f32 scale = 1.0f / (f32)(1u << af->frac);
                    for (u32 c = 0; c < n && off + c < per; c++) {
                        switch (af->type) {
                        case GX_U8:  out->pos[c] = (f32)s[off + c].u8 * scale; break;
                        case GX_S8:  out->pos[c] = (f32)s[off + c].s8 * scale; break;
                        case GX_U16: out->pos[c] = (f32)s[off + c].u16 * scale; break;
                        case GX_S16: out->pos[c] = (f32)s[off + c].s16 * scale; break;
                        default:     out->pos[c] = s[off + c].f32; break;
                        }
                    }
                    off += n;
                } else {
                    u32 idx = (d == GX_INDEX8) ? s[off].u8 : s[off].u16;
                    off++;
                    if (sArrays[GX_VA_POS].data && sArrays[GX_VA_POS].stride) {
                        const u8* src = sArrays[GX_VA_POS].data + (size_t)idx * sArrays[GX_VA_POS].stride;
                        u32 n = af->cnt == GX_POS_XY ? 2 : 3;
                        f32 scale = 1.0f / (f32)(1u << af->frac);
                        for (u32 c = 0; c < n; c++) {
                            out->pos[c] = read_comp(src, af->type, c, sArrays[GX_VA_POS].le, scale);
                        }
                    }
                }
            } else if (a == GX_VA_NRM) {
                float nv[3] = {0.0f, 0.0f, 0.0f};
                if (d == GX_DIRECT) {
                    u32 n = (af->cnt == GX_NRM_XYZ) ? 3 : 9;
                    f32 scale = (af->type == GX_S8) ? (1.0f / 64.0f) : ((af->type == GX_S16) ? (1.0f / 16384.0f) : 1.0f);
                    for (u32 c = 0; c < 3 && off + c < per; c++) {
                        switch (af->type) {
                        case GX_S8:  nv[c] = (f32)s[off + c].s8 * scale; break;
                        case GX_S16: nv[c] = (f32)s[off + c].s16 * scale; break;
                        default:     nv[c] = s[off + c].f32; break;
                        }
                    }
                    off += n;
                } else {
                    u32 idx = (d == GX_INDEX8) ? s[off].u8 : s[off].u16;
                    off++;
                    if (sArrays[GX_VA_NRM].data && sArrays[GX_VA_NRM].stride) {
                        const u8* src = sArrays[GX_VA_NRM].data + (size_t)idx * sArrays[GX_VA_NRM].stride;
                        f32 scale = (af->type == GX_S8) ? (1.0f / 64.0f) : ((af->type == GX_S16) ? (1.0f / 16384.0f) : 1.0f);
                        for (u32 c = 0; c < 3; c++) {
                            nv[c] = read_comp(src, af->type, c, sArrays[GX_VA_NRM].le, scale);
                        }
                    }
                }
                pack_nrm_s8(out->nrm, nv[0], nv[1], nv[2]);
            } else if (a == GX_VA_CLR0 || a == GX_VA_CLR1) {
                u8 tmp[4] = {255, 255, 255, 255};
                if (d == GX_DIRECT) {
                    if (clr_slots >= 4 && off + 3 < per) {
                        tmp[0] = s[off].u8; tmp[1] = s[off + 1].u8; tmp[2] = s[off + 2].u8; tmp[3] = s[off + 3].u8;
                    } else if (clr_slots == 3 && off + 2 < per) {
                        tmp[0] = s[off].u8; tmp[1] = s[off + 1].u8; tmp[2] = s[off + 2].u8; tmp[3] = 255;
                    } else {
                        u32 c = s[off].u32;
                        tmp[0] = (u8)((c >> 24) & 0xFF); tmp[1] = (u8)((c >> 16) & 0xFF);
                        tmp[2] = (u8)((c >> 8) & 0xFF);  tmp[3] = (u8)(c & 0xFF);
                    }
                    off += clr_slots;
                } else {
                    u32 idx = (d == GX_INDEX8) ? s[off].u8 : s[off].u16;
                    off++;
                    if (sArrays[a].data && sArrays[a].stride) {
                        const u8* src = sArrays[a].data + (size_t)idx * sArrays[a].stride;
                        read_color_bytes(src, af->type, sArrays[a].le, tmp);
                    }
                }
                if (a == GX_VA_CLR0) memcpy(out->col0, tmp, 4);
            } else if (a >= GX_VA_TEX0 && a <= GX_VA_TEX7) {
                u32 ti = a - GX_VA_TEX0;
                float uv[2] = {0.0f, 0.0f};
                if (d == GX_DIRECT) {
                    u32 n = af->cnt == GX_TEX_S ? 1 : 2;
                    f32 scale = 1.0f / (f32)(1u << af->frac);
                    for (u32 c = 0; c < n && off + c < per; c++) {
                        switch (af->type) {
                        case GX_U8:  uv[c] = (f32)s[off + c].u8 * scale; break;
                        case GX_S8:  uv[c] = (f32)s[off + c].s8 * scale; break;
                        case GX_U16: uv[c] = (f32)s[off + c].u16 * scale; break;
                        case GX_S16: uv[c] = (f32)s[off + c].s16 * scale; break;
                        default:     uv[c] = s[off + c].f32; break;
                        }
                    }
                    off += n;
                } else {
                    u32 idx = (d == GX_INDEX8) ? s[off].u8 : s[off].u16;
                    off++;
                    if (sArrays[a].data && sArrays[a].stride) {
                        const u8* src = sArrays[a].data + (size_t)idx * sArrays[a].stride;
                        u32 n = af->cnt == GX_TEX_S ? 1 : 2;
                        f32 scale = 1.0f / (f32)(1u << af->frac);
                        for (u32 c = 0; c < n; c++) {
                            uv[c] = read_comp(src, af->type, c, sArrays[a].le, scale);
                        }
                    }
                }
                if (ti == 0) { out->uv0[0] = uv[0]; out->uv0[1] = uv[1]; }
                else if (ti == 1) { out->uv1[0] = uv[0]; out->uv1[1] = uv[1]; }
            }
        }
        if (has_pnmtxidx) xform_pos_nrm(mtx, out);
    }

    drawVertices(prim, sVerts, count, has_pnmtxidx);
    if (sProfileGx) {
        u64 dt = stvClockNs(CLOCK_MONOTONIC) - t0;
        u64 sub = (g_stvProfVtxNs - v0) + (g_stvProfFlushNs - f0);
        if (dt > sub) g_stvProfVtxNs += dt - sub;
    }
}

typedef struct {
    u8 attr, desc, cnt, type, ncomp, elem_sz, idx_bytes;
    f32 scale;
    const u8* arr_data;
    u32 arr_stride;
    int arr_le;
} StvStreamAttr;

static StvStreamAttr sStreamAttr[GX_MAX_VTXFMT][12];
static u8 sStreamAttrCnt[GX_MAX_VTXFMT];
static int sStreamLayoutDirty = 1;

static void rebuildStreamLayout(u32 fmt) {
    u8 cnt = 0;
    for (u32 a = 0; a < NUM_ATTR; a++) {
        u8 d = sVtxDesc[a];
        if (d == GX_NONE) continue;
        const StvAttrFmt* af = &sVat[fmt][a];
        StvStreamAttr* sa = &sStreamAttr[fmt][cnt++];
        sa->attr = (u8)a;
        sa->desc = d;
        sa->cnt = af->cnt;
        sa->type = af->type;
        sa->ncomp = (u8)attr_cnt_count(a, af->cnt);
        sa->elem_sz = (u8)stream_type_size(a, af->type);
        sa->idx_bytes = (d == GX_INDEX8) ? ((a == GX_VA_NRM && af->cnt == GX_NRM_NBT3) ? 3 : 1)
                                         : ((a == GX_VA_NRM && af->cnt == GX_NRM_NBT3) ? 6 : 2);
        if (a == GX_VA_NRM) {
            sa->scale = (af->type == GX_S8) ? (1.0f / 64.0f) : ((af->type == GX_S16) ? (1.0f / 16384.0f) : 1.0f);
        } else {
            sa->scale = 1.0f / (f32)(1u << af->frac);
        }
        sa->arr_data = sArrays[a].data;
        sa->arr_stride = sArrays[a].stride;
        sa->arr_le = sArrays[a].le;
    }
    sStreamAttrCnt[fmt] = cnt;
}

static void draw_stream_verts(GXPrimitive prim, const u8* data, u32 count, u32 vsize, u32 fmt) {
    if (count == 0 || vsize == 0) return;
    if (count > MAX_VERTS) count = MAX_VERTS;
    if (sStreamLayoutDirty) {
        for (u32 f = 0; f < GX_MAX_VTXFMT; f++) sStreamAttrCnt[f] = 0xFF;
        sStreamLayoutDirty = 0;
    }
    if (sStreamAttrCnt[fmt] == 0xFF) {
        rebuildStreamLayout(fmt);
    }
    const StvStreamAttr* attrs = sStreamAttr[fmt];
    const u32 na = sStreamAttrCnt[fmt];
    const int has_pnmtxidx = (sVtxDesc[GX_VA_PNMTXIDX] == GX_DIRECT);

    for (u32 v = 0; v < count; v++) {
        const u8* vtx = data + v * vsize;
        StvVertex* out = &sVerts[v];
        out->pos[0] = out->pos[1] = out->pos[2] = 0.0f;
        out->nrm[0] = out->nrm[1] = 0; out->nrm[2] = 127; out->nrm[3] = 0;
        out->col0[0] = out->col0[1] = out->col0[2] = out->col0[3] = 255;
        out->uv0[0] = out->uv0[1] = 0.0f;
        out->uv1[0] = out->uv1[1] = 0.0f;
        u32 off = 0;
        u32 mtx = sCurMtx;

        for (u32 k = 0; k < na; k++) {
            const StvStreamAttr* sa = &attrs[k];
            const u32 a = sa->attr;
            const u8 d = sa->desc;

            if (a < GX_VA_POS) {
                if (d == GX_DIRECT) {
                    if (a == GX_VA_PNMTXIDX) mtx = vtx[off] / 3;
                    off += 1;
                } else {
                    off += (d == GX_INDEX8) ? 1 : 2;
                }
            } else if (a == GX_VA_POS) {
                const u32 n = sa->ncomp;
                if (d == GX_DIRECT) {
                    for (u32 c = 0; c < n; c++) out->pos[c] = read_comp(vtx + off, sa->type, c, 0, sa->scale);
                    off += (u32)sa->elem_sz * n;
                } else {
                    u32 idx = (d == GX_INDEX8) ? vtx[off] : read_be16_u(vtx + off);
                    off += sa->idx_bytes;
                    const u8* arr = sArrays[GX_VA_POS].data;
                    if (arr && sArrays[GX_VA_POS].stride) {
                        const u8* src = arr + (size_t)idx * sArrays[GX_VA_POS].stride;
                        for (u32 c = 0; c < n; c++) out->pos[c] = read_comp(src, sa->type, c, sArrays[GX_VA_POS].le, sa->scale);
                    }
                }
            } else if (a == GX_VA_NRM) {
                float nv[3] = {0.0f, 0.0f, 1.0f};
                if (d == GX_DIRECT) {
                    for (u32 c = 0; c < 3; c++) nv[c] = read_comp(vtx + off, sa->type, c, 0, sa->scale);
                    off += (u32)sa->elem_sz * sa->ncomp;
                } else {
                    u32 idx = (d == GX_INDEX8) ? vtx[off] : read_be16_u(vtx + off);
                    off += sa->idx_bytes;
                    const u8* arr = sArrays[GX_VA_NRM].data;
                    if (arr && sArrays[GX_VA_NRM].stride) {
                        const u8* src = arr + (size_t)idx * sArrays[GX_VA_NRM].stride;
                        for (u32 c = 0; c < 3; c++) nv[c] = read_comp(src, sa->type, c, sArrays[GX_VA_NRM].le, sa->scale);
                    }
                }
                pack_nrm_s8(out->nrm, nv[0], nv[1], nv[2]);
            } else if (a == GX_VA_CLR0 || a == GX_VA_CLR1) {
                u8 tmp[4] = {255, 255, 255, 255};
                if (d == GX_DIRECT) {
                    read_color_bytes(vtx + off, sa->type, 0, tmp);
                    off += sa->elem_sz;
                } else {
                    u32 idx = (d == GX_INDEX8) ? vtx[off] : read_be16_u(vtx + off);
                    off += sa->idx_bytes;
                    const u8* arr = sArrays[a].data;
                    if (arr && sArrays[a].stride) {
                        const u8* src = arr + (size_t)idx * sArrays[a].stride;
                        read_color_bytes(src, sa->type, sArrays[a].le, tmp);
                    }
                }
                if (a == GX_VA_CLR0) memcpy(out->col0, tmp, 4);
            } else if (a >= GX_VA_TEX0 && a <= GX_VA_TEX7) {
                const u32 ti = a - GX_VA_TEX0;
                const u32 n = sa->ncomp;
                float uv[2] = {0.0f, 0.0f};
                if (d == GX_DIRECT) {
                    for (u32 c = 0; c < n; c++) uv[c] = read_comp(vtx + off, sa->type, c, 0, sa->scale);
                    off += (u32)sa->elem_sz * n;
                } else {
                    u32 idx = (d == GX_INDEX8) ? vtx[off] : read_be16_u(vtx + off);
                    off += sa->idx_bytes;
                    const u8* arr = sArrays[a].data;
                    if (arr && sArrays[a].stride) {
                        const u8* src = arr + (size_t)idx * sArrays[a].stride;
                        for (u32 c = 0; c < n; c++) uv[c] = read_comp(src, sa->type, c, sArrays[a].le, sa->scale);
                    }
                }
                if (ti == 0) { out->uv0[0] = uv[0]; out->uv0[1] = uv[1]; }
                else if (ti == 1) { out->uv1[0] = uv[0]; out->uv1[1] = uv[1]; }
            }
        }
        if (has_pnmtxidx) xform_pos_nrm(mtx, out);
    }

    drawVertices(prim, sVerts, (int)count, has_pnmtxidx);
}

#define DISC_DL_CACHE_SIZE 16384
typedef struct {
    const u8* data;
    u32 nbytes, fmt_hash, tag32;
    const u8 *arr_pos, *arr_nrm, *arr_clr, *arr_tex0;
    StvVertex* tris;
    int tri_count;
    int occupied;
    u32 use_tick;
} StvDiscDlEntry;

static StvDiscDlEntry sDiscDlCache[DISC_DL_CACHE_SIZE];
static u32 sFmtHash = 1;
static int sFmtHashDirty = 1;
static u32 sActiveAttrMask = (1u << GX_VA_POS);
static u32 sDlUseTick = 0;
static StvVertex* sDlScratch = NULL;
static int sDlScratchCap = 0;

static void updateFmtHash(void) {
    u32 h = 2166136261u;
    u32 mask = sActiveAttrMask;
    while (mask) {
        u32 i = (u32)__builtin_ctz(mask);
        mask &= mask - 1;
        h ^= (i << 8) | sVtxDesc[i];
        h *= 16777619u;
        for (u32 f = 0; f < GX_MAX_VTXFMT; f++) {
            h ^= (u32)sVat[f][i].cnt | ((u32)sVat[f][i].type << 8) | ((u32)sVat[f][i].frac << 16);
            h *= 16777619u;
        }
    }
    sFmtHash = h;
    sFmtHashDirty = 0;
}

static inline u32 dl_tag32(const u8* data, u32 nbytes) {
    u32 a = 0, b = 0;
    if (nbytes >= 4) memcpy(&a, data, 4);
    if (nbytes >= 8) memcpy(&b, data + nbytes - 4, 4);
    return nbytes ^ a ^ (b * 16777619u);
}

static void appendExpandedTris(StvVertex** buf, int* cnt, int* cap, GXPrimitive prim, const StvVertex* verts, int count) {
    int add = 0;
    if (prim == GX_TRIANGLES) add = (count / 3) * 3;
    else if (prim == GX_QUADS) add = (count / 4) * 6;
    else if (prim == GX_TRIANGLESTRIP || prim == GX_TRIANGLEFAN) add = (count >= 3) ? (count - 2) * 3 : 0;
    if (add <= 0) return;
    if (*cnt + add > *cap) {
        int nc = *cap ? *cap * 2 : 64;
        while (nc < *cnt + add) nc *= 2;
        *buf = (StvVertex*)realloc(*buf, (size_t)nc * sizeof(StvVertex));
        *cap = nc;
    }
    StvVertex* dst = *buf + *cnt;
    if (prim == GX_TRIANGLES) {
        memcpy(dst, verts, (size_t)add * sizeof(StvVertex));
    } else if (prim == GX_QUADS) {
        int nq = count / 4;
        for (int q = 0; q < nq; q++) {
            const StvVertex* qv = verts + q * 4;
            dst[0] = qv[0]; dst[1] = qv[1]; dst[2] = qv[2];
            dst[3] = qv[0]; dst[4] = qv[2]; dst[5] = qv[3];
            dst += 6;
        }
    } else if (prim == GX_TRIANGLESTRIP) {
        for (int i = 2; i < count; i++) {
            if ((i & 1) == 0) { dst[0] = verts[i - 2]; dst[1] = verts[i - 1]; dst[2] = verts[i]; }
            else              { dst[0] = verts[i - 1]; dst[1] = verts[i - 2]; dst[2] = verts[i]; }
            dst += 3;
        }
    } else {
        for (int i = 2; i < count; i++) {
            dst[0] = verts[0]; dst[1] = verts[i - 1]; dst[2] = verts[i];
            dst += 3;
        }
    }
    *cnt += add;
}

static void decode_stream_verts_only(const u8* data, u32 count, u32 vsize, u32 fmt) {
    if (count > MAX_VERTS) count = MAX_VERTS;
    if (sStreamLayoutDirty) {
        for (u32 f = 0; f < GX_MAX_VTXFMT; f++) sStreamAttrCnt[f] = 0xFF;
        sStreamLayoutDirty = 0;
    }
    if (sStreamAttrCnt[fmt] == 0xFF) rebuildStreamLayout(fmt);
    const StvStreamAttr* attrs = sStreamAttr[fmt];
    const u32 na = sStreamAttrCnt[fmt];

    for (u32 v = 0; v < count; v++) {
        const u8* vtx = data + v * vsize;
        StvVertex* out = &sVerts[v];
        out->pos[0] = out->pos[1] = out->pos[2] = 0.0f;
        out->nrm[0] = out->nrm[1] = 0; out->nrm[2] = 127; out->nrm[3] = 0;
        out->col0[0] = out->col0[1] = out->col0[2] = out->col0[3] = 255;
        out->uv0[0] = out->uv0[1] = 0.0f;
        out->uv1[0] = out->uv1[1] = 0.0f;
        u32 off = 0;

        for (u32 k = 0; k < na; k++) {
            const StvStreamAttr* sa = &attrs[k];
            const u32 a = sa->attr;
            const u8 d = sa->desc;

            if (a < GX_VA_POS) {
                off += (d == GX_DIRECT || d == GX_INDEX8) ? 1 : 2;
            } else if (a == GX_VA_POS) {
                const u32 n = sa->ncomp;
                if (d == GX_DIRECT) {
                    for (u32 c = 0; c < n; c++) out->pos[c] = read_comp(vtx + off, sa->type, c, 0, sa->scale);
                    off += (u32)sa->elem_sz * n;
                } else {
                    u32 idx = (d == GX_INDEX8) ? vtx[off] : read_be16_u(vtx + off);
                    off += sa->idx_bytes;
                    const u8* arr = sArrays[GX_VA_POS].data;
                    if (arr && sArrays[GX_VA_POS].stride) {
                        const u8* src = arr + (size_t)idx * sArrays[GX_VA_POS].stride;
                        for (u32 c = 0; c < n; c++) out->pos[c] = read_comp(src, sa->type, c, sArrays[GX_VA_POS].le, sa->scale);
                    }
                }
            } else if (a == GX_VA_NRM) {
                float nv[3] = {0.0f, 0.0f, 1.0f};
                if (d == GX_DIRECT) {
                    for (u32 c = 0; c < 3; c++) nv[c] = read_comp(vtx + off, sa->type, c, 0, sa->scale);
                    off += (u32)sa->elem_sz * sa->ncomp;
                } else {
                    u32 idx = (d == GX_INDEX8) ? vtx[off] : read_be16_u(vtx + off);
                    off += sa->idx_bytes;
                    const u8* arr = sArrays[GX_VA_NRM].data;
                    if (arr && sArrays[GX_VA_NRM].stride) {
                        const u8* src = arr + (size_t)idx * sArrays[GX_VA_NRM].stride;
                        for (u32 c = 0; c < 3; c++) nv[c] = read_comp(src, sa->type, c, sArrays[GX_VA_NRM].le, sa->scale);
                    }
                }
                pack_nrm_s8(out->nrm, nv[0], nv[1], nv[2]);
            } else if (a == GX_VA_CLR0 || a == GX_VA_CLR1) {
                u8 tmp[4] = {255, 255, 255, 255};
                if (d == GX_DIRECT) {
                    read_color_bytes(vtx + off, sa->type, 0, tmp);
                    off += sa->elem_sz;
                } else {
                    u32 idx = (d == GX_INDEX8) ? vtx[off] : read_be16_u(vtx + off);
                    off += sa->idx_bytes;
                    const u8* arr = sArrays[a].data;
                    if (arr && sArrays[a].stride) {
                        const u8* src = arr + (size_t)idx * sArrays[a].stride;
                        read_color_bytes(src, sa->type, sArrays[a].le, tmp);
                    }
                }
                if (a == GX_VA_CLR0) memcpy(out->col0, tmp, 4);
            } else if (a >= GX_VA_TEX0 && a <= GX_VA_TEX7) {
                const u32 ti = a - GX_VA_TEX0;
                const u32 n = sa->ncomp;
                float uv[2] = {0.0f, 0.0f};
                if (d == GX_DIRECT) {
                    for (u32 c = 0; c < n; c++) uv[c] = read_comp(vtx + off, sa->type, c, 0, sa->scale);
                    off += (u32)sa->elem_sz * n;
                } else {
                    u32 idx = (d == GX_INDEX8) ? vtx[off] : read_be16_u(vtx + off);
                    off += sa->idx_bytes;
                    const u8* arr = sArrays[a].data;
                    if (arr && sArrays[a].stride) {
                        const u8* src = arr + (size_t)idx * sArrays[a].stride;
                        for (u32 c = 0; c < n; c++) uv[c] = read_comp(src, sa->type, c, sArrays[a].le, sa->scale);
                    }
                }
                if (ti == 0) { out->uv0[0] = uv[0]; out->uv0[1] = uv[1]; }
                else if (ti == 1) { out->uv1[0] = uv[0]; out->uv1[1] = uv[1]; }
            }
        }
    }
}

static StvDiscDlEntry* lookupDiscDlCache(const u8* data, u32 nbytes, u32 tag, u32* outBaseIdx) {
    u32 h = (u32)(((uintptr_t)data >> 4) * 2654435761u) ^ nbytes ^ sFmtHash;
    u32 baseIdx = h & (DISC_DL_CACHE_SIZE - 1);
    *outBaseIdx = baseIdx;
    sDlUseTick++;
    for (u32 probe = 0; probe < 8; probe++) {
        StvDiscDlEntry* e = &sDiscDlCache[(baseIdx + probe) & (DISC_DL_CACHE_SIZE - 1)];
        if (!e->occupied) break;
        if (e->data == data && e->nbytes == nbytes &&
            e->fmt_hash == sFmtHash && e->tag32 == tag &&
            e->arr_pos == sArrays[GX_VA_POS].data && e->arr_nrm == sArrays[GX_VA_NRM].data &&
            e->arr_clr == sArrays[GX_VA_CLR0].data && e->arr_tex0 == sArrays[GX_VA_TEX0].data) {
            e->use_tick = sDlUseTick;
            sDbgDlHit++;
            return e;
        }
    }
    return NULL;
}

static void storeDiscDlCache(const u8* data, u32 nbytes, u32 tag, u32 baseIdx, int cCnt) {
    StvDiscDlEntry* dst = NULL;
    for (u32 probe = 0; probe < 8; probe++) {
        StvDiscDlEntry* cand = &sDiscDlCache[(baseIdx + probe) & (DISC_DL_CACHE_SIZE - 1)];
        if (!cand->occupied) { dst = cand; break; }
        if (!dst || cand->use_tick < dst->use_tick) dst = cand;
    }
    free(dst->tris);
    dst->tris = NULL;
    if (cCnt > 0) {
        dst->tris = (StvVertex*)malloc((size_t)cCnt * sizeof(StvVertex));
        if (dst->tris) memcpy(dst->tris, sDlScratch, (size_t)cCnt * sizeof(StvVertex));
    }
    dst->data = data; dst->nbytes = nbytes; dst->fmt_hash = sFmtHash; dst->tag32 = tag;
    dst->arr_pos = sArrays[GX_VA_POS].data; dst->arr_nrm = sArrays[GX_VA_NRM].data;
    dst->arr_clr = sArrays[GX_VA_CLR0].data; dst->arr_tex0 = sArrays[GX_VA_TEX0].data;
    dst->tri_count = dst->tris ? cCnt : 0; dst->occupied = 1; dst->use_tick = sDlUseTick;
}

static void parseDiscDlIntoScratch(const u8* data, u32 nbytes, int* canCache, int* cCnt) {
    const u8* p = data;
    const u8* end = data + nbytes;
    while (p < end) {
        u8 cmd = *p++;
        u8 op = cmd & 0xF8;
        if (cmd == 0x00 || cmd == 0x48) continue;
        if (cmd == 0x08) {
            if (end - p < 5) break;
            p += 5;
        } else if (cmd == 0x10) {
            *cCnt = 0;
            *canCache = 0;
            if (end - p < 4) break;
            u32 hdr = read_be32_u(p); p += 4;
            u32 count = ((hdr >> 16) & 0xFFFF) + 1;
            u32 addr = hdr & 0xFFFF;
            if ((u64)(end - p) < (u64)count * 4) break;
            if (addr < 0x78 && addr % 12 == 0 && count == 12) {
                f32* flat = &sPosMtx[addr / 12][0][0];
                for (u32 i = 0; i < 12; i++) flat[i] = read_comp(p, GX_F32, i, 0, 1.0f);
            } else if (addr >= 0x400 && addr < 0x45A && (addr - 0x400) % 9 == 0 && count == 9) {
                f32* flat = &sNrmMtx[(addr - 0x400) / 9][0][0];
                for (u32 i = 0; i < 9; i++) flat[i] = read_comp(p, GX_F32, i, 0, 1.0f);
            } else if (addr == 0x1018 && count >= 1) {
                sCurMtx = (p[3] & 0x3F) / 3;
                if (sCurMtx >= MAX_PNMTX) sCurMtx = 0;
            }
            p += count * 4;
        } else if (op == 0x20 || op == 0x28 || op == 0x30 || op == 0x38) {
            if (end - p < 4) break;
            p += 4;
        } else if (cmd == 0x40) {
            if (end - p < 8) break;
            p += 8;
        } else if (cmd == 0x61) {
            if (end - p < 4) break;
            p += 4;
        } else if (cmd >= 0x80 && cmd < 0xC0) {
            u32 fmt = cmd & 7;
            GXPrimitive prim = (GXPrimitive)(cmd & 0xF8);
            if (end - p < 2) break;
            u32 count = read_be16_u(p); p += 2;
            u32 vsize = stream_vtx_size(fmt);
            if ((u64)count * vsize > (u64)(end - p)) break;
            if (*canCache && (prim == GX_TRIANGLES || prim == GX_TRIANGLESTRIP || prim == GX_TRIANGLEFAN || prim == GX_QUADS)) {
                decode_stream_verts_only(p, count, vsize, fmt);
                u32 vc = count > MAX_VERTS ? MAX_VERTS : count;
                appendExpandedTris(&sDlScratch, cCnt, &sDlScratchCap, prim, sVerts, (int)vc);
            } else {
                if (*cCnt > 0) {
                    drawVertices(GX_TRIANGLES, sDlScratch, *cCnt, 0);
                    *cCnt = 0;
                }
                *canCache = 0;
                draw_stream_verts(prim, p, count, vsize, fmt);
            }
            p += count * vsize;
        } else {
            break;
        }
    }
}

void stvGxCallDiscDL(const u8* data, u32 nbytes) {
    u64 t0 = sProfileGx ? stvClockNs(CLOCK_MONOTONIC) : 0;
    u64 v0 = sProfileGx ? g_stvProfVtxNs : 0;
    u64 f0 = sProfileGx ? g_stvProfFlushNs : 0;
    if (sFmtHashDirty) updateFmtHash();
    int canCache = (sVtxDesc[GX_VA_PNMTXIDX] == GX_NONE);
    u32 tag = 0;
    u32 baseIdx = 0;
    if (canCache) {
        tag = portGXIsDiscBlobPtr(data) ? (nbytes ^ portGXBlobEpoch()) : dl_tag32(data, nbytes);
        StvDiscDlEntry* e = lookupDiscDlCache(data, nbytes, tag, &baseIdx);
        if (e) {
            if (e->tri_count > 0) drawVertices(GX_TRIANGLES, e->tris, e->tri_count, 0);
            if (sProfileGx) {
                u64 dt = stvClockNs(CLOCK_MONOTONIC) - t0;
                u64 sub = (g_stvProfVtxNs - v0) + (g_stvProfFlushNs - f0);
                if (dt > sub) g_stvProfDlNs += dt - sub;
            }
            return;
        }
        sDbgDlMiss++;
    }

    int cCnt = 0;
    parseDiscDlIntoScratch(data, nbytes, &canCache, &cCnt);
    if (canCache) {
        storeDiscDlCache(data, nbytes, tag, baseIdx, cCnt);
        if (cCnt > 0) drawVertices(GX_TRIANGLES, sDlScratch, cCnt, 0);
    }
    if (sProfileGx) {
        u64 dt = stvClockNs(CLOCK_MONOTONIC) - t0;
        u64 sub = (g_stvProfVtxNs - v0) + (g_stvProfFlushNs - f0);
        if (dt > sub) g_stvProfDlNs += dt - sub;
    }
}

static const void* sMeshKey = NULL;
static u32 sMeshDlCount = 0;
static u32 sMeshTag = 0;
static u32 sMeshBaseIdx = 0;
static int sMeshCanCache = 0;
static int sMeshVertCnt = 0;
static u64 sMeshProfT0 = 0, sMeshProfV0 = 0, sMeshProfF0 = 0;

int stvGxCallPackedMeshHit(const void* meshKey, u32 dlCount) {
    u64 t0 = sProfileGx ? stvClockNs(CLOCK_MONOTONIC) : 0;
    u64 v0 = sProfileGx ? g_stvProfVtxNs : 0;
    u64 f0 = sProfileGx ? g_stvProfFlushNs : 0;
    if (g_stvImmPending) stvGxFlush();
    if (sFmtHashDirty) updateFmtHash();
    if (sVtxDesc[GX_VA_PNMTXIDX] != GX_NONE) return 0;
    u32 tag = dlCount ^ portGXBlobEpoch();
    u32 baseIdx = 0;
    StvDiscDlEntry* e = lookupDiscDlCache((const u8*)meshKey, dlCount, tag, &baseIdx);
    if (!e) return 0;
    if (e->tri_count > 0) drawVertices(GX_TRIANGLES, e->tris, e->tri_count, 0);
    if (sProfileGx) {
        u64 dt = stvClockNs(CLOCK_MONOTONIC) - t0;
        u64 sub = (g_stvProfVtxNs - v0) + (g_stvProfFlushNs - f0);
        if (dt > sub) g_stvProfDlNs += dt - sub;
    }
    return 1;
}

void stvGxBeginPackedMesh(const void* meshKey, u32 dlCount) {
    sMeshProfT0 = sProfileGx ? stvClockNs(CLOCK_MONOTONIC) : 0;
    sMeshProfV0 = sProfileGx ? g_stvProfVtxNs : 0;
    sMeshProfF0 = sProfileGx ? g_stvProfFlushNs : 0;
    if (sFmtHashDirty) updateFmtHash();
    sMeshKey = meshKey;
    sMeshDlCount = dlCount;
    sMeshTag = dlCount ^ portGXBlobEpoch();
    u32 h = (u32)(((uintptr_t)meshKey >> 4) * 2654435761u) ^ dlCount ^ sFmtHash;
    sMeshBaseIdx = h & (DISC_DL_CACHE_SIZE - 1);
    sMeshCanCache = (sVtxDesc[GX_VA_PNMTXIDX] == GX_NONE);
    sMeshVertCnt = 0;
    if (sMeshCanCache) sDbgDlMiss++;
}

void stvGxAccumPackedDL(const u8* data, u32 nbytes) {
    if (!data || nbytes == 0) return;
    parseDiscDlIntoScratch(data, nbytes, &sMeshCanCache, &sMeshVertCnt);
}

void stvGxEndPackedMesh(void) {
    if (sMeshCanCache) {
        storeDiscDlCache((const u8*)sMeshKey, sMeshDlCount, sMeshTag, sMeshBaseIdx, sMeshVertCnt);
        if (sMeshVertCnt > 0) drawVertices(GX_TRIANGLES, sDlScratch, sMeshVertCnt, 0);
    }
    if (sProfileGx) {
        u64 dt = stvClockNs(CLOCK_MONOTONIC) - sMeshProfT0;
        u64 sub = (g_stvProfVtxNs - sMeshProfV0) + (g_stvProfFlushNs - sMeshProfF0);
        if (dt > sub) g_stvProfDlNs += dt - sub;
    }
}

/* --- Built Display List state+draw recorder --- */
typedef enum {
    DL_CMD_DRAW = 1,
    DL_CMD_TEX_OBJ,
    DL_CMD_TLUT,
    DL_CMD_TEXMTX,
    DL_CMD_NUM_TEXGENS,
    DL_CMD_TEXCOORD_GEN,
    DL_CMD_NUM_TEV,
    DL_CMD_TEV_COLOR_IN,
    DL_CMD_TEV_ALPHA_IN,
    DL_CMD_TEV_COLOR_OP,
    DL_CMD_TEV_ALPHA_OP,
    DL_CMD_TEV_OP,
    DL_CMD_TEV_ORDER,
    DL_CMD_TEV_COLOR,
    DL_CMD_TEV_COLOR_S10,
    DL_CMD_TEV_KCOLOR,
    DL_CMD_TEV_KCOLOR_SEL,
    DL_CMD_TEV_KALPHA_SEL,
    DL_CMD_TEV_SWAP_MODE,
    DL_CMD_TEV_SWAP_TBL,
    DL_CMD_ALPHA_COMP,
    DL_CMD_BLEND_MODE,
    DL_CMD_Z_MODE,
    DL_CMD_COLOR_UPD,
    DL_CMD_ALPHA_UPD,
    DL_CMD_CULL_MODE,
    DL_CMD_FOG,
    DL_CMD_NUM_CHANS,
    DL_CMD_CHAN_CTRL,
    DL_CMD_CHAN_AMB,
    DL_CMD_CHAN_MAT
} StvDlCmdKind;

typedef struct {
    u8 kind;
    u8 b[6];
    u32 u[4];
    f32 f[4];
    f32 mtx[3][4];
    GXTexObj texObj;
    GXTlutObj tlutObj;
} StvDlCmd;

typedef struct {
    StvDlCmd* cmds;
    u32 count;
} StvDlEntry;

static StvDlEntry* sStvDls = NULL;
static u32 sStvDlCap = 0;
static int sDlRec = 0;
static StvDlCmd* sRecCmds = NULL;
static u32 sRecCmdCount = 0, sRecCmdCap = 0;

static void pushDlCmd(const StvDlCmd* c) {
    if (sRecCmdCount == sRecCmdCap) {
        sRecCmdCap = sRecCmdCap ? sRecCmdCap * 2 : 32;
        sRecCmds = (StvDlCmd*)realloc(sRecCmds, sRecCmdCap * sizeof(StvDlCmd));
    }
    sRecCmds[sRecCmdCount++] = *c;
}

int stvGxIsRecordingDL(void) { return sDlRec; }
void stvGxBeginDL(void) { sDlRec = 1; sRecCmdCount = 0; }
void stvGxRecordDraw(GXPrimitive prim, GXVtxFmt fmt, u16 count, u32 start_slot, u32 draw_idx) {
    (void)prim; (void)fmt; (void)count; (void)start_slot;
    StvDlCmd c; memset(&c, 0, sizeof(c));
    c.kind = DL_CMD_DRAW; c.u[0] = draw_idx;
    pushDlCmd(&c);
}
void stvGxRecordTexObj(const GXTexObj* obj, GXTexMapID id) {
    StvDlCmd c; memset(&c, 0, sizeof(c));
    c.kind = DL_CMD_TEX_OBJ; c.texObj = *obj; c.u[0] = (u32)id;
    pushDlCmd(&c);
}
void stvGxRecordTlut(const GXTlutObj* obj, u32 name) {
    StvDlCmd c; memset(&c, 0, sizeof(c));
    c.kind = DL_CMD_TLUT; c.tlutObj = *obj; c.u[0] = name;
    pushDlCmd(&c);
}
void stvGxEndDL(u32 id, const PPCWGPipe* slots, u32 total_slots) {
    (void)slots; (void)total_slots;
    sDlRec = 0;
    if (id >= sStvDlCap) {
        u32 nc = sStvDlCap ? sStvDlCap * 2 : 64;
        while (nc <= id) nc *= 2;
        sStvDls = (StvDlEntry*)realloc(sStvDls, nc * sizeof(StvDlEntry));
        memset(sStvDls + sStvDlCap, 0, (nc - sStvDlCap) * sizeof(StvDlEntry));
        sStvDlCap = nc;
    }
    free(sStvDls[id].cmds);
    sStvDls[id].count = sRecCmdCount;
    sStvDls[id].cmds = sRecCmdCount ? (StvDlCmd*)malloc(sRecCmdCount * sizeof(StvDlCmd)) : NULL;
    if (sRecCmdCount) memcpy(sStvDls[id].cmds, sRecCmds, sRecCmdCount * sizeof(StvDlCmd));
}
void stvGxReplayDL(u32 id) {
    extern void portStvReplayDraw(u32 dlId, u32 drawIdx);
    if (id >= sStvDlCap) return;
    u64 t0 = sProfileGx ? stvClockNs(CLOCK_MONOTONIC) : 0;
    u64 sub0 = sProfileGx ? (g_stvProfTexNs + g_stvProfVtxNs + g_stvProfFlushNs) : 0;
    const StvDlEntry* e = &sStvDls[id];
    for (u32 i = 0; i < e->count; i++) {
        StvDlCmd* c = &e->cmds[i];
        switch (c->kind) {
        case DL_CMD_DRAW:          if (sProfileGx) g_stvProfReplayDraws++; portStvReplayDraw(id, c->u[0]); break;
        case DL_CMD_TEX_OBJ:       GXLoadTexObj(&c->texObj, (GXTexMapID)c->u[0]); break;
        case DL_CMD_TLUT:          GXLoadTlut(&c->tlutObj, c->u[0]); break;
        case DL_CMD_TEXMTX:        GXLoadTexMtxImm(c->mtx, c->u[0], (GXTexMtxType)c->u[1]); break;
        case DL_CMD_NUM_TEXGENS:   GXSetNumTexGens(c->b[0]); break;
        case DL_CMD_TEXCOORD_GEN:  GXSetTexCoordGen2((GXTexCoordID)c->u[0], (GXTexGenType)c->u[1], (GXTexGenSrc)c->u[2], c->u[3], c->b[0], c->b[1]); break;
        case DL_CMD_NUM_TEV:       GXSetNumTevStages(c->b[0]); break;
        case DL_CMD_TEV_COLOR_IN:  GXSetTevColorIn((GXTevStageID)c->b[0], (GXTevColorArg)c->b[1], (GXTevColorArg)c->b[2], (GXTevColorArg)c->b[3], (GXTevColorArg)c->b[4]); break;
        case DL_CMD_TEV_ALPHA_IN:  GXSetTevAlphaIn((GXTevStageID)c->b[0], (GXTevAlphaArg)c->b[1], (GXTevAlphaArg)c->b[2], (GXTevAlphaArg)c->b[3], (GXTevAlphaArg)c->b[4]); break;
        case DL_CMD_TEV_COLOR_OP:  GXSetTevColorOp((GXTevStageID)c->b[0], (GXTevOp)c->b[1], (GXTevBias)c->b[2], (GXTevScale)c->b[3], c->b[4], (GXTevRegID)c->b[5]); break;
        case DL_CMD_TEV_ALPHA_OP:  GXSetTevAlphaOp((GXTevStageID)c->b[0], (GXTevOp)c->b[1], (GXTevBias)c->b[2], (GXTevScale)c->b[3], c->b[4], (GXTevRegID)c->b[5]); break;
        case DL_CMD_TEV_OP:        GXSetTevOp((GXTevStageID)c->b[0], (GXTevMode)c->b[1]); break;
        case DL_CMD_TEV_ORDER:     GXSetTevOrder((GXTevStageID)c->u[0], (GXTexCoordID)c->u[1], (GXTexMapID)c->u[2], (GXChannelID)c->u[3]); break;
        case DL_CMD_TEV_COLOR:     GXSetTevColor((GXTevRegID)c->u[0], (GXColor){c->b[0], c->b[1], c->b[2], c->b[3]}); break;
        case DL_CMD_TEV_COLOR_S10: GXSetTevColorS10((GXTevRegID)c->u[0], (GXColorS10){(s16)c->u[1], (s16)c->u[2], (s16)c->u[3], (s16)(c->f[0])}); break;
        case DL_CMD_TEV_KCOLOR:    GXSetTevKColor((GXTevKColorID)c->u[0], (GXColor){c->b[0], c->b[1], c->b[2], c->b[3]}); break;
        case DL_CMD_TEV_KCOLOR_SEL:GXSetTevKColorSel((GXTevStageID)c->u[0], (GXTevKColorSel)c->u[1]); break;
        case DL_CMD_TEV_KALPHA_SEL:GXSetTevKAlphaSel((GXTevStageID)c->u[0], (GXTevKAlphaSel)c->u[1]); break;
        case DL_CMD_TEV_SWAP_MODE: GXSetTevSwapMode((GXTevStageID)c->u[0], (GXTevSwapSel)c->u[1], (GXTevSwapSel)c->u[2]); break;
        case DL_CMD_TEV_SWAP_TBL:  GXSetTevSwapModeTable((GXTevSwapSel)c->b[0], (GXTevColorChan)c->b[1], (GXTevColorChan)c->b[2], (GXTevColorChan)c->b[3], (GXTevColorChan)c->b[4]); break;
        case DL_CMD_ALPHA_COMP:    GXSetAlphaCompare((GXCompare)c->u[0], c->b[0], (GXAlphaOp)c->u[1], (GXCompare)c->u[2], c->b[1]); break;
        case DL_CMD_BLEND_MODE:    GXSetBlendMode((GXBlendMode)c->u[0], (GXBlendFactor)c->u[1], (GXBlendFactor)c->u[2], (GXLogicOp)c->u[3]); break;
        case DL_CMD_Z_MODE:        GXSetZMode(c->b[0], (GXCompare)c->u[0], c->b[1]); break;
        case DL_CMD_COLOR_UPD:     GXSetColorUpdate(c->b[0]); break;
        case DL_CMD_ALPHA_UPD:     GXSetAlphaUpdate(c->b[0]); break;
        case DL_CMD_CULL_MODE:     GXSetCullMode((GXCullMode)c->u[0]); break;
        case DL_CMD_FOG:           GXSetFog((GXFogType)c->u[0], c->f[0], c->f[1], c->f[2], c->f[3], (GXColor){c->b[0], c->b[1], c->b[2], c->b[3]}); break;
        case DL_CMD_NUM_CHANS:     GXSetNumChans(c->b[0]); break;
        case DL_CMD_CHAN_CTRL:     GXSetChanCtrl((GXChannelID)c->u[0], c->b[0], (GXColorSrc)c->b[1], (GXColorSrc)c->b[2], c->u[1], (GXDiffuseFn)c->u[2], (GXAttnFn)c->u[3]); break;
        case DL_CMD_CHAN_AMB:      GXSetChanAmbColor((GXChannelID)c->u[0], (GXColor){c->b[0], c->b[1], c->b[2], c->b[3]}); break;
        case DL_CMD_CHAN_MAT:      GXSetChanMatColor((GXChannelID)c->u[0], (GXColor){c->b[0], c->b[1], c->b[2], c->b[3]}); break;
        default: break;
        }
    }
    if (sProfileGx) {
        u64 dt = stvClockNs(CLOCK_MONOTONIC) - t0;
        u64 sub = (g_stvProfTexNs + g_stvProfVtxNs + g_stvProfFlushNs) - sub0;
        if (dt > sub) g_stvProfReplayNs += dt - sub;
    }
}

/* Hooks called from gx_bbox_pc.c and gx_state_pc.c */
void stvGxFlush(void) {
    if (g_stvImmPending) {
        extern void portGXBboxStateChanging(void);
        portGXBboxStateChanging();
    }
}

void stvGxSetVtxDesc(GXAttr attr, GXAttrType type) {
    u64 t0 = sProfileGx ? stvClockNs(CLOCK_MONOTONIC) : 0;
    if ((u32)attr < NUM_ATTR && sVtxDesc[attr] != (u8)type) {
        sVtxDesc[attr] = (u8)type;
        if (type == GX_NONE) sActiveAttrMask &= ~(1u << attr);
        else sActiveAttrMask |= (1u << attr);
        sStreamLayoutDirty = 1;
        sFmtHashDirty = 1;
    }
    if (sProfileGx) { g_stvProfSetNs += stvClockNs(CLOCK_MONOTONIC) - t0; g_stvProfSetCalls++; }
}
void stvGxClearVtxDesc(void) {
    u64 t0 = sProfileGx ? stvClockNs(CLOCK_MONOTONIC) : 0;
    memset(sVtxDesc, 0, sizeof(sVtxDesc));
    sVtxDesc[GX_VA_POS] = GX_DIRECT;
    sActiveAttrMask = (1u << GX_VA_POS);
    sStreamLayoutDirty = 1;
    sFmtHashDirty = 1;
    if (sProfileGx) { g_stvProfSetNs += stvClockNs(CLOCK_MONOTONIC) - t0; g_stvProfSetCalls++; }
}
void stvGxSetVtxAttrFmt(GXVtxFmt fmt, GXAttr attr, GXCompCnt cnt, GXCompType type, u8 frac) {
    u64 t0 = sProfileGx ? stvClockNs(CLOCK_MONOTONIC) : 0;
    if ((u32)fmt < GX_MAX_VTXFMT && (u32)attr < NUM_ATTR) {
        if (sVat[fmt][attr].cnt != (u8)cnt || sVat[fmt][attr].type != (u8)type || sVat[fmt][attr].frac != frac) {
            sVat[fmt][attr].cnt = (u8)cnt;
            sVat[fmt][attr].type = (u8)type;
            sVat[fmt][attr].frac = frac;
            sStreamLayoutDirty = 1;
            sFmtHashDirty = 1;
        }
    }
    if (sProfileGx) { g_stvProfSetNs += stvClockNs(CLOCK_MONOTONIC) - t0; g_stvProfSetCalls++; }
}
void stvGxSetArray(GXAttr attr, const void* data, u8 stride) {
    if ((u32)attr >= NUM_ATTR) return;
    u64 t0 = sProfileGx ? stvClockNs(CLOCK_MONOTONIC) : 0;
    static const void* sLastData[NUM_ATTR];
    static u8 sLastStride[NUM_ATTR];
    static unsigned int sLastEpoch[NUM_ATTR];
    unsigned int ep = portGXArrayEpoch();
    if (sLastData[attr] == data && sLastStride[attr] == stride && sLastEpoch[attr] == ep) {
        if (sProfileGx) { g_stvProfSetNs += stvClockNs(CLOCK_MONOTONIC) - t0; g_stvProfSetCalls++; }
        return;
    }
    unsigned int sz = 0;
    int le = 1;
    portGXArrayInfo(data, &sz, &le);
    sArrays[attr].data = (const u8*)data;
    sArrays[attr].size = sz;
    sArrays[attr].stride = stride;
    sArrays[attr].le = le;
    sLastData[attr] = data;
    sLastStride[attr] = stride;
    sLastEpoch[attr] = ep;
    if (sProfileGx) { g_stvProfSetNs += stvClockNs(CLOCK_MONOTONIC) - t0; g_stvProfSetCalls++; }
}
void stvGxLoadPosMtxImm(const f32 mtx[3][4], u32 id) {
    u32 slot = id / 3;
    if (slot < MAX_PNMTX) {
        memcpy(sPosMtx[slot], mtx, sizeof(sPosMtx[0]));
        if (slot == sCurMtx) sDirty |= DIRTY_MV;
    }
}
void stvGxSetCurrentMtx(u32 id) {
    u32 slot = (id & 0x3F) / 3;
    if (slot < MAX_PNMTX) sCurMtx = slot;
}
void stvGxSetProjection(const f32 p[6], int ortho) {
    float proj[4][4] = {0};
    proj[0][0] = p[0];
    proj[1][1] = p[2];
    proj[2][2] = p[4];
    proj[2][3] = p[5];
    if (ortho) {
        proj[0][3] = p[1];
        proj[1][3] = p[3];
        proj[3][3] = 1.0f;
    } else {
        proj[0][2] = p[1];
        proj[1][2] = p[3];
        proj[3][2] = -1.0f;
    }
    if (stvSkipRedundantState() && memcmp(sProj, proj, sizeof(sProj)) == 0) return;
    markDirty(DIRTY_PROJ);
    sProjType = ortho ? GX_ORTHOGRAPHIC : GX_PERSPECTIVE;
    memcpy(sProj, proj, sizeof(sProj));
}
void stvGxSetViewport(f32 left, f32 top, f32 wd, f32 ht, f32 nearz, f32 farz) {
    if (sVp[0] == left && sVp[1] == top && sVp[2] == wd && sVp[3] == ht && sVp[4] == nearz && sVp[5] == farz) return;
    markDirty(DIRTY_VP);
    sVp[0] = left; sVp[1] = top; sVp[2] = wd; sVp[3] = ht; sVp[4] = nearz; sVp[5] = farz;
}
void stvGxSetScissor(u32 left, u32 top, u32 wd, u32 ht) {
    if (sScissor[0] == (int)left && sScissor[1] == (int)top && sScissor[2] == (int)wd && sScissor[3] == (int)ht) return;
    markDirty(DIRTY_VP);
    sScissor[0] = (int)left; sScissor[1] = (int)top; sScissor[2] = (int)wd; sScissor[3] = (int)ht;
}

/* --- Remaining Dolphin GX API --- */
GXFifoObj* GXInit(void* base, u32 size) {
    (void)size;
    stvEnsureInit();
    static GXFifoObj sDummyFifo;
    (void)base;
    return &sDummyFifo;
}
void GXAbortFrame(void) {}
void GXDrawDone(void) { stvGxFlush(); stvGxFlushBatch(); }
void GXPixModeSync(void) {}
void GXTexModeSync(void) {}
void GXInvalidateVtxCache(void) {}
GXFifoObj* GXGetCPUFifo(void) { static GXFifoObj f; return &f; }
void* GXGetFifoBase(const GXFifoObj* fifo) { (void)fifo; return NULL; }
u32 GXGetFifoSize(const GXFifoObj* fifo) { (void)fifo; return 0; }
void GXInitFifoBase(GXFifoObj* fifo, void* base, u32 size) { (void)fifo; (void)base; (void)size; }
void GXSetCPUFifo(GXFifoObj* fifo) { (void)fifo; }
void GXSetGPFifo(GXFifoObj* fifo) { (void)fifo; }
void GXGetGPStatus(GXBool* overhi, GXBool* underlow, GXBool* readIdle, GXBool* cmdIdle, GXBool* brkpt) {
    if (overhi) *overhi = 0; if (underlow) *underlow = 0;
    if (readIdle) *readIdle = 1; if (cmdIdle) *cmdIdle = 1; if (brkpt) *brkpt = 0;
}
u32 GXGetOverflowCount(void) { return 0; }
u32 GXResetOverflowCount(void) { return 0; }
void GXResetWriteGatherPipe(void) {}
void GXClearGPMetric(void) {}
void GXSetGPMetric(GXPerf0 perf0, GXPerf1 perf1) { (void)perf0; (void)perf1; }
void GXSetScissorBoxOffset(s32 x, s32 y) { (void)x; (void)y; }
void GXSetLineWidth(u8 width, GXTexOffset texOffsets) { (void)texOffsets; stvGxFlush(); stvGxFlushBatch(); glLineWidth(width / 16.0f); }
void GXSetPixelFmt(GXPixelFmt pix_fmt, GXZFmt16 z_fmt) { (void)pix_fmt; (void)z_fmt; }

void GXLoadNrmMtxImm(const f32 mtx[3][4], u32 id) {
    stvGxFlush();
    u32 slot = id / 3;
    if (slot < MAX_PNMTX) {
        sNrmMtx[slot][0][0] = mtx[0][0]; sNrmMtx[slot][0][1] = mtx[0][1]; sNrmMtx[slot][0][2] = mtx[0][2];
        sNrmMtx[slot][1][0] = mtx[1][0]; sNrmMtx[slot][1][1] = mtx[1][1]; sNrmMtx[slot][1][2] = mtx[1][2];
        sNrmMtx[slot][2][0] = mtx[2][0]; sNrmMtx[slot][2][1] = mtx[2][1]; sNrmMtx[slot][2][2] = mtx[2][2];
    }
}
void GXLoadTexMtxImm(const f32 mtx[][4], u32 id, GXTexMtxType type) {
    if (sDlRec) {
        StvDlCmd c; memset(&c, 0, sizeof(c));
        c.kind = DL_CMD_TEXMTX; c.u[0] = id; c.u[1] = (u32)type;
        int rows = (type == GX_MTX2x4) ? 2 : 3;
        memcpy(c.mtx, mtx, (size_t)rows * 4 * sizeof(f32));
        pushDlCmd(&c); return;
    }
    stvGxFlush();
    if (id >= GX_TEXMTX0 && id < GX_IDENTITY) {
        u32 slot = (id - GX_TEXMTX0) / 3;
        if (slot < MAX_TEXMTX && memcmp(sTexMtx[slot], mtx, sizeof(sTexMtx[0])) != 0) {
            stvGxFlushBatch();
            memcpy(sTexMtx[slot], mtx, sizeof(sTexMtx[0]));
            setDirty(DIRTY_TEXGEN);
        }
    }
}
void GXSetNumTexGens(u8 nTexGens) {
    if (sDlRec) {
        StvDlCmd c; memset(&c, 0, sizeof(c));
        c.kind = DL_CMD_NUM_TEXGENS; c.b[0] = nTexGens; pushDlCmd(&c); return;
    }
    stvGxFlush();
    if (sNumTexGens != nTexGens) { stvGxFlushBatch(); sNumTexGens = nTexGens; setDirty(DIRTY_TEXGEN); }
}
void GXSetTexCoordGen2(GXTexCoordID dst_coord, GXTexGenType func, GXTexGenSrc src_param, u32 mtx,
                       GXBool normalize, u32 pt_texmtx) {
    if (sDlRec) {
        StvDlCmd c; memset(&c, 0, sizeof(c));
        c.kind = DL_CMD_TEXCOORD_GEN; c.u[0] = (u32)dst_coord; c.u[1] = (u32)func;
        c.u[2] = (u32)src_param; c.u[3] = mtx; c.b[0] = normalize; c.b[1] = (u8)pt_texmtx;
        pushDlCmd(&c); return;
    }
    stvGxFlush();
    if ((u32)dst_coord < 8 && (sTexGenSrc[dst_coord] != (int)src_param || sTexGenMtx[dst_coord] != (int)mtx)) {
        stvGxFlushBatch();
        sTexGenSrc[dst_coord] = (int)src_param;
        sTexGenMtx[dst_coord] = (int)mtx;
        setDirty(DIRTY_TEXGEN);
    }
}

void GXSetNumTevStages(u8 nStages) {
    if (sDlRec) {
        StvDlCmd c; memset(&c, 0, sizeof(c));
        c.kind = DL_CMD_NUM_TEV; c.b[0] = nStages; pushDlCmd(&c); return;
    }
    stvGxFlush();
    if (sNumTevStages != nStages) { stvGxFlushBatch(); sNumTevStages = nStages; setDirty(DIRTY_TEV); }
}
void GXSetTevColorIn(GXTevStageID stage, GXTevColorArg a, GXTevColorArg b, GXTevColorArg c, GXTevColorArg d) {
    if (sDlRec) {
        StvDlCmd cm; memset(&cm, 0, sizeof(cm));
        cm.kind = DL_CMD_TEV_COLOR_IN; cm.b[0] = (u8)stage; cm.b[1] = (u8)a; cm.b[2] = (u8)b; cm.b[3] = (u8)c; cm.b[4] = (u8)d;
        pushDlCmd(&cm); return;
    }
    stvGxFlush();
    if ((u32)stage < 16) {
        StvTevStage* ts = &sTev[stage];
        if (ts->color_a != (int)a || ts->color_b != (int)b || ts->color_c != (int)c || ts->color_d != (int)d) {
            stvGxFlushBatch();
            ts->color_a = a; ts->color_b = b; ts->color_c = c; ts->color_d = d;
            setDirty(DIRTY_TEV);
        }
    }
}
void GXSetTevAlphaIn(GXTevStageID stage, GXTevAlphaArg a, GXTevAlphaArg b, GXTevAlphaArg c, GXTevAlphaArg d) {
    if (sDlRec) {
        StvDlCmd cm; memset(&cm, 0, sizeof(cm));
        cm.kind = DL_CMD_TEV_ALPHA_IN; cm.b[0] = (u8)stage; cm.b[1] = (u8)a; cm.b[2] = (u8)b; cm.b[3] = (u8)c; cm.b[4] = (u8)d;
        pushDlCmd(&cm); return;
    }
    stvGxFlush();
    if ((u32)stage < 16) {
        StvTevStage* ts = &sTev[stage];
        if (ts->alpha_a != (int)a || ts->alpha_b != (int)b || ts->alpha_c != (int)c || ts->alpha_d != (int)d) {
            stvGxFlushBatch();
            ts->alpha_a = a; ts->alpha_b = b; ts->alpha_c = c; ts->alpha_d = d;
            setDirty(DIRTY_TEV);
        }
    }
}
void GXSetTevColorOp(GXTevStageID stage, GXTevOp op, GXTevBias bias, GXTevScale scale, GXBool clamp, GXTevRegID out_reg) {
    if (sDlRec) {
        StvDlCmd cm; memset(&cm, 0, sizeof(cm));
        cm.kind = DL_CMD_TEV_COLOR_OP; cm.b[0] = (u8)stage; cm.b[1] = (u8)op; cm.b[2] = (u8)bias;
        cm.b[3] = (u8)scale; cm.b[4] = clamp; cm.b[5] = (u8)out_reg;
        pushDlCmd(&cm); return;
    }
    stvGxFlush();
    if ((u32)stage < 16) {
        StvTevStage* ts = &sTev[stage];
        if (ts->color_op != (int)op || ts->color_bias != (int)bias || ts->color_scale != (int)scale ||
            ts->color_clamp != (int)clamp || ts->color_out != (int)out_reg) {
            stvGxFlushBatch();
            ts->color_op = op; ts->color_bias = bias; ts->color_scale = scale;
            ts->color_clamp = clamp; ts->color_out = out_reg;
            setDirty(DIRTY_TEV);
        }
    }
}
void GXSetTevAlphaOp(GXTevStageID stage, GXTevOp op, GXTevBias bias, GXTevScale scale, GXBool clamp, GXTevRegID out_reg) {
    if (sDlRec) {
        StvDlCmd cm; memset(&cm, 0, sizeof(cm));
        cm.kind = DL_CMD_TEV_ALPHA_OP; cm.b[0] = (u8)stage; cm.b[1] = (u8)op; cm.b[2] = (u8)bias;
        cm.b[3] = (u8)scale; cm.b[4] = clamp; cm.b[5] = (u8)out_reg;
        pushDlCmd(&cm); return;
    }
    stvGxFlush();
    if ((u32)stage < 16) {
        StvTevStage* ts = &sTev[stage];
        if (ts->alpha_op != (int)op || ts->alpha_bias != (int)bias || ts->alpha_scale != (int)scale ||
            ts->alpha_clamp != (int)clamp || ts->alpha_out != (int)out_reg) {
            stvGxFlushBatch();
            ts->alpha_op = op; ts->alpha_bias = bias; ts->alpha_scale = scale;
            ts->alpha_clamp = clamp; ts->alpha_out = out_reg;
            setDirty(DIRTY_TEV);
        }
    }
}
void GXSetTevOp(GXTevStageID id, GXTevMode mode) {
    if (sDlRec) {
        StvDlCmd cm; memset(&cm, 0, sizeof(cm));
        cm.kind = DL_CMD_TEV_OP; cm.b[0] = (u8)id; cm.b[1] = (u8)mode; pushDlCmd(&cm); return;
    }
    if ((u32)id >= 16) return;
    switch (mode) {
    case GX_MODULATE:
        GXSetTevColorIn(id, GX_CC_ZERO, GX_CC_TEXC, GX_CC_RASC, GX_CC_ZERO);
        GXSetTevAlphaIn(id, GX_CA_ZERO, GX_CA_TEXA, GX_CA_RASA, GX_CA_ZERO);
        break;
    case GX_DECAL:
        GXSetTevColorIn(id, GX_CC_RASC, GX_CC_TEXC, GX_CC_TEXA, GX_CC_ZERO);
        GXSetTevAlphaIn(id, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_RASA);
        break;
    case GX_BLEND:
        GXSetTevColorIn(id, GX_CC_ONE, GX_CC_RASC, GX_CC_TEXC, GX_CC_ZERO);
        GXSetTevAlphaIn(id, GX_CA_ZERO, GX_CA_TEXA, GX_CA_RASA, GX_CA_ZERO);
        break;
    case GX_REPLACE:
        GXSetTevColorIn(id, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_TEXC);
        GXSetTevAlphaIn(id, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_TEXA);
        break;
    case GX_PASSCLR:
        GXSetTevColorIn(id, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_RASC);
        GXSetTevAlphaIn(id, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_RASA);
        break;
    default: return;
    }
    GXSetTevColorOp(id, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    GXSetTevAlphaOp(id, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
}
void GXSetTevOrder(GXTevStageID stage, GXTexCoordID coord, GXTexMapID map, GXChannelID color) {
    if (sDlRec) {
        StvDlCmd cm; memset(&cm, 0, sizeof(cm));
        cm.kind = DL_CMD_TEV_ORDER; cm.u[0] = (u32)stage; cm.u[1] = (u32)coord; cm.u[2] = (u32)map; cm.u[3] = (u32)color;
        pushDlCmd(&cm); return;
    }
    stvGxFlush();
    if ((u32)stage < 16) {
        StvTevStage* ts = &sTev[stage];
        if (ts->tex_coord != (int)coord || ts->tex_map != (int)map || ts->color_chan != (int)color) {
            stvGxFlushBatch();
            ts->tex_coord = coord;
            ts->tex_map = map;
            ts->color_chan = color;
            setDirty(DIRTY_TEV | DIRTY_TEX);
        }
    }
}
void GXSetTevColor(GXTevRegID id, GXColor color) {
    if (sDlRec) {
        StvDlCmd cm; memset(&cm, 0, sizeof(cm));
        cm.kind = DL_CMD_TEV_COLOR; cm.u[0] = (u32)id;
        cm.b[0] = color.r; cm.b[1] = color.g; cm.b[2] = color.b; cm.b[3] = color.a;
        pushDlCmd(&cm); return;
    }
    stvGxFlush();
    if ((u32)id < 4) {
        float r = color.r / 255.0f, g = color.g / 255.0f, b = color.b / 255.0f, a = color.a / 255.0f;
        if (sTevColor[id][0] != r || sTevColor[id][1] != g || sTevColor[id][2] != b || sTevColor[id][3] != a) {
            stvGxFlushBatch();
            sTevColor[id][0] = r; sTevColor[id][1] = g; sTevColor[id][2] = b; sTevColor[id][3] = a;
            setDirty(DIRTY_TEV);
        }
    }
}
void GXSetTevColorS10(GXTevRegID id, GXColorS10 color) {
    if (sDlRec) {
        StvDlCmd cm; memset(&cm, 0, sizeof(cm));
        cm.kind = DL_CMD_TEV_COLOR_S10; cm.u[0] = (u32)id;
        cm.u[1] = (u32)(s32)color.r; cm.u[2] = (u32)(s32)color.g; cm.u[3] = (u32)(s32)color.b; cm.f[0] = (f32)color.a;
        pushDlCmd(&cm); return;
    }
    stvGxFlush();
    if ((u32)id < 4) {
        float r = color.r / 255.0f, g = color.g / 255.0f, b = color.b / 255.0f, a = color.a / 255.0f;
        if (sTevColor[id][0] != r || sTevColor[id][1] != g || sTevColor[id][2] != b || sTevColor[id][3] != a) {
            stvGxFlushBatch();
            sTevColor[id][0] = r; sTevColor[id][1] = g; sTevColor[id][2] = b; sTevColor[id][3] = a;
            setDirty(DIRTY_TEV);
        }
    }
}
void GXSetTevKColor(GXTevKColorID id, GXColor color) {
    if (sDlRec) {
        StvDlCmd cm; memset(&cm, 0, sizeof(cm));
        cm.kind = DL_CMD_TEV_KCOLOR; cm.u[0] = (u32)id;
        cm.b[0] = color.r; cm.b[1] = color.g; cm.b[2] = color.b; cm.b[3] = color.a;
        pushDlCmd(&cm); return;
    }
    stvGxFlush();
    if ((u32)id < 4) {
        float r = color.r / 255.0f, g = color.g / 255.0f, b = color.b / 255.0f, a = color.a / 255.0f;
        if (sKColor[id][0] != r || sKColor[id][1] != g || sKColor[id][2] != b || sKColor[id][3] != a) {
            stvGxFlushBatch();
            sKColor[id][0] = r; sKColor[id][1] = g; sKColor[id][2] = b; sKColor[id][3] = a;
            setDirty(DIRTY_TEV);
        }
    }
}
void GXSetTevKColorSel(GXTevStageID stage, GXTevKColorSel sel) {
    if (sDlRec) {
        StvDlCmd cm; memset(&cm, 0, sizeof(cm));
        cm.kind = DL_CMD_TEV_KCOLOR_SEL; cm.u[0] = (u32)stage; cm.u[1] = (u32)sel;
        pushDlCmd(&cm); return;
    }
    stvGxFlush();
    if ((u32)stage < 16 && sTev[stage].k_color_sel != (int)sel) {
        stvGxFlushBatch(); sTev[stage].k_color_sel = sel; setDirty(DIRTY_TEV);
    }
}
void GXSetTevKAlphaSel(GXTevStageID stage, GXTevKAlphaSel sel) {
    if (sDlRec) {
        StvDlCmd cm; memset(&cm, 0, sizeof(cm));
        cm.kind = DL_CMD_TEV_KALPHA_SEL; cm.u[0] = (u32)stage; cm.u[1] = (u32)sel;
        pushDlCmd(&cm); return;
    }
    stvGxFlush();
    if ((u32)stage < 16 && sTev[stage].k_alpha_sel != (int)sel) {
        stvGxFlushBatch(); sTev[stage].k_alpha_sel = sel; setDirty(DIRTY_TEV);
    }
}
void GXSetTevSwapMode(GXTevStageID stage, GXTevSwapSel ras_sel, GXTevSwapSel tex_sel) {
    if (sDlRec) {
        StvDlCmd cm; memset(&cm, 0, sizeof(cm));
        cm.kind = DL_CMD_TEV_SWAP_MODE; cm.u[0] = (u32)stage; cm.u[1] = (u32)ras_sel; cm.u[2] = (u32)tex_sel;
        pushDlCmd(&cm); return;
    }
    stvGxFlush();
    if ((u32)stage < 16 && (sTev[stage].ras_swap != (int)ras_sel || sTev[stage].tex_swap != (int)tex_sel)) {
        stvGxFlushBatch();
        sTev[stage].ras_swap = ras_sel;
        sTev[stage].tex_swap = tex_sel;
        setDirty(DIRTY_TEV);
    }
}
void GXSetTevSwapModeTable(GXTevSwapSel table, GXTevColorChan red, GXTevColorChan green, GXTevColorChan blue, GXTevColorChan alpha) {
    if (sDlRec) {
        StvDlCmd cm; memset(&cm, 0, sizeof(cm));
        cm.kind = DL_CMD_TEV_SWAP_TBL; cm.b[0] = (u8)table; cm.b[1] = (u8)red; cm.b[2] = (u8)green; cm.b[3] = (u8)blue; cm.b[4] = (u8)alpha;
        pushDlCmd(&cm); return;
    }
    stvGxFlush();
    if ((u32)table < 4 && (sSwapTable[table].r != (int)red || sSwapTable[table].g != (int)green ||
                           sSwapTable[table].b != (int)blue || sSwapTable[table].a != (int)alpha)) {
        stvGxFlushBatch();
        sSwapTable[table].r = red; sSwapTable[table].g = green;
        sSwapTable[table].b = blue; sSwapTable[table].a = alpha;
        setDirty(DIRTY_TEV);
    }
}
void GXSetAlphaCompare(GXCompare comp0, u8 ref0, GXAlphaOp op, GXCompare comp1, u8 ref1) {
    if (sDlRec) {
        StvDlCmd cm; memset(&cm, 0, sizeof(cm));
        cm.kind = DL_CMD_ALPHA_COMP; cm.u[0] = (u32)comp0; cm.b[0] = ref0; cm.u[1] = (u32)op; cm.u[2] = (u32)comp1; cm.b[1] = ref1;
        pushDlCmd(&cm); return;
    }
    stvGxFlush();
    if (sAlphaComp0 != (int)comp0 || sAlphaRef0 != ref0 || sAlphaOp != (int)op || sAlphaComp1 != (int)comp1 || sAlphaRef1 != ref1) {
        stvGxFlushBatch();
        sAlphaComp0 = comp0; sAlphaRef0 = ref0; sAlphaOp = op; sAlphaComp1 = comp1; sAlphaRef1 = ref1;
        setDirty(DIRTY_ALPHA);
    }
}
void GXSetBlendMode(GXBlendMode type, GXBlendFactor src_factor, GXBlendFactor dst_factor, GXLogicOp op) {
    if (sDlRec) {
        StvDlCmd cm; memset(&cm, 0, sizeof(cm));
        cm.kind = DL_CMD_BLEND_MODE; cm.u[0] = (u32)type; cm.u[1] = (u32)src_factor; cm.u[2] = (u32)dst_factor; cm.u[3] = (u32)op;
        pushDlCmd(&cm); return;
    }
    (void)op;
    stvGxFlush();
    if (sBlendMode != (int)type || sBlendSrc != (int)src_factor || sBlendDst != (int)dst_factor) {
        stvGxFlushBatch();
        sBlendMode = type; sBlendSrc = src_factor; sBlendDst = dst_factor;
        setDirty(DIRTY_RAST);
    }
}
void GXSetZMode(GXBool compare_enable, GXCompare func, GXBool update_enable) {
    if (sDlRec) {
        StvDlCmd cm; memset(&cm, 0, sizeof(cm));
        cm.kind = DL_CMD_Z_MODE; cm.b[0] = compare_enable; cm.u[0] = (u32)func; cm.b[1] = update_enable;
        pushDlCmd(&cm); return;
    }
    stvGxFlush();
    if (sZCompEnable != compare_enable || sZCompFunc != (int)func || sZUpdateEnable != update_enable) {
        stvGxFlushBatch();
        sZCompEnable = compare_enable; sZCompFunc = func; sZUpdateEnable = update_enable;
        setDirty(DIRTY_RAST);
    }
}
void GXSetZCompLoc(GXBool before_tex) { (void)before_tex; }
void GXSetZScaleOffset(f32 scale, f32 offset) { (void)scale; (void)offset; }
void GXSetZTexture(GXZTexOp op, GXTexFmt fmt, u32 bias) { (void)op; (void)fmt; (void)bias; }
void GXSetColorUpdate(GXBool update_enable) {
    if (sDlRec) {
        StvDlCmd cm; memset(&cm, 0, sizeof(cm)); cm.kind = DL_CMD_COLOR_UPD; cm.b[0] = update_enable; pushDlCmd(&cm); return;
    }
    stvGxFlush();
    if (sColorUpdate != update_enable) { stvGxFlushBatch(); sColorUpdate = update_enable; setDirty(DIRTY_RAST); }
}
void GXSetAlphaUpdate(GXBool update_enable) {
    if (sDlRec) {
        StvDlCmd cm; memset(&cm, 0, sizeof(cm)); cm.kind = DL_CMD_ALPHA_UPD; cm.b[0] = update_enable; pushDlCmd(&cm); return;
    }
    stvGxFlush();
    if (sAlphaUpdate != update_enable) { stvGxFlushBatch(); sAlphaUpdate = update_enable; setDirty(DIRTY_RAST); }
}
void GXSetCullMode(GXCullMode mode) {
    if (sDlRec) {
        StvDlCmd cm; memset(&cm, 0, sizeof(cm)); cm.kind = DL_CMD_CULL_MODE; cm.u[0] = (u32)mode; pushDlCmd(&cm); return;
    }
    stvGxFlush();
    if (sCullMode != (int)mode) { stvGxFlushBatch(); sCullMode = mode; setDirty(DIRTY_RAST); }
}
void GXGetCullMode(GXCullMode* mode) { if (mode) *mode = (GXCullMode)sCullMode; }

void GXSetFog(GXFogType type, f32 startz, f32 endz, f32 nearz, f32 farz, GXColor color) {
    if (sDlRec) {
        StvDlCmd cm; memset(&cm, 0, sizeof(cm));
        cm.kind = DL_CMD_FOG; cm.u[0] = (u32)type; cm.f[0] = startz; cm.f[1] = endz; cm.f[2] = nearz; cm.f[3] = farz;
        cm.b[0] = color.r; cm.b[1] = color.g; cm.b[2] = color.b; cm.b[3] = color.a;
        pushDlCmd(&cm); return;
    }
    (void)nearz; (void)farz;
    stvGxFlush();
    float r = color.r / 255.0f, g = color.g / 255.0f, b = color.b / 255.0f, a = color.a / 255.0f;
    if (sFogType != (int)type || sFogStart != startz || sFogEnd != endz ||
        sFogColor[0] != r || sFogColor[1] != g || sFogColor[2] != b || sFogColor[3] != a) {
        stvGxFlushBatch();
        sFogType = type; sFogStart = startz; sFogEnd = endz;
        sFogColor[0] = r; sFogColor[1] = g; sFogColor[2] = b; sFogColor[3] = a;
        setDirty(DIRTY_FOG);
    }
}

void GXSetNumChans(u8 nChans) {
    if (sDlRec) {
        StvDlCmd cm; memset(&cm, 0, sizeof(cm)); cm.kind = DL_CMD_NUM_CHANS; cm.b[0] = nChans; pushDlCmd(&cm); return;
    }
    stvGxFlush();
    if (sNumChans != nChans) { stvGxFlushBatch(); sNumChans = nChans; setDirty(DIRTY_LIGHT); }
}
static int chan_idx(GXChannelID ch) {
    switch (ch) {
    case GX_COLOR0: case GX_ALPHA0: case GX_COLOR0A0: return 0;
    case GX_COLOR1: case GX_ALPHA1: case GX_COLOR1A1: return 1;
    default: return -1;
    }
}
void GXSetChanCtrl(GXChannelID chan, GXBool enable, GXColorSrc amb_src, GXColorSrc mat_src, u32 light_mask,
                   GXDiffuseFn diff_fn, GXAttnFn attn_fn) {
    if (sDlRec) {
        StvDlCmd cm; memset(&cm, 0, sizeof(cm));
        cm.kind = DL_CMD_CHAN_CTRL; cm.u[0] = (u32)chan; cm.b[0] = enable; cm.b[1] = (u8)amb_src; cm.b[2] = (u8)mat_src;
        cm.u[1] = light_mask; cm.u[2] = (u32)diff_fn; cm.u[3] = (u32)attn_fn;
        pushDlCmd(&cm); return;
    }
    (void)diff_fn; (void)attn_fn;
    stvGxFlush();
    int idx = chan_idx(chan);
    if (idx < 0) return;
    int is_comb = (chan >= GX_COLOR0A0);
    int is_alpha = (chan == GX_ALPHA0 || chan == GX_ALPHA1);
    int first = idx * 2 + is_alpha;
    int last = idx * 2 + (is_alpha || is_comb);
    if (stvSkipRedundantState()) {
        int i;
        for (i = first; i <= last; i++) {
            if (sChanEnable[i] != enable || sChanAmbSrc[i] != amb_src ||
                sChanMatSrc[i] != mat_src || sChanLightMask[i] != (int)light_mask) break;
        }
        if (i > last) return;
    }
    stvGxFlushBatch();
    for (int i = first; i <= last; i++) {
        sChanEnable[i] = enable;
        sChanAmbSrc[i] = amb_src;
        sChanMatSrc[i] = mat_src;
        sChanLightMask[i] = (int)light_mask;
    }
    setDirty(DIRTY_LIGHT);
}
void GXSetChanAmbColor(GXChannelID chan, GXColor amb_color) {
    if (sDlRec) {
        StvDlCmd cm; memset(&cm, 0, sizeof(cm));
        cm.kind = DL_CMD_CHAN_AMB; cm.u[0] = (u32)chan;
        cm.b[0] = amb_color.r; cm.b[1] = amb_color.g; cm.b[2] = amb_color.b; cm.b[3] = amb_color.a;
        pushDlCmd(&cm); return;
    }
    stvGxFlush();
    int idx = chan_idx(chan);
    if (idx >= 0) {
        float r = amb_color.r / 255.0f, g = amb_color.g / 255.0f, b = amb_color.b / 255.0f, a = amb_color.a / 255.0f;
        if (sAmbColor[idx][0] != r || sAmbColor[idx][1] != g || sAmbColor[idx][2] != b || sAmbColor[idx][3] != a) {
            stvGxFlushBatch();
            sAmbColor[idx][0] = r; sAmbColor[idx][1] = g; sAmbColor[idx][2] = b; sAmbColor[idx][3] = a;
            setDirty(DIRTY_LIGHT);
        }
    }
}
void GXSetChanMatColor(GXChannelID chan, GXColor mat_color) {
    if (sDlRec) {
        StvDlCmd cm; memset(&cm, 0, sizeof(cm));
        cm.kind = DL_CMD_CHAN_MAT; cm.u[0] = (u32)chan;
        cm.b[0] = mat_color.r; cm.b[1] = mat_color.g; cm.b[2] = mat_color.b; cm.b[3] = mat_color.a;
        pushDlCmd(&cm); return;
    }
    stvGxFlush();
    int idx = chan_idx(chan);
    if (idx >= 0) {
        float r = mat_color.r / 255.0f, g = mat_color.g / 255.0f, b = mat_color.b / 255.0f, a = mat_color.a / 255.0f;
        if (sMatColor[idx][0] != r || sMatColor[idx][1] != g || sMatColor[idx][2] != b || sMatColor[idx][3] != a) {
            stvGxFlushBatch();
            sMatColor[idx][0] = r; sMatColor[idx][1] = g; sMatColor[idx][2] = b; sMatColor[idx][3] = a;
            setDirty(DIRTY_LIGHT);
        }
    }
}

typedef struct {
    u32 reserved[3];
    GXColor color;
    f32 a[3], k[3], lpos[3], ldir[3];
} StvLightInt;

void GXInitLightAttn(GXLightObj* lt_obj, f32 a0, f32 a1, f32 a2, f32 k0, f32 k1, f32 k2) {
    StvLightInt* l = (StvLightInt*)lt_obj;
    l->a[0] = a0; l->a[1] = a1; l->a[2] = a2; l->k[0] = k0; l->k[1] = k1; l->k[2] = k2;
}
void GXInitLightColor(GXLightObj* lt_obj, GXColor color) { ((StvLightInt*)lt_obj)->color = color; }
void GXInitLightDir(GXLightObj* lt_obj, f32 nx, f32 ny, f32 nz) {
    StvLightInt* l = (StvLightInt*)lt_obj; l->ldir[0] = nx; l->ldir[1] = ny; l->ldir[2] = nz;
}
void GXInitLightPos(GXLightObj* lt_obj, f32 x, f32 y, f32 z) {
    StvLightInt* l = (StvLightInt*)lt_obj; l->lpos[0] = x; l->lpos[1] = y; l->lpos[2] = z;
}
void GXInitLightDistAttn(GXLightObj* lt_obj, f32 ref_dist, f32 ref_br, GXDistAttnFn dist_func) {
    (void)lt_obj; (void)ref_dist; (void)ref_br; (void)dist_func;
}
void GXInitLightSpot(GXLightObj* lt_obj, f32 cutoff, GXSpotFn spot_func) {
    (void)lt_obj; (void)cutoff; (void)spot_func;
}
void GXLoadLightObjImm(const GXLightObj* lt_obj, GXLightID light) {
    stvGxFlush();
    stvGxFlushBatch();
    const StvLightInt* l = (const StvLightInt*)lt_obj;
    for (int i = 0; i < 8; i++) {
        if ((u32)light == (1u << i)) {
            sLights[i].pos[0] = l->lpos[0]; sLights[i].pos[1] = l->lpos[1]; sLights[i].pos[2] = l->lpos[2];
            sLights[i].dir[0] = l->ldir[0]; sLights[i].dir[1] = l->ldir[1]; sLights[i].dir[2] = l->ldir[2];
            sLights[i].color[0] = l->color.r / 255.0f; sLights[i].color[1] = l->color.g / 255.0f;
            sLights[i].color[2] = l->color.b / 255.0f; sLights[i].color[3] = l->color.a / 255.0f;
            setDirty(DIRTY_LIGHT);
            break;
        }
    }
}

void GXSetCopyClear(GXColor clear_clr, u32 clear_z) {
    g_stvClearColor[0] = clear_clr.r / 255.0f; g_stvClearColor[1] = clear_clr.g / 255.0f;
    g_stvClearColor[2] = clear_clr.b / 255.0f; g_stvClearColor[3] = clear_clr.a / 255.0f;
    g_stvClearDepth = (float)clear_z / (float)0x00FFFFFF;
}
void GXCopyDisp(void* dest, GXBool clear) {
    (void)dest;
    int dbg = stvDbgOn();
    stvGxFlush();
    stvGxFlushBatch();
    static int profile = -1;
    static u64 lastPresent, lastCpu;
    if (profile < 0) profile = getenv("TTYD_STV_FRAME_TIMES") != NULL;
    u64 beforePresent = profile ? stvClockNs(CLOCK_MONOTONIC) : 0;
    stvPresentEfb();
    g_stvFrameCount++;
    if (profile) {
        u64 now = stvClockNs(CLOCK_MONOTONIC);
        u64 cpu = stvClockNs(CLOCK_THREAD_CPUTIME_ID);
        if (lastPresent) {
            fprintf(stderr, "STV frame f=%u dt_us=%llu cpu_us=%llu present_us=%llu gl=%u audio_bytes=%d\n",
                    g_stvFrameCount - 1, (unsigned long long)((now - lastPresent) / 1000),
                    (unsigned long long)((cpu - lastCpu) / 1000),
                    (unsigned long long)((now - beforePresent) / 1000), sDbgGlDraws, stvAudioQueuedBytes());
        }
        lastPresent = now;
        lastCpu = cpu;
    }
    if (dbg) {
        sDbgFrames++;
        if (sDbgFrames == 1 || (sDbgFrames % 60) == 0) {
            u64 now = stvClockNs(CLOCK_MONOTONIC);
            u64 dtMs = sDbgLastNs ? (now - sDbgLastNs) / 1000000ULL : 0;
            u32 retrace = VIGetRetraceCount();
            u32 dRetrace = sDbgLastNs ? (retrace - sDbgLastRetrace) : 0;
            fprintf(stderr, "STV dbg f=%u dt60=%llums (%.1ffps logic=%.1fHz) gx=%u gl=%u v=%u dl=%u/%u progs=%d err=0x%x\n",
                    sDbgFrames, (unsigned long long)dtMs, dtMs ? (60000.0 / (double)dtMs) : 0.0,
                    dtMs ? ((double)dRetrace * 1000.0 / (double)dtMs) : 0.0,
                    sDbgDraws, sDbgGlDraws, sDbgVerts, sDbgDlHit, sDbgDlMiss, sNumProgsBuilt, (unsigned)glGetError());
            sDbgLastNs = now;
            sDbgLastRetrace = retrace;
        }
    }
    if (sProfileGx && sDbgGlDraws > 0) {
        fprintf(stderr, "STV GX f=%u gl=%u state_us=%llu submit_us=%llu\n",
                g_stvFrameCount - 1, sDbgGlDraws, (unsigned long long)(sGxStateNs / 1000),
                (unsigned long long)(sGxSubmitNs / 1000));
        fprintf(stderr, "STV prof f=%u tex=%llu(%u/%u) ctex=%llu(%u) set=%llu(%u) dl=%llu vtx=%llu rpl=%llu(%u) bbox=%llu(%u)\n",
                g_stvFrameCount - 1,
                (unsigned long long)(g_stvProfTexNs / 1000), g_stvProfTexCalls, g_stvProfTlutHashCalls,
                (unsigned long long)(g_stvProfCtexNs / 1000), g_stvProfCtexCalls,
                (unsigned long long)(g_stvProfSetNs / 1000), g_stvProfSetCalls,
                (unsigned long long)(g_stvProfDlNs / 1000),
                (unsigned long long)(g_stvProfVtxNs / 1000),
                (unsigned long long)(g_stvProfReplayNs / 1000), g_stvProfReplayDraws,
                (unsigned long long)(g_stvProfBboxNs / 1000), g_stvProfBboxDraws);
    }
    sGxStateNs = sGxSubmitNs = 0;
    g_stvProfFlushNs = g_stvProfTexNs = g_stvProfCtexNs = 0;
    g_stvProfSetNs = g_stvProfDlNs = g_stvProfVtxNs = g_stvProfReplayNs = g_stvProfBboxNs = 0;
    g_stvProfTexCalls = g_stvProfTlutHashCalls = g_stvProfCtexCalls = 0;
    g_stvProfSetCalls = g_stvProfReplayDraws = g_stvProfBboxDraws = 0;
    sDbgDraws = sDbgGlDraws = sDbgVerts = sDbgDlHit = sDbgDlMiss = 0;
    if (clear) {
        stvClearEfb(g_stvClearColor[0], g_stvClearColor[1], g_stvClearColor[2], g_stvClearColor[3],
                    g_stvClearDepth, 1, 1);
    }
}
void GXSetTexCopySrc(u16 left, u16 top, u16 wd, u16 ht) {
    sTexCopySrc[0] = left; sTexCopySrc[1] = top; sTexCopySrc[2] = wd; sTexCopySrc[3] = ht;
}
void GXSetTexCopyDst(u16 wd, u16 ht, GXTexFmt fmt, GXBool mipmap) {
    (void)mipmap;
    sTexCopyDst[0] = wd; sTexCopyDst[1] = ht; sTexCopyFmt = (u32)fmt;
}
void GXCopyTex(void* dest, GXBool clear) {
    stvGxCopyTexExecute(dest, clear, sTexCopySrc[0], sTexCopySrc[1], sTexCopySrc[2], sTexCopySrc[3], sTexCopyFmt);
}
void GXSetDispCopySrc(u16 left, u16 top, u16 wd, u16 ht) {
    (void)left; (void)top;
    stvSetDispSize((int)wd, (int)ht);
}
void GXSetDispCopyDst(u16 wd, u16 ht) { (void)wd; (void)ht; }
void GXSetDispCopyGamma(GXGamma gamma) { (void)gamma; }
f32 GXGetYScaleFactor(u16 efbHeight, u16 xfbHeight) { return efbHeight ? (f32)xfbHeight / (f32)efbHeight : 1.0f; }
u32 GXSetDispCopyYScale(f32 vscale) { return (u32)(vscale * 256.0f); }
void GXSetCopyFilter(GXBool aa, const u8 sample_pattern[12][2], GXBool vf, const u8 vfilter[7]) {
    (void)aa; (void)sample_pattern; (void)vf; (void)vfilter;
}
void GXAdjustForOverscan(const GXRenderModeObj* rmin, GXRenderModeObj* rmout, u16 hor, u16 ver) {
    (void)hor; (void)ver;
    if (rmin && rmout) *rmout = *rmin;
}

void GXSetIndTexCoordScale(GXIndTexStageID ind_state, GXIndTexScale scale_s, GXIndTexScale scale_t) {
    (void)ind_state; (void)scale_s; (void)scale_t;
}
void GXSetIndTexMtx(GXIndTexMtxID mtx_id, const f32 offset[2][3], s8 scale_exp) {
    (void)mtx_id; (void)offset; (void)scale_exp;
}
void GXSetIndTexOrder(GXIndTexStageID ind_stage, GXTexCoordID tex_coord, GXTexMapID tex_map) {
    (void)ind_stage; (void)tex_coord; (void)tex_map;
}
void GXSetNumIndStages(u8 nIndStages) { (void)nIndStages; }
void GXSetTevDirect(GXTevStageID tev_stage) { (void)tev_stage; }
void GXSetTevIndWarp(GXTevStageID tev_stage, GXIndTexStageID ind_stage, GXBool signed_offset,
                     GXBool replace_mode, GXIndTexMtxID matrix_sel) {
    (void)tev_stage; (void)ind_stage; (void)signed_offset; (void)replace_mode; (void)matrix_sel;
}
void GXDrawCube(void) {}
void GXDrawSphere(u8 numMajor, u8 numMinor) { (void)numMajor; (void)numMinor; }

void stvGxOnStateLoad(void) {
    sBatchCount = 0;
    g_stvImmPending = 0;
    for (u32 i = 0; i < DISC_DL_CACHE_SIZE; i++) {
        if (sDiscDlCache[i].occupied) {
            free(sDiscDlCache[i].tris);
            memset(&sDiscDlCache[i], 0, sizeof(sDiscDlCache[i]));
        }
    }
    sDlUseTick = 0;
    sMeshKey = NULL;
    sMeshDlCount = 0;
    sMeshCanCache = 0;
    sMeshVertCnt = 0;
    sDlRec = 0;
    sRecCmdCount = 0;
    sFmtHashDirty = 1;
    sStreamLayoutDirty = 1;
    for (int i = 0; i < GEN_COUNT; i++) {
        sStateGen[i]++;
    }
    stvGxTexOnStateLoad();
    stvGxInvalidateGl();
    stvBindEfb();
}

typedef struct StvGxMirrorSnap {
    float clearColor[4];
    float clearDepth;
    u8 vtxDesc[NUM_ATTR];
    StvAttrFmt vat[GX_MAX_VTXFMT][NUM_ATTR];
    struct { const u8* data; u32 size, stride; int le; } arrays[NUM_ATTR];
    float proj[4][4];
    int projType;
    float posMtx[MAX_PNMTX][3][4];
    float nrmMtx[MAX_PNMTX][3][3];
    float texMtx[MAX_TEXMTX][3][4];
    u32 curMtx;
    float vp[6];
    int scissor[4];
    int numTevStages;
    StvTevStage tev[16];
    float tevColor[4][4];
    float kColor[4][4];
    StvSwapTable swapTable[4];
    int numTexGens;
    int texGenSrc[8];
    int texGenMtx[8];
    int numChans;
    float ambColor[2][4];
    float matColor[2][4];
    int chanEnable[4];
    int chanAmbSrc[4];
    int chanMatSrc[4];
    int chanLightMask[4];
    StvLight lights[8];
    int blendMode, blendSrc, blendDst;
    int zCompEnable, zCompFunc, zUpdateEnable;
    int colorUpdate, alphaUpdate, cullMode;
    int alphaComp0, alphaRef0, alphaOp, alphaComp1, alphaRef1;
    int fogType;
    float fogStart, fogEnd, fogColor[4];
    u16 texCopySrc[4], texCopyDst[2];
    u32 texCopyFmt;
    u32 activeAttrMask;
} StvGxMirrorSnap;

size_t stvGxSnapStateSize(void) {
    return sizeof(StvGxMirrorSnap);
}

int stvGxSnapStateWrite(u8* dst, size_t cap) {
    StvGxMirrorSnap m;
    if (cap < sizeof(m)) return 0;
    memcpy(m.clearColor, g_stvClearColor, sizeof(m.clearColor));
    m.clearDepth = g_stvClearDepth;
    memcpy(m.vtxDesc, sVtxDesc, sizeof(m.vtxDesc));
    memcpy(m.vat, sVat, sizeof(m.vat));
    memcpy(m.arrays, sArrays, sizeof(m.arrays));
    memcpy(m.proj, sProj, sizeof(m.proj));
    m.projType = sProjType;
    memcpy(m.posMtx, sPosMtx, sizeof(m.posMtx));
    memcpy(m.nrmMtx, sNrmMtx, sizeof(m.nrmMtx));
    memcpy(m.texMtx, sTexMtx, sizeof(m.texMtx));
    m.curMtx = sCurMtx;
    memcpy(m.vp, sVp, sizeof(m.vp));
    memcpy(m.scissor, sScissor, sizeof(m.scissor));
    m.numTevStages = sNumTevStages;
    memcpy(m.tev, sTev, sizeof(m.tev));
    memcpy(m.tevColor, sTevColor, sizeof(m.tevColor));
    memcpy(m.kColor, sKColor, sizeof(m.kColor));
    memcpy(m.swapTable, sSwapTable, sizeof(m.swapTable));
    m.numTexGens = sNumTexGens;
    memcpy(m.texGenSrc, sTexGenSrc, sizeof(m.texGenSrc));
    memcpy(m.texGenMtx, sTexGenMtx, sizeof(m.texGenMtx));
    m.numChans = sNumChans;
    memcpy(m.ambColor, sAmbColor, sizeof(m.ambColor));
    memcpy(m.matColor, sMatColor, sizeof(m.matColor));
    memcpy(m.chanEnable, sChanEnable, sizeof(m.chanEnable));
    memcpy(m.chanAmbSrc, sChanAmbSrc, sizeof(m.chanAmbSrc));
    memcpy(m.chanMatSrc, sChanMatSrc, sizeof(m.chanMatSrc));
    memcpy(m.chanLightMask, sChanLightMask, sizeof(m.chanLightMask));
    memcpy(m.lights, sLights, sizeof(m.lights));
    m.blendMode = sBlendMode; m.blendSrc = sBlendSrc; m.blendDst = sBlendDst;
    m.zCompEnable = sZCompEnable; m.zCompFunc = sZCompFunc; m.zUpdateEnable = sZUpdateEnable;
    m.colorUpdate = sColorUpdate; m.alphaUpdate = sAlphaUpdate; m.cullMode = sCullMode;
    m.alphaComp0 = sAlphaComp0; m.alphaRef0 = sAlphaRef0; m.alphaOp = sAlphaOp;
    m.alphaComp1 = sAlphaComp1; m.alphaRef1 = sAlphaRef1;
    m.fogType = sFogType; m.fogStart = sFogStart; m.fogEnd = sFogEnd;
    memcpy(m.fogColor, sFogColor, sizeof(m.fogColor));
    memcpy(m.texCopySrc, sTexCopySrc, sizeof(m.texCopySrc));
    memcpy(m.texCopyDst, sTexCopyDst, sizeof(m.texCopyDst));
    m.texCopyFmt = sTexCopyFmt;
    m.activeAttrMask = sActiveAttrMask;
    memcpy(dst, &m, sizeof(m));
    return 1;
}

int stvGxSnapStateRead(const u8* src, size_t len) {
    StvGxMirrorSnap m;
    if (len != sizeof(m)) return 0;
    memcpy(&m, src, sizeof(m));
    memcpy(g_stvClearColor, m.clearColor, sizeof(g_stvClearColor));
    g_stvClearDepth = m.clearDepth;
    memcpy(sVtxDesc, m.vtxDesc, sizeof(sVtxDesc));
    memcpy(sVat, m.vat, sizeof(sVat));
    memcpy(sArrays, m.arrays, sizeof(sArrays));
    memcpy(sProj, m.proj, sizeof(sProj));
    sProjType = m.projType;
    memcpy(sPosMtx, m.posMtx, sizeof(sPosMtx));
    memcpy(sNrmMtx, m.nrmMtx, sizeof(sNrmMtx));
    memcpy(sTexMtx, m.texMtx, sizeof(sTexMtx));
    sCurMtx = m.curMtx;
    memcpy(sVp, m.vp, sizeof(sVp));
    memcpy(sScissor, m.scissor, sizeof(sScissor));
    sNumTevStages = m.numTevStages;
    memcpy(sTev, m.tev, sizeof(sTev));
    memcpy(sTevColor, m.tevColor, sizeof(sTevColor));
    memcpy(sKColor, m.kColor, sizeof(sKColor));
    memcpy(sSwapTable, m.swapTable, sizeof(sSwapTable));
    sNumTexGens = m.numTexGens;
    memcpy(sTexGenSrc, m.texGenSrc, sizeof(sTexGenSrc));
    memcpy(sTexGenMtx, m.texGenMtx, sizeof(sTexGenMtx));
    sNumChans = m.numChans;
    memcpy(sAmbColor, m.ambColor, sizeof(sAmbColor));
    memcpy(sMatColor, m.matColor, sizeof(sMatColor));
    memcpy(sChanEnable, m.chanEnable, sizeof(sChanEnable));
    memcpy(sChanAmbSrc, m.chanAmbSrc, sizeof(sChanAmbSrc));
    memcpy(sChanMatSrc, m.chanMatSrc, sizeof(sChanMatSrc));
    memcpy(sChanLightMask, m.chanLightMask, sizeof(sChanLightMask));
    memcpy(sLights, m.lights, sizeof(sLights));
    sBlendMode = m.blendMode; sBlendSrc = m.blendSrc; sBlendDst = m.blendDst;
    sZCompEnable = m.zCompEnable; sZCompFunc = m.zCompFunc; sZUpdateEnable = m.zUpdateEnable;
    sColorUpdate = m.colorUpdate; sAlphaUpdate = m.alphaUpdate; sCullMode = m.cullMode;
    sAlphaComp0 = m.alphaComp0; sAlphaRef0 = m.alphaRef0; sAlphaOp = m.alphaOp;
    sAlphaComp1 = m.alphaComp1; sAlphaRef1 = m.alphaRef1;
    sFogType = m.fogType; sFogStart = m.fogStart; sFogEnd = m.fogEnd;
    memcpy(sFogColor, m.fogColor, sizeof(sFogColor));
    memcpy(sTexCopySrc, m.texCopySrc, sizeof(sTexCopySrc));
    memcpy(sTexCopyDst, m.texCopyDst, sizeof(sTexCopyDst));
    sTexCopyFmt = m.texCopyFmt;
    sActiveAttrMask = m.activeAttrMask;
    sFmtHashDirty = 1;
    sStreamLayoutDirty = 1;
    return 1;
}

size_t stvGxSnapDlsSize(void) {
    size_t sz = sizeof(u32);
    for (u32 i = 0; i < sStvDlCap; i++) {
        sz += sizeof(u32) + (size_t)sStvDls[i].count * sizeof(StvDlCmd);
    }
    return sz;
}

int stvGxSnapDlsWrite(u8* dst, size_t cap) {
    size_t need = stvGxSnapDlsSize();
    size_t off = 0;
    if (need > cap) return 0;
    memcpy(dst + off, &sStvDlCap, sizeof(u32)); off += sizeof(u32);
    for (u32 i = 0; i < sStvDlCap; i++) {
        memcpy(dst + off, &sStvDls[i].count, sizeof(u32)); off += sizeof(u32);
        if (sStvDls[i].count > 0) {
            size_t b = (size_t)sStvDls[i].count * sizeof(StvDlCmd);
            memcpy(dst + off, sStvDls[i].cmds, b);
            off += b;
        }
    }
    return off == need;
}

int stvGxSnapDlsRead(const u8* src, size_t len) {
    u32 newCap = 0;
    size_t off = 0;
    if (len < sizeof(u32)) return 0;
    for (u32 i = 0; i < sStvDlCap; i++) {
        free(sStvDls[i].cmds);
    }
    free(sStvDls);
    sStvDls = NULL;
    sStvDlCap = 0;
    memcpy(&newCap, src + off, sizeof(u32)); off += sizeof(u32);
    if (newCap > 0) {
        sStvDls = (StvDlEntry*)calloc(newCap, sizeof(StvDlEntry));
        if (!sStvDls) return 0;
        sStvDlCap = newCap;
        for (u32 i = 0; i < newCap; i++) {
            u32 cnt = 0;
            if (off + sizeof(u32) > len) return 0;
            memcpy(&cnt, src + off, sizeof(u32)); off += sizeof(u32);
            sStvDls[i].count = cnt;
            if (cnt > 0) {
                size_t b = (size_t)cnt * sizeof(StvDlCmd);
                if (off + b > len) return 0;
                sStvDls[i].cmds = (StvDlCmd*)malloc(b);
                if (!sStvDls[i].cmds) return 0;
                memcpy(sStvDls[i].cmds, src + off, b);
                off += b;
            }
        }
    }
    return off == len;
}
