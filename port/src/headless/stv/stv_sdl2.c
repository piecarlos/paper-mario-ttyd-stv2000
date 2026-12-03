#include "stv_internal.h"
#include "port/platform.h"
#include "port/savestate.h"
#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static SDL_Window* sWindow;
static SDL_GLContext sGlCtx;
static SDL_GameController* sPad;
static int sInitDone;
static int sDrawW = 1280;
static int sDrawH = 720;

static GLuint sEfbFbo;
static GLuint sEfbColorTex;
static GLuint sEfbDepthRb;
static GLuint sBlitProg;
static GLint sBlitTexLoc = -1;
static int sEfbW = STV_EFB_W;
static int sEfbH = STV_EFB_H;
static int sDispW = STV_EFB_W;
static int sDispH = STV_EFB_H;

static SDL_AudioDeviceID sAudioDev;
static Uint64 sAudioLast;
static int sActiveSlot = 0;
static GLuint sToastTex;
static char sLastToast[256];
static int sPrevBackCombo = 0;

static GLuint compileBlitShader(GLenum type, const char* src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512];
        glGetShaderInfoLog(s, sizeof(log), NULL, log);
        fprintf(stderr, "STV blit shader err: %s\n", log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

static void initEfbAndBlit(void) {
    glGenTextures(1, &sEfbColorTex);
    glBindTexture(GL_TEXTURE_2D, sEfbColorTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, sEfbW, sEfbH, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    glGenRenderbuffers(1, &sEfbDepthRb);
    glBindRenderbuffer(GL_RENDERBUFFER, sEfbDepthRb);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, sEfbW, sEfbH);

    glGenFramebuffers(1, &sEfbFbo);
    glBindFramebuffer(GL_FRAMEBUFFER, sEfbFbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, sEfbColorTex, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, sEfbDepthRb);
    GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (st != GL_FRAMEBUFFER_COMPLETE) {
        fprintf(stderr, "STV EFB FBO incomplete: 0x%x\n", st);
    }

    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClearDepthf(1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    static const char* vsSrc =
        "#version 100\n"
        "attribute vec2 a_pos;\n"
        "attribute vec2 a_uv;\n"
        "varying mediump vec2 v_uv;\n"
        "void main() { v_uv = a_uv; gl_Position = vec4(a_pos, 0.0, 1.0); }\n";
    static const char* fsSrc =
        "#version 100\n"
        "precision mediump float;\n"
        "varying mediump vec2 v_uv;\n"
        "uniform sampler2D u_tex;\n"
        "void main() { gl_FragColor = texture2D(u_tex, v_uv); }\n";
    GLuint vs = compileBlitShader(GL_VERTEX_SHADER, vsSrc);
    GLuint fs = compileBlitShader(GL_FRAGMENT_SHADER, fsSrc);
    sBlitProg = glCreateProgram();
    glAttachShader(sBlitProg, vs);
    glAttachShader(sBlitProg, fs);
    glBindAttribLocation(sBlitProg, 0, "a_pos");
    glBindAttribLocation(sBlitProg, 1, "a_uv");
    glLinkProgram(sBlitProg);
    glDeleteShader(vs);
    glDeleteShader(fs);
    sBlitTexLoc = glGetUniformLocation(sBlitProg, "u_tex");
}

static void openFirstController(void) {
    int n = SDL_NumJoysticks();
    for (int i = 0; i < n; i++) {
        if (SDL_IsGameController(i)) {
            sPad = SDL_GameControllerOpen(i);
            if (sPad) {
                fprintf(stderr, "STV controller: %s\n", SDL_GameControllerName(sPad));
                return;
            }
        }
    }
}

static void stvShutdown(void) {
    stvAudioShutdown();
    stvGxTexShutdown();
    if (sToastTex) {
        glDeleteTextures(1, &sToastTex);
        sToastTex = 0;
    }
    if (sPad) {
        SDL_GameControllerClose(sPad);
        sPad = NULL;
    }
    if (sGlCtx) {
        SDL_GL_DeleteContext(sGlCtx);
        sGlCtx = NULL;
    }
    if (sWindow) {
        SDL_DestroyWindow(sWindow);
        sWindow = NULL;
    }
    SDL_Quit();
}

void stvEnsureInit(void) {
    if (sInitDone) {
        return;
    }
    sInitDone = 1;
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER) != 0) {
        fprintf(stderr, "STV SDL_Init failed: %s\n", SDL_GetError());
        exit(1);
    }
    atexit(stvShutdown);
    if (SDL_GameControllerAddMappingsFromFile("gamecontrollerdb.txt") < 0) {
        SDL_GameControllerAddMappingsFromFile("/storage/.local/ports/paper-mario-ttyd/gamecontrollerdb.txt");
    }
    openFirstController();

    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 16);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);

    sWindow = SDL_CreateWindow("Paper Mario: TTYD", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                               1280, 720, SDL_WINDOW_OPENGL | SDL_WINDOW_FULLSCREEN_DESKTOP);
    if (!sWindow) {
        fprintf(stderr, "STV SDL_CreateWindow failed: %s\n", SDL_GetError());
        exit(1);
    }
    sGlCtx = SDL_GL_CreateContext(sWindow);
    if (!sGlCtx) {
        fprintf(stderr, "STV SDL_GL_CreateContext failed: %s\n", SDL_GetError());
        exit(1);
    }
    SDL_GL_SetSwapInterval(1);
    SDL_GL_GetDrawableSize(sWindow, &sDrawW, &sDrawH);
    fprintf(stderr, "STV GL: %s / %s, drawable %dx%d\n",
            glGetString(GL_VERSION), glGetString(GL_RENDERER), sDrawW, sDrawH);

    initEfbAndBlit();
    stvGxTexInit();
    stvGxInit();
    stvBindEfb();
}

void stvBindEfb(void) {
    glBindFramebuffer(GL_FRAMEBUFFER, sEfbFbo);
}

void stvGetEfbSize(int* w, int* h) {
    *w = sEfbW;
    *h = sEfbH;
}

void stvSetDispSize(int w, int h) {
    if (w > 0 && w <= sEfbW) sDispW = w;
    if (h > 0 && h <= sEfbH) sDispH = h;
}

void stvClearEfb(float r, float g, float b, float a, float depth, int clear_color, int clear_depth) {
    GLbitfield mask = 0;
    stvGxFlushBatch();
    stvBindEfb();
    glDisable(GL_SCISSOR_TEST);
    if (clear_color) {
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glClearColor(r, g, b, a);
        mask |= GL_COLOR_BUFFER_BIT;
    }
    if (clear_depth) {
        glDepthMask(GL_TRUE);
        glClearDepthf(depth);
        mask |= GL_DEPTH_BUFFER_BIT;
    }
    if (mask) {
        glClear(mask);
    }
    glEnable(GL_SCISSOR_TEST);
}

static void glyph5x7(char c, u8 rows[7]) {
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    static const struct { char ch; u8 r[7]; } kFont[] = {
        {'0',{0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}},{'1',{0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}},
        {'2',{0x0E,0x11,0x01,0x02,0x04,0x08,0x1F}},{'3',{0x1F,0x02,0x04,0x02,0x01,0x11,0x0E}},
        {'4',{0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}},{'5',{0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}},
        {'6',{0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}},{'7',{0x1F,0x01,0x02,0x04,0x08,0x08,0x08}},
        {'8',{0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}},{'9',{0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}},
        {'A',{0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}},{'B',{0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}},
        {'C',{0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}},{'D',{0x1C,0x12,0x11,0x11,0x11,0x12,0x1C}},
        {'E',{0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}},{'F',{0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}},
        {'G',{0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}},{'H',{0x11,0x11,0x11,0x1F,0x11,0x11,0x11}},
        {'I',{0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}},{'J',{0x07,0x02,0x02,0x02,0x02,0x12,0x0C}},
        {'K',{0x11,0x12,0x14,0x18,0x14,0x12,0x11}},{'L',{0x10,0x10,0x10,0x10,0x10,0x10,0x1F}},
        {'M',{0x11,0x1B,0x15,0x15,0x11,0x11,0x11}},{'N',{0x11,0x19,0x15,0x13,0x11,0x11,0x11}},
        {'O',{0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}},{'P',{0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}},
        {'Q',{0x0E,0x11,0x11,0x11,0x15,0x12,0x0D}},{'R',{0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}},
        {'S',{0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}},{'T',{0x1F,0x04,0x04,0x04,0x04,0x04,0x04}},
        {'U',{0x11,0x11,0x11,0x11,0x11,0x11,0x0E}},{'V',{0x11,0x11,0x11,0x11,0x11,0x0A,0x04}},
        {'W',{0x11,0x11,0x11,0x15,0x15,0x1B,0x11}},{'X',{0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}},
        {'Y',{0x11,0x11,0x0A,0x04,0x04,0x04,0x04}},{'Z',{0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}},
        {':',{0x00,0x04,0x04,0x00,0x04,0x04,0x00}},{'.',{0x00,0x00,0x00,0x00,0x00,0x04,0x04}},
        {'-',{0x00,0x00,0x00,0x1F,0x00,0x00,0x00}},{'(',{0x02,0x04,0x08,0x08,0x08,0x04,0x02}},
        {')',{0x08,0x04,0x02,0x02,0x02,0x04,0x08}},{'/',{0x01,0x02,0x02,0x04,0x08,0x08,0x10}},
    };
    memset(rows, 0, 7);
    for (size_t i = 0; i < sizeof(kFont) / sizeof(kFont[0]); i++) {
        if (kFont[i].ch == c) {
            memcpy(rows, kFont[i].r, 7);
            return;
        }
    }
}

static void drawSaveStateToast(void) {
    const char* msg = portSaveStateStatus();
    if (!msg || !msg[0]) return;
    if (!sToastTex) {
        glGenTextures(1, &sToastTex);
        glBindTexture(GL_TEXTURE_2D, sToastTex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        sLastToast[0] = '\0';
    }
    if (strcmp(msg, sLastToast) != 0) {
        static u8 rgba[16][256][4];
        size_t len = strlen(msg);
        if (len > 40) len = 40;
        snprintf(sLastToast, sizeof(sLastToast), "%s", msg);
        for (int y = 0; y < 16; y++) {
            for (int x = 0; x < 256; x++) {
                rgba[y][x][0] = 10; rgba[y][x][1] = 14; rgba[y][x][2] = 22; rgba[y][x][3] = 215;
            }
        }
        for (size_t ci = 0; ci < len; ci++) {
            u8 rows[7];
            int bx = 4 + (int)ci * 6;
            glyph5x7(msg[ci], rows);
            for (int r = 0; r < 7; r++) {
                for (int c = 0; c < 5; c++) {
                    if ((rows[r] >> (4 - c)) & 1) {
                        int px = bx + c, py = 11 - r;
                        if (px < 256 && py >= 0 && py < 16) {
                            rgba[py][px][0] = 255; rgba[py][px][1] = 245; rgba[py][px][2] = 200; rgba[py][px][3] = 255;
                        }
                    }
                }
            }
        }
        glBindTexture(GL_TEXTURE_2D, sToastTex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 256, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    } else {
        glBindTexture(GL_TEXTURE_2D, sToastTex);
    }
    const GLfloat tq[] = {
        -0.96f, 0.86f, 0.0f, 0.0f,
         0.08f, 0.86f, 1.0f, 0.0f,
        -0.96f, 0.96f, 0.0f, 1.0f,
         0.08f, 0.96f, 1.0f, 1.0f,
    };
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat), tq);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat), tq + 2);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glDisable(GL_BLEND);
}

void stvPresentEfb(void) {
    if (!sWindow) {
        return;
    }
    stvGxFlush();
    stvGxFlushBatch();

    /* Present 4:3 EFB onto the screen framebuffer */
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glViewport(0, 0, sDrawW, sDrawH);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    int outH = sDrawH;
    int outW = (sDrawH * 4) / 3;
    if (outW > sDrawW) {
        outW = sDrawW;
        outH = (sDrawW * 3) / 4;
    }
    int outX = (sDrawW - outW) / 2;
    int outY = (sDrawH - outH) / 2;
    glViewport(outX, outY, outW, outH);

    glUseProgram(sBlitProg);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, sEfbColorTex);
    glUniform1i(sBlitTexLoc, 0);

    const GLfloat u1 = (GLfloat)sDispW / (GLfloat)sEfbW;
    const GLfloat v0 = 1.0f - (GLfloat)sDispH / (GLfloat)sEfbH;
    const GLfloat quad[] = {
        -1.0f, -1.0f, 0.0f, v0,
         1.0f, -1.0f, u1,   v0,
        -1.0f,  1.0f, 0.0f, 1.0f,
         1.0f,  1.0f, u1,   1.0f,
    };
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glDisableVertexAttribArray(2);
    glDisableVertexAttribArray(3);
    glDisableVertexAttribArray(4);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat), quad);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat), quad + 2);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    drawSaveStateToast();

    SDL_GL_SwapWindow(sWindow);

    /* Rebind EFB and restore GX GL state on next flush */
    stvBindEfb();
    stvGxInvalidateGl();
}

void portPlatformInit(void) {
    stvEnsureInit();
}

BOOL portPlatformPoll(void) {
    SDL_Event ev;
    if (!sInitDone) {
        return TRUE;
    }
    while (SDL_PollEvent(&ev)) {
        if (ev.type == SDL_QUIT) {
            portCrashQuitStarted();
            return FALSE;
        }
        if (ev.type == SDL_CONTROLLERDEVICEADDED && !sPad) {
            openFirstController();
        } else if (ev.type == SDL_CONTROLLERDEVICEREMOVED && sPad) {
            if (ev.cdevice.which == SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(sPad))) {
                SDL_GameControllerClose(sPad);
                sPad = NULL;
                openFirstController();
            }
        }
    }
    if (sPad) {
        int back = SDL_GameControllerGetButton(sPad, SDL_CONTROLLER_BUTTON_BACK);
        if (back && SDL_GameControllerGetButton(sPad, SDL_CONTROLLER_BUTTON_START)) {
            fprintf(stderr, "STV Select+Start exit\n");
            portCrashQuitStarted();
            return FALSE;
        }
        int rb = back && SDL_GameControllerGetButton(sPad, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER);
        int lb = back && SDL_GameControllerGetButton(sPad, SDL_CONTROLLER_BUTTON_LEFTSHOULDER);
        int dl = back && SDL_GameControllerGetButton(sPad, SDL_CONTROLLER_BUTTON_DPAD_LEFT);
        int dr = back && SDL_GameControllerGetButton(sPad, SDL_CONTROLLER_BUTTON_DPAD_RIGHT);
        int cur = (rb ? 1 : 0) | (lb ? 2 : 0) | (dl ? 4 : 0) | (dr ? 8 : 0);
        int rising = cur & ~sPrevBackCombo;
        sPrevBackCombo = cur;
        if (rising & 4) {
            sActiveSlot = 0;
            portSaveStateNotice("SLOT 1");
        } else if (rising & 8) {
            sActiveSlot = 1;
            portSaveStateNotice("SLOT 2");
        } else if (rising & 1) {
            portSaveStateRequest(sActiveSlot, 0);
        } else if (rising & 2) {
            portSaveStateRequest(sActiveSlot, 1);
        }
    } else {
        sPrevBackCombo = 0;
    }
    return TRUE;
}

void portPlatformPresent(void) {
    /* GXCopyDisp already calls stvPresentEfb() before clearing the EFB.
     * Presenting again in VIWaitForRetrace would blit the cleared black EFB. */
}

static s8 axisToStick(Sint16 v) {
    int scaled = (int)v * 127 / 32767;
    if (scaled > 127) scaled = 127;
    if (scaled < -127) scaled = -127;
    return (s8)scaled;
}

static u8 axisToTrig(Sint16 v) {
    int scaled = (int)v * 255 / 32767;
    if (scaled < 0) scaled = 0;
    if (scaled > 255) scaled = 255;
    return (u8)scaled;
}

static u16 autoTestButtons(void) {
    static int sParsed = 0;
    static struct { u32 frame; u16 btn; } sEv[32];
    static int sNumEv = 0;
    static u32 sFrame = 0;
    if (!sParsed) {
        sParsed = 1;
        const char* spec = getenv("TTYD_AUTO_INPUT");
        if (spec) {
            const char* p = spec;
            while (*p && sNumEv < 32) {
                char* end = NULL;
                unsigned long f = strtoul(p, &end, 10);
                if (end == p || *end != ':') break;
                p = end + 1;
                u16 b = 0;
                if (strncmp(p, "START", 5) == 0) { b = PAD_BUTTON_START; p += 5; }
                else if (strncmp(p, "DOWN", 4) == 0) { b = PAD_BUTTON_DOWN; p += 4; }
                else if (strncmp(p, "LEFT", 4) == 0) { b = PAD_BUTTON_LEFT; p += 4; }
                else if (strncmp(p, "RIGHT", 5) == 0) { b = PAD_BUTTON_RIGHT; p += 5; }
                else if (strncmp(p, "UP", 2) == 0) { b = PAD_BUTTON_UP; p += 2; }
                else if (*p == 'A') { b = PAD_BUTTON_A; p++; }
                else if (*p == 'B') { b = PAD_BUTTON_B; p++; }
                else if (*p == 'X') { b = PAD_BUTTON_X; p++; }
                else if (*p == 'Y') { b = PAD_BUTTON_Y; p++; }
                else if (*p == 'Z') { b = PAD_TRIGGER_Z; p++; }
                else if (*p == 'L') { b = PAD_TRIGGER_L; p++; }
                else if (*p == 'R') { b = PAD_TRIGGER_R; p++; }
                if (b) { sEv[sNumEv].frame = (u32)f; sEv[sNumEv].btn = b; sNumEv++; }
                if (*p == ',') p++;
            }
        }
    }
    sFrame++;
    u16 out = 0;
    for (int i = 0; i < sNumEv; i++) {
        if (sFrame >= sEv[i].frame && sFrame < sEv[i].frame + 5) {
            out |= sEv[i].btn;
        }
    }
    return out;
}

BOOL portPlatformReadPad(s32 chan, PADStatus* status) {
    if (chan != 0) {
        return FALSE;
    }
    u16 autoBtn = autoTestButtons();
    if (!sPad) {
        status->button = autoBtn;
        return TRUE; /* Port 1 connected with nothing pressed */
    }
    u16 btn = autoBtn;
    int selectHeld = SDL_GameControllerGetButton(sPad, SDL_CONTROLLER_BUTTON_BACK);
    if (SDL_GameControllerGetButton(sPad, SDL_CONTROLLER_BUTTON_A)) btn |= PAD_BUTTON_A;
    if (SDL_GameControllerGetButton(sPad, SDL_CONTROLLER_BUTTON_B)) btn |= PAD_BUTTON_B;
    if (SDL_GameControllerGetButton(sPad, SDL_CONTROLLER_BUTTON_X)) btn |= PAD_BUTTON_X;
    if (SDL_GameControllerGetButton(sPad, SDL_CONTROLLER_BUTTON_Y)) btn |= PAD_BUTTON_Y;
    if (!selectHeld) {
        if (SDL_GameControllerGetButton(sPad, SDL_CONTROLLER_BUTTON_START)) btn |= PAD_BUTTON_START;
        if (SDL_GameControllerGetButton(sPad, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER)) btn |= PAD_TRIGGER_Z;
        if (SDL_GameControllerGetButton(sPad, SDL_CONTROLLER_BUTTON_LEFTSHOULDER)) btn |= PAD_TRIGGER_L;
        if (SDL_GameControllerGetButton(sPad, SDL_CONTROLLER_BUTTON_DPAD_UP)) btn |= PAD_BUTTON_UP;
        if (SDL_GameControllerGetButton(sPad, SDL_CONTROLLER_BUTTON_DPAD_DOWN)) btn |= PAD_BUTTON_DOWN;
        if (SDL_GameControllerGetButton(sPad, SDL_CONTROLLER_BUTTON_DPAD_LEFT)) btn |= PAD_BUTTON_LEFT;
        if (SDL_GameControllerGetButton(sPad, SDL_CONTROLLER_BUTTON_DPAD_RIGHT)) btn |= PAD_BUTTON_RIGHT;
    }

    u8 lt = axisToTrig(SDL_GameControllerGetAxis(sPad, SDL_CONTROLLER_AXIS_TRIGGERLEFT));
    u8 rt = axisToTrig(SDL_GameControllerGetAxis(sPad, SDL_CONTROLLER_AXIS_TRIGGERRIGHT));
    if (lt > 128) btn |= PAD_TRIGGER_L;
    if (rt > 128) btn |= PAD_TRIGGER_R;
    if (btn & PAD_TRIGGER_L) lt = 255;

    status->button = btn;
    status->stickX = axisToStick(SDL_GameControllerGetAxis(sPad, SDL_CONTROLLER_AXIS_LEFTX));
    status->stickY = (s8)(-axisToStick(SDL_GameControllerGetAxis(sPad, SDL_CONTROLLER_AXIS_LEFTY)));
    status->substickX = axisToStick(SDL_GameControllerGetAxis(sPad, SDL_CONTROLLER_AXIS_RIGHTX));
    status->substickY = (s8)(-axisToStick(SDL_GameControllerGetAxis(sPad, SDL_CONTROLLER_AXIS_RIGHTY)));
    status->triggerLeft = lt;
    status->triggerRight = rt;
    return TRUE;
}

/* --- SDL2 Audio --- */
static int wallAudioEnabled(void) {
    static int enabled = -1;
    if (enabled < 0) {
        enabled = getenv("TTYD_STV_WALL_AUDIO") != NULL && getenv("TTYD_FAST") == NULL;
    }
    return enabled;
}

double stvAudioPumpSeconds(double nominal) {
    if (!wallAudioEnabled() || !sAudioDev) return nominal;
    Uint64 now = SDL_GetPerformanceCounter();
    double elapsed = sAudioLast ? (double)(now - sAudioLast) / SDL_GetPerformanceFrequency() : nominal;
    sAudioLast = now;
    /* Discard excess time on a loading stall instead of mixing old audio. */
    return elapsed < 0.064 ? elapsed : 0.064;
}

void stvAudioInit(void) {
    if (sAudioDev != 0) {
        return;
    }
    if (!(SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO)) {
        SDL_InitSubSystem(SDL_INIT_AUDIO);
    }
    SDL_AudioSpec want, have;
    memset(&want, 0, sizeof(want));
    want.freq = 32000;
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = 512;
    sAudioDev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (sAudioDev == 0) {
        fprintf(stderr, "STV SDL_OpenAudioDevice failed: %s\n", SDL_GetError());
    } else {
        fprintf(stderr, "STV audio: %d Hz %d ch\n", have.freq, have.channels);
        if (wallAudioEnabled()) {
            /* Prime 48 ms to cover the gap between video frames. */
            static const s16 silence[1536 * 2];
            stvAudioPush(silence, 1536);
        }
        SDL_PauseAudioDevice(sAudioDev, 0);
    }
}

void stvAudioPush(const s16* frames, int num_frames) {
    if (sAudioDev == 0 || num_frames <= 0) {
        return;
    }
    /* Cap queue to ~80 ms (32000 * 4 * 0.08 = 10240 bytes) to avoid audio drift */
    if (SDL_GetQueuedAudioSize(sAudioDev) > 10240) {
        return;
    }
    SDL_QueueAudio(sAudioDev, frames, (Uint32)(num_frames * 2 * sizeof(s16)));
}

int stvAudioQueuedBytes(void) {
    return sAudioDev ? (int)SDL_GetQueuedAudioSize(sAudioDev) : -1;
}

void stvAudioShutdown(void) {
    if (sAudioDev != 0) {
        SDL_CloseAudioDevice(sAudioDev);
        sAudioDev = 0;
    }
    sAudioLast = 0;
}

void stvAudioOnStateLoad(void) {
    sAudioLast = 0;
    if (sAudioDev != 0) {
        SDL_ClearQueuedAudio(sAudioDev);
        if (wallAudioEnabled()) {
            static const s16 silence[1536 * 2];
            stvAudioPush(silence, 1536);
        }
    }
}
