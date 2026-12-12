#include "Platform/a3d.h"
#include "types_a3d.h"
#include <windows.h>
#include <SDL3/SDL.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <pthread.h>

#ifndef A3D_OK
#define A3D_OK 0
#endif

typedef struct PortWaveFormat {
    uint16_t wFormatTag;
    uint16_t nChannels;
    uint32_t nSamplesPerSec;
    uint32_t nAvgBytesPerSec;
    uint16_t nBlockAlign;
    uint16_t wBitsPerSample;
    uint16_t cbSize;
} PortWaveFormat;

typedef struct PortA3dSource {
    IA3dSource iface;
    IA3dSourceVtbl* vtbl;
    uint8_t* buf;
    uint32_t bufSize;
    uint32_t writePos; /* not used; Lock gives pointer */
    uint32_t playCursor;
    double playFrac;
    int playing;
    int looping;
    float gain;
    float pitch;
    float panL;
    float panR;
    uint32_t freq;
    PortWaveFormat fmt;
    /* play events */
    DWORD eventPos[8];
    HANDLE eventHandle[8];
    int eventCount;
    uint32_t lastCursor;
    pthread_mutex_t m;
} PortA3dSource;

static SDL_AudioDeviceID g_a3dDev = 0;
static SDL_AudioStream* g_a3dStream = NULL;
static SDL_Mutex* g_a3dMutex = NULL;
static int g_a3dInit = 0;

#define MAX_A3D_SOURCES 64
static PortA3dSource* g_sources[MAX_A3D_SOURCES];
static int g_sourceCount = 0;

static void a3d_mixer_pump(void);

static void a3d_start_mixer(void);
static void a3d_ensure_audio(void) {
    if (g_a3dInit) return;
    g_a3dInit = 1;
    if (!SDL_WasInit(SDL_INIT_AUDIO)) SDL_InitSubSystem(SDL_INIT_AUDIO);
    SDL_AudioSpec spec;
    memset(&spec,0,sizeof(spec));
    spec.format = SDL_AUDIO_S16;
    spec.channels = 2;
    spec.freq = 22050;
    g_a3dDev = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec);
    if (!g_a3dDev) { fprintf(stderr, "[a3d] SDL_OpenAudioDevice failed: %s\n", SDL_GetError()); return; }
    g_a3dStream = SDL_CreateAudioStream(&spec, &spec);
    if (g_a3dStream) SDL_BindAudioStream(g_a3dDev, g_a3dStream);
    SDL_ResumeAudioDevice(g_a3dDev);
    g_a3dMutex = SDL_CreateMutex();
    fprintf(stderr, "[a3d] SDL3 audio initialized\n");
    a3d_start_mixer();
}

static void a3d_register_source(PortA3dSource* s) {
    SDL_LockMutex(g_a3dMutex);
    if (g_sourceCount < MAX_A3D_SOURCES) g_sources[g_sourceCount++] = s;
    SDL_UnlockMutex(g_a3dMutex);
}

/* ---- IA3dSource ---- */
static HRESULT __stdcall src_QueryInterface(IA3dSource* This, IID* iid, LPVOID* ppv) { (void)iid; if(ppv)*ppv=This; return 0; }
static ULONG __stdcall src_AddRef(IA3dSource* This) { (void)This; return 1; }
static ULONG __stdcall src_Release(IA3dSource* This) { (void)This; return 0; }
static HRESULT __stdcall src_LoadWaveFile(IA3dSource* This, LPSTR s) { (void)This; (void)s; return 0; }
static HRESULT __stdcall src_LoadWaveData(IA3dSource* This, LPVOID data, DWORD size) {
    PortA3dSource* s=(PortA3dSource*)This;
    if (s->buf) free(s->buf);
    s->buf=(uint8_t*)malloc(size); if(!s->buf){s->bufSize=0; return -1;}
    memcpy(s->buf,data,size); s->bufSize=size; return 0;
}
static HRESULT __stdcall src_AllocateAudioData(IA3dSource* This, int size) {
    PortA3dSource* s=(PortA3dSource*)This;
    if (s->buf) free(s->buf);
    s->buf=(uint8_t*)calloc(1, size>0?size:1); s->bufSize=(uint32_t)(size>0?size:0);
    return s->buf ? 0 : -1;
}
static HRESULT __stdcall src_FreeWaveData(IA3dSource* This) { PortA3dSource* s=(PortA3dSource*)This; free(s->buf); s->buf=NULL; s->bufSize=0; return 0; }
static HRESULT __stdcall src_SetAudioFormat(IA3dSource* This, LPVOID fmtp) {
    PortA3dSource* s=(PortA3dSource*)This; if (fmtp) memcpy(&s->fmt, fmtp, sizeof(PortWaveFormat)); return 0;
}
static HRESULT __stdcall src_GetAudioFormat(IA3dSource* This, LPVOID fmtp) {
    PortA3dSource* s=(PortA3dSource*)This; if (fmtp) memcpy(fmtp, &s->fmt, sizeof(PortWaveFormat)); return 0;
}
static HRESULT __stdcall src_GetAudioSize(IA3dSource* This) { return (HRESULT)((PortA3dSource*)This)->bufSize; }
static HRESULT __stdcall src_GetType(IA3dSource* This, LPDWORD t) { if(t)*t=1; return 0; }
static HRESULT __stdcall src_Lock(IA3dSource* This, DWORD writeCursor, DWORD bytes, LPVOID* p1, LPDWORD b1, LPVOID* p2, LPDWORD b2, DWORD flags) {
    (void)flags;
    PortA3dSource* s=(PortA3dSource*)This;
    if (!s->buf) { if(p1)*p1=NULL; if(b1)*b1=0; if(p2)*p2=NULL; if(b2)*b2=0; return -1; }
    if (writeCursor >= s->bufSize) writeCursor = writeCursor % (s->bufSize ? s->bufSize : 1);
    DWORD avail = s->bufSize - writeCursor;
    if (bytes <= avail) {
        if(p1)*p1 = s->buf + writeCursor; if(b1)*b1 = bytes;
        if(p2)*p2 = NULL; if(b2)*b2 = 0;
    } else {
        if(p1)*p1 = s->buf + writeCursor; if(b1)*b1 = avail;
        if(p2)*p2 = s->buf; if(b2)*b2 = bytes - avail;
    }
    return 0;
}
static HRESULT __stdcall src_Unlock(IA3dSource* This, LPVOID p1, DWORD b1, LPVOID p2, DWORD b2) { (void)This;(void)p1;(void)b1;(void)p2;(void)b2; return 0; }
static HRESULT __stdcall src_Play(IA3dSource* This, int loop) {
    PortA3dSource* s=(PortA3dSource*)This;
    /* If a one-shot finished, cursor is at end; restart from beginning. */
    if (!s->looping || loop) {
        /* don't disturb streaming sources mid-buffer unless they ended */
        if (s->bufSize > 0 && s->playCursor + (s->fmt.nChannels ? s->fmt.nChannels : 1) * ((s->fmt.wBitsPerSample==8)?1:2) > s->bufSize)
            { s->playCursor = 0; s->playFrac = 0; }
    }
    s->looping = loop;
    s->playing = 1;
    a3d_ensure_audio();
    return 0;
}
static HRESULT __stdcall src_Stop(IA3dSource* This) { ((PortA3dSource*)This)->playing = 0; return 0; }
static HRESULT __stdcall src_Rewind(IA3dSource* This) { PortA3dSource* s=(PortA3dSource*)This; s->playCursor = 0; s->playFrac = 0; return 0; }
static HRESULT __stdcall src_SetWaveTime(IA3dSource* This, A3DVAL t) { (void)This;(void)t; return 0; }
static HRESULT __stdcall src_GetWaveTime(IA3dSource* This, LPA3DVAL t) { if(t)*t=0; (void)This; return 0; }
static HRESULT __stdcall src_SetWavePosition(IA3dSource* This, DWORD p) { PortA3dSource* s=(PortA3dSource*)This; s->playCursor = p; s->playFrac = 0; return 0; }
static HRESULT __stdcall src_GetWavePosition(IA3dSource* This, LPDWORD p) { if(p)*p=((PortA3dSource*)This)->playCursor; return 0; }
static HRESULT __stdcall src_SetPosition3f(IA3dSource* This, A3DVAL x,A3DVAL y,A3DVAL z){(void)This;(void)x;(void)y;(void)z;return 0;}
static HRESULT __stdcall src_GetPosition3f(IA3dSource* This, LPA3DVAL x,LPA3DVAL y,LPA3DVAL z){if(x)*x=0;if(y)*y=0;if(z)*z=0;(void)This;return 0;}
static HRESULT __stdcall src_SetPosition3fv(IA3dSource* This, LPA3DVAL v){(void)This;(void)v;return 0;}
static HRESULT __stdcall src_GetPosition3fv(IA3dSource* This, LPA3DVAL v){(void)This;(void)v;return 0;}
static HRESULT __stdcall src_SetOrientationAngles3f(IA3dSource* This,A3DVAL a,A3DVAL b,A3DVAL c){(void)This;(void)a;(void)b;(void)c;return 0;}
static HRESULT __stdcall src_GetOrientationAngles3f(IA3dSource* This,LPA3DVAL a,LPA3DVAL b,LPA3DVAL c){if(a)*a=0;if(b)*b=0;if(c)*c=0;(void)This;return 0;}
static HRESULT __stdcall src_SetOrientationAngles3fv(IA3dSource* This,LPA3DVAL v){(void)This;(void)v;return 0;}
static HRESULT __stdcall src_GetOrientationAngles3fv(IA3dSource* This,LPA3DVAL v){(void)This;(void)v;return 0;}
static HRESULT __stdcall src_SetOrientation6f(IA3dSource* This,A3DVAL a,A3DVAL b,A3DVAL c,A3DVAL d,A3DVAL e,A3DVAL f){(void)This;(void)a;(void)b;(void)c;(void)d;(void)e;(void)f;return 0;}
static HRESULT __stdcall src_GetOrientation6f(IA3dSource* This,LPA3DVAL a,LPA3DVAL b,LPA3DVAL c,LPA3DVAL d,LPA3DVAL e,LPA3DVAL f){if(a)*a=0;if(b)*b=0;if(c)*c=0;if(d)*d=0;if(e)*e=0;if(f)*f=0;(void)This;return 0;}
static HRESULT __stdcall src_SetOrientation6fv(IA3dSource* This,LPA3DVAL v){(void)This;(void)v;return 0;}
static HRESULT __stdcall src_GetOrientation6fv(IA3dSource* This,LPA3DVAL v){(void)This;(void)v;return 0;}
static HRESULT __stdcall src_SetVelocity3f(IA3dSource* This,A3DVAL x,A3DVAL y,A3DVAL z){(void)This;(void)x;(void)y;(void)z;return 0;}
static HRESULT __stdcall src_GetVelocity3f(IA3dSource* This,LPA3DVAL x,LPA3DVAL y,LPA3DVAL z){if(x)*x=0;if(y)*y=0;if(z)*z=0;(void)This;return 0;}
static HRESULT __stdcall src_SetVelocity3fv(IA3dSource* This,LPA3DVAL v){(void)This;(void)v;return 0;}
static HRESULT __stdcall src_GetVelocity3fv(IA3dSource* This,LPA3DVAL v){(void)This;(void)v;return 0;}
static HRESULT __stdcall src_SetCone(IA3dSource* This,A3DVAL a,A3DVAL b,A3DVAL c){(void)This;(void)a;(void)b;(void)c;return 0;}
static HRESULT __stdcall src_GetCone(IA3dSource* This,LPA3DVAL a,LPA3DVAL b,LPA3DVAL c){if(a)*a=0;if(b)*b=0;if(c)*c=0;(void)This;return 0;}
static HRESULT __stdcall src_SetMinMaxDistance(IA3dSource* This,A3DVAL a,A3DVAL b,DWORD c){(void)This;(void)a;(void)b;(void)c;return 0;}
static HRESULT __stdcall src_GetMinMaxDistance(IA3dSource* This,LPA3DVAL a,LPA3DVAL b,LPDWORD c){if(a)*a=0;if(b)*b=0;if(c)*c=0;(void)This;return 0;}
static HRESULT __stdcall src_SetGain(IA3dSource* This,A3DVAL g){((PortA3dSource*)This)->gain=g;return 0;}
static HRESULT __stdcall src_GetGain(IA3dSource* This,LPA3DVAL g){if(g)*g=((PortA3dSource*)This)->gain;return 0;}
static HRESULT __stdcall src_SetPitch(IA3dSource* This,A3DVAL p){ PortA3dSource* s=(PortA3dSource*)This; s->pitch = p; return 0; }
static HRESULT __stdcall src_GetPitch(IA3dSource* This,LPA3DVAL p){ if(p)*p=((PortA3dSource*)This)->pitch; return 0; }
static HRESULT __stdcall src_SetDopplerScale(IA3dSource* This,A3DVAL v){(void)This;(void)v;return 0;}
static HRESULT __stdcall src_GetDopplerScale(IA3dSource* This,LPA3DVAL v){if(v)*v=1;(void)This;return 0;}
static HRESULT __stdcall src_SetDistanceModelScale(IA3dSource* This,A3DVAL v){(void)This;(void)v;return 0;}
static HRESULT __stdcall src_GetDistanceModelScale(IA3dSource* This,LPA3DVAL v){if(v)*v=1;(void)This;return 0;}
static HRESULT __stdcall src_SetEq(IA3dSource* This,A3DVAL v){(void)This;(void)v;return 0;}
static HRESULT __stdcall src_GetEq(IA3dSource* This,LPA3DVAL v){if(v)*v=0;(void)This;return 0;}
static HRESULT __stdcall src_SetPriority(IA3dSource* This,A3DVAL v){(void)This;(void)v;return 0;}
static HRESULT __stdcall src_GetPriority(IA3dSource* This,LPA3DVAL v){if(v)*v=1;(void)This;return 0;}
static HRESULT __stdcall src_SetRenderMode(IA3dSource* This,DWORD m){(void)This;(void)m;return 0;}
static HRESULT __stdcall src_GetRenderMode(IA3dSource* This,LPDWORD m){if(m)*m=1;(void)This;return 0;}
static HRESULT __stdcall src_GetAudibility(IA3dSource* This,LPA3DVAL a){if(a)*a=1;(void)This;return 0;}
static HRESULT __stdcall src_GetOcclusionFactor(IA3dSource* This,LPA3DVAL a){if(a)*a=0;(void)This;return 0;}
static HRESULT __stdcall src_GetStatus(IA3dSource* This,LPDWORD st){ PortA3dSource* s=(PortA3dSource*)This; if(st)*st = s->playing ? 1 : 0; return 0; }
static HRESULT __stdcall src_SetPanValues(IA3dSource* This,DWORD n,LPA3DVAL v){
    PortA3dSource* s=(PortA3dSource*)This;
    if (!v || n == 0) return 0;
    if (n == 1) { /* single pan value: treat as 0..1 or -1..1? store as balance */ float p=v[0]; s->panL = 1.0f; s->panR = 1.0f; if(p<0) s->panR = 1.0f+p; if(p>0) s->panL = 1.0f-p; return 0; }
    s->panL = v[0];
    s->panR = v[1];
    return 0;
}
static HRESULT __stdcall src_GetPanValues(IA3dSource* This,DWORD n,LPA3DVAL v){(void)This;(void)n;(void)v;return 0;}
static HRESULT __stdcall src_SetPlayEvent(IA3dSource* This,DWORD pos,HANDLE h){
    PortA3dSource* s=(PortA3dSource*)This;
    if (s->eventCount < 8) { s->eventPos[s->eventCount]=pos; s->eventHandle[s->eventCount]=h; s->eventCount++; }
    return 0;
}
static HRESULT __stdcall src_ClearPlayEvents(IA3dSource* This){ ((PortA3dSource*)This)->eventCount=0; return 0; }
static HRESULT __stdcall src_SetTransformMode(IA3dSource* This,DWORD m){(void)This;(void)m;return 0;}
static HRESULT __stdcall src_GetTransformMode(IA3dSource* This,LPDWORD m){if(m)*m=0;(void)This;return 0;}
static HRESULT __stdcall src_SetReflectionDelayScale(IA3dSource* This,A3DVAL v){(void)This;(void)v;return 0;}
static HRESULT __stdcall src_GetReflectionDelayScale(IA3dSource* This,LPA3DVAL v){if(v)*v=1;(void)This;return 0;}
static HRESULT __stdcall src_SetReflectionGainScale(IA3dSource* This,A3DVAL v){(void)This;(void)v;return 0;}
static HRESULT __stdcall src_GetReflectionGainScale(IA3dSource* This,LPA3DVAL v){if(v)*v=1;(void)This;return 0;}

static IA3dSourceVtbl g_srcVtbl;

static void init_src_vtbl(void) {
    static int inited=0; if(inited) return; inited=1;
    memset(&g_srcVtbl,0,sizeof(g_srcVtbl));
    g_srcVtbl.QueryInterface=src_QueryInterface; g_srcVtbl.AddRef=src_AddRef; g_srcVtbl.Release=src_Release;
    g_srcVtbl.LoadWaveFile=src_LoadWaveFile; g_srcVtbl.LoadWaveData=src_LoadWaveData; g_srcVtbl.AllocateAudioData=src_AllocateAudioData;
    g_srcVtbl.FreeWaveData=src_FreeWaveData; g_srcVtbl.SetAudioFormat=src_SetAudioFormat; g_srcVtbl.GetAudioFormat=src_GetAudioFormat;
    g_srcVtbl.GetAudioSize=src_GetAudioSize; g_srcVtbl.GetType=src_GetType; g_srcVtbl.Lock=src_Lock; g_srcVtbl.Unlock=src_Unlock;
    g_srcVtbl.Play=src_Play; g_srcVtbl.Stop=src_Stop; g_srcVtbl.Rewind=src_Rewind;
    g_srcVtbl.SetWaveTime=src_SetWaveTime; g_srcVtbl.GetWaveTime=src_GetWaveTime; g_srcVtbl.SetWavePosition=src_SetWavePosition; g_srcVtbl.GetWavePosition=src_GetWavePosition;
    g_srcVtbl.SetPosition3f=src_SetPosition3f; g_srcVtbl.GetPosition3f=src_GetPosition3f; g_srcVtbl.SetPosition3fv=src_SetPosition3fv; g_srcVtbl.GetPosition3fv=src_GetPosition3fv;
    g_srcVtbl.SetOrientationAngles3f=src_SetOrientationAngles3f; g_srcVtbl.GetOrientationAngles3f=src_GetOrientationAngles3f; g_srcVtbl.SetOrientationAngles3fv=src_SetOrientationAngles3fv; g_srcVtbl.GetOrientationAngles3fv=src_GetOrientationAngles3fv;
    g_srcVtbl.SetOrientation6f=src_SetOrientation6f; g_srcVtbl.GetOrientation6f=src_GetOrientation6f; g_srcVtbl.SetOrientation6fv=src_SetOrientation6fv; g_srcVtbl.GetOrientation6fv=src_GetOrientation6fv;
    g_srcVtbl.SetVelocity3f=src_SetVelocity3f; g_srcVtbl.GetVelocity3f=src_GetVelocity3f; g_srcVtbl.SetVelocity3fv=src_SetVelocity3fv; g_srcVtbl.GetVelocity3fv=src_GetVelocity3fv;
    g_srcVtbl.SetCone=src_SetCone; g_srcVtbl.GetCone=src_GetCone; g_srcVtbl.SetMinMaxDistance=src_SetMinMaxDistance; g_srcVtbl.GetMinMaxDistance=src_GetMinMaxDistance;
    g_srcVtbl.SetGain=src_SetGain; g_srcVtbl.GetGain=src_GetGain; g_srcVtbl.SetPitch=src_SetPitch; g_srcVtbl.GetPitch=src_GetPitch;
    g_srcVtbl.SetDopplerScale=src_SetDopplerScale; g_srcVtbl.GetDopplerScale=src_GetDopplerScale; g_srcVtbl.SetDistanceModelScale=src_SetDistanceModelScale; g_srcVtbl.GetDistanceModelScale=src_GetDistanceModelScale;
    g_srcVtbl.SetEq=src_SetEq; g_srcVtbl.GetEq=src_GetEq; g_srcVtbl.SetPriority=src_SetPriority; g_srcVtbl.GetPriority=src_GetPriority;
    g_srcVtbl.SetRenderMode=src_SetRenderMode; g_srcVtbl.GetRenderMode=src_GetRenderMode; g_srcVtbl.GetAudibility=src_GetAudibility; g_srcVtbl.GetOcclusionFactor=src_GetOcclusionFactor;
    g_srcVtbl.GetStatus=src_GetStatus; g_srcVtbl.SetPanValues=src_SetPanValues; g_srcVtbl.GetPanValues=src_GetPanValues;
    g_srcVtbl.SetPlayEvent=src_SetPlayEvent; g_srcVtbl.ClearPlayEvents=src_ClearPlayEvents;
    g_srcVtbl.SetTransformMode=src_SetTransformMode; g_srcVtbl.GetTransformMode=src_GetTransformMode;
    g_srcVtbl.SetReflectionDelayScale=src_SetReflectionDelayScale; g_srcVtbl.GetReflectionDelayScale=src_GetReflectionDelayScale;
    g_srcVtbl.SetReflectionGainScale=src_SetReflectionGainScale; g_srcVtbl.GetReflectionGainScale=src_GetReflectionGainScale;
}

static PortA3dSource* make_source(void) {
    init_src_vtbl();
    PortA3dSource* s = (PortA3dSource*)calloc(1, sizeof(PortA3dSource));
    s->iface.lpVtbl = &g_srcVtbl;
    s->vtbl = &g_srcVtbl;
    s->gain = 1.0f;
    s->pitch = 1.0f;
    s->panL = 1.0f;
    s->panR = 1.0f;
    s->fmt.wFormatTag = 1;
    s->fmt.nChannels = 1;
    s->fmt.nSamplesPerSec = 22050;
    s->fmt.wBitsPerSample = 16;
    s->fmt.nBlockAlign = 2;
    s->fmt.nAvgBytesPerSec = 44100;
    pthread_mutex_init(&s->m, NULL);
    a3d_register_source(s);
    return s;
}

/* ---- IA3d4 ---- */
typedef struct PortA3d4 {
    IA3d4 iface;
    IA3d4Vtbl* vtbl;
} PortA3d4;

static HRESULT __stdcall a4_QueryInterface(IA3d4* This,IID*riid,void**ppv){(void)riid; if(ppv)*ppv=This; return 0;}
static ULONG __stdcall a4_AddRef(IA3d4* This){(void)This; return 1;}
static ULONG __stdcall a4_Release(IA3d4* This){(void)This; return 0;}
static HRESULT __stdcall a4_SetOutputMode(IA3d4* This,DWORD a,DWORD b,DWORD c){(void)This;(void)a;(void)b;(void)c;return 0;}
static HRESULT __stdcall a4_GetOutputMode(IA3d4* This,LPDWORD a,LPDWORD b,LPDWORD c){if(a)*a=0;if(b)*b=0;if(c)*c=0;(void)This;return 0;}
static HRESULT __stdcall a4_SetResourceManagerMode(IA3d4* This,DWORD a){(void)This;(void)a;return 0;}
static HRESULT __stdcall a4_GetResourceManagerMode(IA3d4* This,LPDWORD a){if(a)*a=0;(void)This;return 0;}
static HRESULT __stdcall a4_SetHFAbsorbFactor(IA3d4* This,float a){(void)This;(void)a;return 0;}
static HRESULT __stdcall a4_GetHFAbsorbFactor(IA3d4* This,float* a){if(a)*a=0;(void)This;return 0;}
static HRESULT __stdcall a4_RegisterVersion(IA3d4* This,DWORD a){(void)This;(void)a;return 0;}
static HRESULT __stdcall a4_GetSoftwareCaps(IA3d4* This,LPA3DCAPS_SOFTWARE c){
    if(c){ memset(c,0,sizeof(*c)); c->dwSize=sizeof(*c); c->dwVersion=0x00040000; c->dwMax2DBuffers=32; c->dwMax3DBuffers=32; c->dwMinSampleRate=8000; c->dwMaxSampleRate=48000; c->dwOutputChannels=2; }
    return 0;
}
static HRESULT __stdcall a4_GetHardwareCaps(IA3d4* This,LPA3DCAPS_HARDWARE c){
    if(c){ memset(c,0,sizeof(*c)); c->dwSize=sizeof(*c); c->dwMax2DBuffers=0; c->dwMax3DBuffers=0; c->dwMinSampleRate=22050; c->dwMaxSampleRate=22050; c->dwOutputChannels=2; }
    return 0;
}
static HRESULT __stdcall a4_Clear(IA3d4* This){(void)This;return 0;}
static HRESULT __stdcall a4_Flush(IA3d4* This){(void)This;return 0;}
static HRESULT __stdcall a4_Compat(IA3d4* This,DWORD a,DWORD b){(void)This;(void)a;(void)b;return 0;}
static HRESULT __stdcall a4_Init(IA3d4* This,GUID* g,DWORD a,DWORD b){(void)This;(void)g;(void)a;(void)b;a3d_ensure_audio();return 0;}
static HRESULT __stdcall a4_IsFeatureAvailable(IA3d4* This,DWORD a){(void)This;(void)a;return 0;}
static HRESULT __stdcall a4_NewSource(IA3d4* This,DWORD t,LPA3DSOURCE* out){(void)t; a3d_ensure_audio(); if(out)*out=(IA3dSource*)make_source(); return out?0:-1;}
static HRESULT __stdcall a4_DuplicateSource(IA3d4* This,LPA3DSOURCE in,LPA3DSOURCE* out){(void)This;(void)in; if(out)*out=NULL; return 0;}
static HRESULT __stdcall a4_SetCooperativeLevel(IA3d4* This,HWND h,DWORD m){(void)This;(void)h;(void)m;a3d_ensure_audio();return 0;}
static HRESULT __stdcall a4_GetCooperativeLevel(IA3d4* This,LPDWORD m){if(m)*m=1;(void)This;return 0;}
static HRESULT __stdcall a4_SetMaxReflectionDelayTime(IA3d4* This,A3DVAL v){(void)This;(void)v;return 0;}
static HRESULT __stdcall a4_GetMaxReflectionDelayTime(IA3d4* This,LPA3DVAL v){if(v)*v=0;(void)This;return 0;}
static HRESULT __stdcall a4_SetCoordinateSystem(IA3d4* This,DWORD v){(void)This;(void)v;return 0;}
static HRESULT __stdcall a4_GetCoordinateSystem(IA3d4* This,LPDWORD v){if(v)*v=0;(void)This;return 0;}
static HRESULT __stdcall a4_SetOutputGain(IA3d4* This,A3DVAL v){(void)This;(void)v;return 0;}
static HRESULT __stdcall a4_GetOutputGain(IA3d4* This,LPA3DVAL v){if(v)*v=1;(void)This;return 0;}
static HRESULT __stdcall a4_SetNumFallbackSources(IA3d4* This,DWORD v){(void)This;(void)v;return 0;}
static HRESULT __stdcall a4_GetNumFallbackSources(IA3d4* This,LPDWORD v){if(v)*v=0;(void)This;return 0;}
static HRESULT __stdcall a4_SetRMPriorityBias(IA3d4* This,A3DVAL v){(void)This;(void)v;return 0;}
static HRESULT __stdcall a4_GetRMPriorityBias(IA3d4* This,LPA3DVAL v){if(v)*v=0;(void)This;return 0;}
static HRESULT __stdcall a4_DisableViewer(IA3d4* This){(void)This;return 0;}
static HRESULT __stdcall a4_SetUnitsPerMeter(IA3d4* This,A3DVAL v){(void)This;(void)v;return 0;}
static HRESULT __stdcall a4_GetUnitsPerMeter(IA3d4* This,LPA3DVAL v){if(v)*v=1;(void)This;return 0;}
static HRESULT __stdcall a4_SetDopplerScale(IA3d4* This,A3DVAL v){(void)This;(void)v;return 0;}
static HRESULT __stdcall a4_GetDopplerScale(IA3d4* This,LPA3DVAL v){if(v)*v=1;(void)This;return 0;}
static HRESULT __stdcall a4_SetDistanceModelScale(IA3d4* This,A3DVAL v){(void)This;(void)v;return 0;}
static HRESULT __stdcall a4_GetDistanceModelScale(IA3d4* This,LPA3DVAL v){if(v)*v=1;(void)This;return 0;}
static HRESULT __stdcall a4_SetEq(IA3d4* This,A3DVAL v){(void)This;(void)v;return 0;}
static HRESULT __stdcall a4_GetEq(IA3d4* This,LPA3DVAL v){if(v)*v=0;(void)This;return 0;}
static HRESULT __stdcall a4_Shutdown(IA3d4* This){(void)This;return 0;}
static HRESULT __stdcall a4_RegisterApp(IA3d4* This,IID* id){(void)This;(void)id;return 0;}

static IA3d4Vtbl g_a4Vtbl;
static PortA3d4 g_a4;

static void init_a4_vtbl(void){
    static int inited=0; if(inited) return; inited=1;
    memset(&g_a4Vtbl,0,sizeof(g_a4Vtbl));
    g_a4Vtbl.QueryInterface=a4_QueryInterface; g_a4Vtbl.AddRef=a4_AddRef; g_a4Vtbl.Release=a4_Release;
    g_a4Vtbl.SetOutputMode=a4_SetOutputMode; g_a4Vtbl.GetOutputMode=a4_GetOutputMode;
    g_a4Vtbl.SetResourceManagerMode=a4_SetResourceManagerMode; g_a4Vtbl.GetResourceManagerMode=a4_GetResourceManagerMode;
    g_a4Vtbl.SetHFAbsorbFactor=a4_SetHFAbsorbFactor; g_a4Vtbl.GetHFAbsorbFactor=a4_GetHFAbsorbFactor;
    g_a4Vtbl.RegisterVersion=a4_RegisterVersion; g_a4Vtbl.GetSoftwareCaps=a4_GetSoftwareCaps; g_a4Vtbl.GetHardwareCaps=a4_GetHardwareCaps;
    g_a4Vtbl.Clear=a4_Clear; g_a4Vtbl.Flush=a4_Flush; g_a4Vtbl.Compat=a4_Compat; g_a4Vtbl.Init=a4_Init; g_a4Vtbl.IsFeatureAvailable=a4_IsFeatureAvailable;
    g_a4Vtbl.NewSource=a4_NewSource; g_a4Vtbl.DuplicateSource=a4_DuplicateSource;
    g_a4Vtbl.SetCooperativeLevel=a4_SetCooperativeLevel; g_a4Vtbl.GetCooperativeLevel=a4_GetCooperativeLevel;
    g_a4Vtbl.SetMaxReflectionDelayTime=a4_SetMaxReflectionDelayTime; g_a4Vtbl.GetMaxReflectionDelayTime=a4_GetMaxReflectionDelayTime;
    g_a4Vtbl.SetCoordinateSystem=a4_SetCoordinateSystem; g_a4Vtbl.GetCoordinateSystem=a4_GetCoordinateSystem;
    g_a4Vtbl.SetOutputGain=a4_SetOutputGain; g_a4Vtbl.GetOutputGain=a4_GetOutputGain;
    g_a4Vtbl.SetNumFallbackSources=a4_SetNumFallbackSources; g_a4Vtbl.GetNumFallbackSources=a4_GetNumFallbackSources;
    g_a4Vtbl.SetRMPriorityBias=a4_SetRMPriorityBias; g_a4Vtbl.GetRMPriorityBias=a4_GetRMPriorityBias;
    g_a4Vtbl.DisableViewer=a4_DisableViewer; g_a4Vtbl.SetUnitsPerMeter=a4_SetUnitsPerMeter; g_a4Vtbl.GetUnitsPerMeter=a4_GetUnitsPerMeter;
    g_a4Vtbl.SetDopplerScale=a4_SetDopplerScale; g_a4Vtbl.GetDopplerScale=a4_GetDopplerScale;
    g_a4Vtbl.SetDistanceModelScale=a4_SetDistanceModelScale; g_a4Vtbl.GetDistanceModelScale=a4_GetDistanceModelScale;
    g_a4Vtbl.SetEq=a4_SetEq; g_a4Vtbl.GetEq=a4_GetEq; g_a4Vtbl.Shutdown=a4_Shutdown; g_a4Vtbl.RegisterApp=a4_RegisterApp;
}

HRESULT a3d_CoCreateInstance(GUID* null, IA3d4** ia3d, LPUNKNOWN null2, DWORD features)
{
    (void)null; (void)null2; (void)features;
    init_a4_vtbl();
    g_a4.iface.lpVtbl = &g_a4Vtbl;
    g_a4.vtbl = &g_a4Vtbl;
    a3d_ensure_audio();
    if (ia3d) *ia3d = &g_a4.iface;
    return 0;
}

static void a3d_fire_events(PortA3dSource* s, uint32_t oldPos, uint32_t newPos) {
    /* fire when cursor crosses event position */
    for (int i=0;i<s->eventCount;i++) {
        uint32_t p = s->eventPos[i];
        int crossed = 0;
        if (oldPos <= newPos) crossed = (p > oldPos && p <= newPos);
        else crossed = (p > oldPos || p <= newPos); /* wrapped */
        if (crossed && s->eventHandle[i]) {
            SetEvent(s->eventHandle[i]);
        }
    }
}

/* Mixes one chunk into the SDL stream when it holds less than wantMs; 0 when it had enough. */
static int a3d_mix_chunk(int wantMs) {
    {
        if (!g_a3dStream || !g_a3dMutex) return 0;
        int wantBytes = 22050 * 2 * 2 * wantMs / 1000; /* stereo 16-bit */
        int queued = SDL_GetAudioStreamQueued(g_a3dStream);
        if (queued >= wantBytes) return 0;
        int samples = 1024; /* stereo samples */
        int16_t mixbuf[1024*2];
        memset(mixbuf,0,sizeof(mixbuf));
        SDL_LockMutex(g_a3dMutex);
        for (int si=0; si<g_sourceCount; si++) {
            PortA3dSource* s = g_sources[si];
            if (!s || !s->playing || !s->buf || s->bufSize < 2) continue;
            int ch = s->fmt.nChannels ? s->fmt.nChannels : 1;
            int bps = (s->fmt.wBitsPerSample == 8) ? 1 : 2;
            int frameSize = ch * bps;
            if (frameSize <= 0) continue;
            int srcRate = s->fmt.nSamplesPerSec ? (int)s->fmt.nSamplesPerSec : 22050;
            double step = ((double)srcRate * (s->pitch > 0.01f ? (double)s->pitch : 1.0)) / 22050.0;
            uint32_t oldPos = s->playCursor;
            for (int i=0;i<samples;i++) {
                uint32_t cur = s->playCursor;
                if (cur + frameSize > s->bufSize) {
                    if (s->looping) { s->playCursor = 0; s->playFrac = 0; cur = 0; }
                    else { s->playing = 0; break; }
                }
                uint32_t next = cur + frameSize;
                int hasNext = (next + frameSize <= s->bufSize);
                if (!hasNext && s->looping) next = 0;
                double frac = s->playFrac;
                int32_t l0=0,r0=0,l1=0,r1=0;
                if (bps == 2) {
                    int16_t* p0 = (int16_t*)(s->buf + cur);
                    l0 = p0[0]; r0 = (ch >= 2) ? p0[1] : p0[0];
                    if (hasNext || s->looping) { int16_t* p1 = (int16_t*)(s->buf + next); l1=p1[0]; r1=(ch>=2)?p1[1]:p1[0]; } else { l1=l0; r1=r0; }
                } else {
                    uint8_t* p0 = s->buf + cur;
                    l0 = ((int)p0[0]-128)*256; r0 = (ch >= 2) ? (((int)p0[1]-128)*256) : l0;
                    if (hasNext || s->looping) { uint8_t* p1 = s->buf + next; l1=((int)p1[0]-128)*256; r1=(ch>=2)?(((int)p1[1]-128)*256):l1; } else { l1=l0; r1=r0; }
                }
                int32_t l = (int32_t)(l0 + (l1-l0)*frac);
                int32_t r = (int32_t)(r0 + (r1-r0)*frac);
                float g = s->gain;
                if (g < 0) g = 0; if (g > 1) g = 1;
                float lg = g * s->panL;
                float rg = g * s->panR;
                int vl = mixbuf[i*2] + (int)(l * lg);
                int vr = mixbuf[i*2+1] + (int)(r * rg);
                if (vl>32767) vl=32767; if (vl<-32768) vl=-32768;
                if (vr>32767) vr=32767; if (vr<-32768) vr=-32768;
                mixbuf[i*2] = (int16_t)vl;
                mixbuf[i*2+1] = (int16_t)vr;

                s->playFrac += step;
                while (s->playFrac >= 1.0) {
                    s->playFrac -= 1.0;
                    uint32_t prev = s->playCursor;
                    s->playCursor += frameSize;
                    if (s->playCursor + frameSize > s->bufSize) {
                        a3d_fire_events(s, prev, s->bufSize);
                        if (s->looping) { s->playCursor = 0; oldPos = 0; }
                        else { s->playing = 0; break; }
                    }
                }
            }
            if (s->playing) a3d_fire_events(s, oldPos, s->playCursor);
        }
        SDL_UnlockMutex(g_a3dMutex);
        SDL_PutAudioStreamData(g_a3dStream, mixbuf, samples * 2 * sizeof(int16_t));
    }
    return 1;
}

#ifdef __wasm__
/* wasm32 runs one thread: the game's frame loop mixes (Port_PumpSDLEvents calls this), and
 * refills the music stream the game's streaming thread would have refilled
 * (port_stubs.c, Port_RunWaitingThreads). The frame loop can stall for a while (loading), so
 * keep more queued than the mixer thread does. */
void Port_RunWaitingThreads(void);
void port_a3d_pump(void) {
    for (int i = 0; i < 8; i++) {
        if (!a3d_mix_chunk(200)) break;
        Port_RunWaitingThreads();
    }
}

static void a3d_start_mixer(void) {}
#else
void port_a3d_pump(void) {}

static void* a3d_mixer_thread(void* arg) {
    (void)arg;
    for (;;) {
        SDL_Delay(20);
        a3d_mix_chunk(100);
    }
    return NULL;
}

static void a3d_start_mixer(void) {
    static int started = 0;
    if (started) return;
    started = 1;
    pthread_t t;
    pthread_create(&t, NULL, a3d_mixer_thread, NULL);
    pthread_detach(t);
}
#endif

int a3d_RegisterAll(void) { return 0; }
void a3d_RegisterCLSID(LPCSTR str1, LPCSTR str2, char* str3) { (void)str1; (void)str2; (void)str3; }
HRESULT a3d_CoInitialize(void) { a3d_ensure_audio(); return 0; }
