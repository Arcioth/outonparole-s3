// the sound card, without miniaudio: the mixer in audio.c fills 44.1 kHz stereo float blocks, this just plays them
#include <stdlib.h>
#include <string.h>

#define FR 1024
typedef void (*fill_fn)(float *out, unsigned frames);
static fill_fn fill;

#ifdef _WIN32
#include <windows.h>
#define NB 4
static short pcm[NB][FR * 2];
static WAVEHDR hdr[NB];
static HWAVEOUT wo;

static void mix(WAVEHDR *h)
{
    float f[FR * 2];
    short *s = (short *)h->lpData;
    fill(f, FR);
    for (int i = 0; i < FR * 2; i++) s[i] = f[i] > 1 ? 32767 : f[i] < -1 ? -32767 : (short)(f[i] * 32767);
}

static void CALLBACK done(HWAVEOUT h, UINT msg, DWORD_PTR inst, DWORD_PTR a, DWORD_PTR b)
{
    if (msg != WOM_DONE) return;
    mix((WAVEHDR *)a);
    waveOutWrite(h, (WAVEHDR *)a, sizeof(WAVEHDR));
}

int out_open(fill_fn f)
{
    WAVEFORMATEX wf = { WAVE_FORMAT_PCM, 2, 44100, 44100 * 4, 4, 16, 0 };
    fill = f;
    if (waveOutOpen(&wo, WAVE_MAPPER, &wf, (DWORD_PTR)done, 0, CALLBACK_FUNCTION)) return 0;
    for (int i = 0; i < NB; i++) {
        hdr[i].lpData = (char *)pcm[i];
        hdr[i].dwBufferLength = sizeof pcm[i];
        waveOutPrepareHeader(wo, &hdr[i], sizeof hdr[i]);
        mix(&hdr[i]);
        waveOutWrite(wo, &hdr[i], sizeof hdr[i]);
    }
    return 1;
}
#elif defined(__APPLE__)
#include <AudioToolbox/AudioToolbox.h>

static void cb(void *u, AudioQueueRef q, AudioQueueBufferRef b)
{
    fill(b->mAudioData, FR);
    b->mAudioDataByteSize = FR * 8;
    AudioQueueEnqueueBuffer(q, b, 0, NULL);
}

int out_open(fill_fn f)
{
    AudioStreamBasicDescription d = { 44100, kAudioFormatLinearPCM, kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked, 8, 1, 8, 2, 32, 0 };
    AudioQueueRef q;
    fill = f;
    if (AudioQueueNewOutput(&d, cb, NULL, NULL, NULL, 0, &q)) return 0;
    for (int i = 0; i < 4; i++) {
        AudioQueueBufferRef b;
        AudioQueueAllocateBuffer(q, FR * 8, &b);
        cb(NULL, q, b);
    }
    return !AudioQueueStart(q, NULL);
}
#elif defined(__EMSCRIPTEN__)
#include <emscripten.h>

static float web_pcm[FR * 2];

EMSCRIPTEN_KEEPALIVE float *out_web_pull(int frames)
{
    int n = frames > FR ? FR : frames;
    if (fill) fill(web_pcm, (unsigned)n);
    else memset(web_pcm, 0, (size_t)n * 2 * sizeof(float));
    return web_pcm;
}

int out_open(fill_fn f)
{
    fill = f;
    EM_ASM({
        window.__oopStartAudio = function() {
            if (window.__oopAudioOn) return;
            var AC = window.AudioContext || window.webkitAudioContext;
            if (!AC) return;
            var ctx = new AC({ sampleRate: 44100 });
            var node = ctx.createScriptProcessor(1024, 0, 2);
            node.onaudioprocess = function(e) {
                var outL = e.outputBuffer.getChannelData(0);
                var outR = e.outputBuffer.getChannelData(1);
                var n = outL.length;
                var ptr = Module._out_web_pull(n);
                var f32 = Module.HEAPF32;
                var base = ptr >> 2;
                for (var i = 0; i < n; i++) {
                    outL[i] = f32[base + i * 2];
                    outR[i] = f32[base + i * 2 + 1];
                }
            };
            node.connect(ctx.destination);
            window.__oopAudioCtx = ctx;
            window.__oopAudioOn = true;
            if (ctx.state === "suspended") ctx.resume();
        };
        window.addEventListener("pointerdown", function() {
            if (window.__oopStartAudio) window.__oopStartAudio();
            if (window.__oopAudioCtx && window.__oopAudioCtx.state === "suspended") window.__oopAudioCtx.resume();
        }, { passive: true });
        window.addEventListener("keydown", function() {
            if (window.__oopStartAudio) window.__oopStartAudio();
            if (window.__oopAudioCtx && window.__oopAudioCtx.state === "suspended") window.__oopAudioCtx.resume();
        }, { passive: true });
    });
    return 1;
}
#else
#include <dlfcn.h>
#include <pthread.h>

static int (*snd_open)(void **, const char *, int, int);
static int (*snd_params)(void *, int, int, unsigned, unsigned, int, unsigned);
static long (*snd_writei)(void *, const void *, unsigned long);
static int (*snd_recover)(void *, int, int);
static void *pcm;

static void *run(void *u)
{
    float f[FR * 2];
    short s[FR * 2];
    for (;;) {
        fill(f, FR);
        for (int i = 0; i < FR * 2; i++) s[i] = f[i] > 1 ? 32767 : f[i] < -1 ? -32767 : (short)(f[i] * 32767);
        long n = snd_writei(pcm, s, FR);
        if (n < 0) snd_recover(pcm, (int)n, 1);
    }
    return NULL;
}

int out_open(fill_fn f)
{
    void *lib = dlopen("libasound.so.2", RTLD_LAZY);
    pthread_t t;
    fill = f;
    if (!lib) return 0;
    snd_open = dlsym(lib, "snd_pcm_open");
    snd_params = dlsym(lib, "snd_pcm_set_params");
    snd_writei = dlsym(lib, "snd_pcm_writei");
    snd_recover = dlsym(lib, "snd_pcm_recover");
    if (!snd_open || !snd_params || !snd_writei || !snd_recover) return 0;
    // format 2 is S16_LE, access 3 is interleaved
    if (snd_open(&pcm, "default", 0, 0) || snd_params(pcm, 2, 3, 2, 44100, 1, 100000)) return 0;
    return !pthread_create(&t, NULL, run, NULL);
}
#endif
