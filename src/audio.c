// Playback: libmpv decodes every stream (MP3 / AAC / Opus / FLAC / HLS / playlists) through one code path and
// writes 44.1 kHz s16 stereo PCM into a private FIFO (ao=pcm). A reader thread moves that PCM into a ring, and
// raylib's audio device (miniaudio: PipeWire / PulseAudio / ALSA) plays it from a callback. Because the program
// owns the PCM, the visualiser sees exactly what is being heard. The FIFO's back-pressure paces mpv in real
// time, so there is no busy loop anywhere: every thread blocks in poll(), the audio callback, or nanosleep.
//
// With --no-audio (or when no sound device opens) a "null sink" thread consumes the ring at the real-time rate,
// so streams still decode, the visualiser still moves and nothing piles up.
#include "rc.h"
#include <mpv/client.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#include <time.h>
#include <sys/stat.h>

#define SR 44100
#define RING_FRAMES 65536                 // 1.49 s of stereo s16
#define TARGET_FRAMES (SR * 35 / 100)     // keep ~0.35 s queued (latency vs. underrun safety)
#define VIS_RING 8192

// ---- library handles, threads and PCM buffers (exempt from g_machine) ----
static mpv_handle *sMpv;
static char sFifo[256];
static int sFd = -1;
static pthread_t sReader, sNull;
static atomic_bool sRun;
static atomic_bool sQuitting;   // shutdown: the reader discards PCM so mpv's ao never blocks on a full FIFO
static bool sHaveDevice;
static AudioStream sStream;
static int16_t sRing[RING_FRAMES * 2];
static atomic_uint_fast64_t sW, sR;         // frames written / read (monotonic)
static atomic_uint sFlushGen, sDrainedGen;  // reader drains the FIFO, consumer drops the ring
static unsigned sConsumerGen;
static atomic_uint sLastPcmMs;
static float sVis[VIS_RING];
static atomic_uint sVisW;
static int sRetries;
static uint32_t sRetryAtMs;
static char sLastLog[160];

static void sleepMs(int ms) {
    struct timespec ts = {ms / 1000, (long) (ms % 1000) * 1000000L};
    nanosleep(&ts, NULL);
}

// Consumer side (audio callback or null sink): copy frames out, zero-fill an underrun, feed the vis ring.
static void consume(int16_t *out, unsigned frames) {
    const unsigned dg = atomic_load(&sDrainedGen);
    if (dg != sConsumerGen) {                // station changed: drop what is queued from the old one
        sConsumerGen = dg;
        atomic_store(&sR, atomic_load(&sW));
    }
    uint64_t r = atomic_load(&sR), w = atomic_load(&sW);
    unsigned avail = (unsigned) (w - r), n = frames < avail ? frames : avail;
    for (unsigned i = 0; i < n; i++) {
        const unsigned k = (unsigned) ((r + i) % RING_FRAMES);
        out[2 * i] = sRing[2 * k];
        out[2 * i + 1] = sRing[2 * k + 1];
    }
    atomic_store(&sR, r + n);
    if (n < frames) memset(out + 2 * n, 0, (frames - n) * 4);
    unsigned vw = atomic_load(&sVisW);
    for (unsigned i = 0; i < frames; i++) sVis[(vw + i) % VIS_RING] = (out[2 * i] + out[2 * i + 1]) * (0.5f / 32768.f);
    atomic_store(&sVisW, vw + frames);
}

static void audioCallback(void *buffer, unsigned int frames) { consume((int16_t *) buffer, frames); }

static void *nullSinkThread(void *arg) {
    (void) arg;
    int16_t buf[1024 * 2];
    struct timespec next;
    clock_gettime(CLOCK_MONOTONIC, &next);
    while (atomic_load(&sRun)) {
        consume(buf, 1024);
        next.tv_nsec += (long) (1024.0 * 1e9 / SR);
        while (next.tv_nsec >= 1000000000L) { next.tv_nsec -= 1000000000L; next.tv_sec++; }
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
    }
    return NULL;
}

static void *readerThread(void *arg) {
    (void) arg;
    uint8_t buf[16384 + 4];
    int carry = 0;
    unsigned gen = atomic_load(&sFlushGen);
    while (atomic_load(&sRun)) {
        const unsigned want = atomic_load(&sFlushGen);
        if (want != gen) {                   // drain whatever the old stream left in the FIFO
            gen = want;
            while (read(sFd, buf, sizeof buf - 4) > 0) {}
            carry = 0;
            atomic_store(&sDrainedGen, gen);
        }
        if (atomic_load(&sQuitting)) {
            struct pollfd q = {sFd, POLLIN, 0};
            if (poll(&q, 1, 20) > 0) while (read(sFd, buf, sizeof buf - 4) > 0) {}
            continue;
        }
        const uint64_t queued = atomic_load(&sW) - atomic_load(&sR);
        if (queued >= TARGET_FRAMES || RING_FRAMES - queued < 4096) { sleepMs(5); continue; }   // back-pressure
        struct pollfd p = {sFd, POLLIN, 0};
        if (poll(&p, 1, 100) <= 0) continue;
        ssize_t got = read(sFd, buf + carry, sizeof buf - 4 - (size_t) carry);
        if (got <= 0) { if (got < 0 && errno != EAGAIN && errno != EINTR) sleepMs(20); continue; }
        got += carry;
        const unsigned frames = (unsigned) (got / 4);
        uint64_t w = atomic_load(&sW);
        const int16_t *s = (const int16_t *) buf;
        for (unsigned i = 0; i < frames; i++) {
            const unsigned k = (unsigned) ((w + i) % RING_FRAMES);
            sRing[2 * k] = s[2 * i];
            sRing[2 * k + 1] = s[2 * i + 1];
        }
        atomic_store(&sW, w + frames);
        carry = (int) (got - frames * 4);
        if (carry) memmove(buf, buf + frames * 4, (size_t) carry);
        if (frames) atomic_store(&sLastPcmMs, millis());
    }
    return NULL;
}

static void setOpt(const char *k, const char *v) {
    if (mpv_set_option_string(sMpv, k, v) < 0) fprintf(stderr, "[audio] mpv option %s=%s rejected\n", k, v);
}

bool audioInit(bool noDevice) {
    snprintf(sFifo, sizeof sFifo, "%s/radioclock-%d.pcm", getenv("XDG_RUNTIME_DIR") ? getenv("XDG_RUNTIME_DIR") : "/tmp",
             (int) getpid());
    unlink(sFifo);
    if (mkfifo(sFifo, 0600) != 0) { perror("[audio] mkfifo"); return false; }
    // O_RDWR keeps a writer reference so mpv closing / reopening the FIFO between streams never gives us EOF
    sFd = open(sFifo, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (sFd < 0) { perror("[audio] open fifo"); return false; }
    fcntl(sFd, F_SETPIPE_SZ, 65536);

    sMpv = mpv_create();
    if (!sMpv) { fprintf(stderr, "[audio] mpv_create failed\n"); return false; }
    setOpt("config", "no");
    setOpt("terminal", "no");
    setOpt("load-scripts", "no");
    setOpt("ytdl", "no");
    setOpt("input-default-bindings", "no");
    setOpt("vid", "no");
    setOpt("audio-display", "no");
    setOpt("idle", "yes");
    setOpt("ao", "pcm");
    setOpt("ao-pcm-file", sFifo);
    setOpt("ao-pcm-waveheader", "no");
    setOpt("audio-format", "s16");
    setOpt("audio-samplerate", "44100");
    setOpt("audio-channels", "stereo");
    setOpt("cache", "yes");
    setOpt("network-timeout", "20");
    setOpt("user-agent", "radioclock-linux/" GIT_REV);
    // reconnect a dropped HTTP stream inside ffmpeg (uniform for every station; a network drop is not a failure)
    setOpt("stream-lavf-o", "reconnect=1,reconnect_streamed=1,reconnect_delay_max=5");
    if (mpv_initialize(sMpv) < 0) { fprintf(stderr, "[audio] mpv_initialize failed\n"); return false; }
    mpv_request_log_messages(sMpv, "warn");
    mpv_observe_property(sMpv, 1, "audio-codec-name", MPV_FORMAT_STRING);
    mpv_observe_property(sMpv, 2, "audio-bitrate", MPV_FORMAT_DOUBLE);
    mpv_observe_property(sMpv, 3, "audio-params/samplerate", MPV_FORMAT_INT64);
    mpv_observe_property(sMpv, 4, "paused-for-cache", MPV_FORMAT_FLAG);
    mpv_observe_property(sMpv, 5, "cache-buffering-state", MPV_FORMAT_INT64);
    mpv_observe_property(sMpv, 6, "metadata/by-key/icy-title", MPV_FORMAT_STRING);
    mpv_observe_property(sMpv, 7, "metadata/by-key/icy-name", MPV_FORMAT_STRING);
    mpv_observe_property(sMpv, 8, "media-title", MPV_FORMAT_STRING);
    mpv_observe_property(sMpv, 9, "demuxer-cache-duration", MPV_FORMAT_DOUBLE);

    atomic_store(&sRun, true);
    pthread_create(&sReader, NULL, readerThread, NULL);
    sHaveDevice = false;
    if (!noDevice) {
        SetTraceLogLevel(LOG_WARNING);
        InitAudioDevice();
        if (IsAudioDeviceReady()) {
            SetAudioStreamBufferSizeDefault(2048);
            sStream = LoadAudioStream(SR, 16, 2);
            SetAudioStreamCallback(sStream, audioCallback);
            PlayAudioStream(sStream);
            sHaveDevice = true;
        } else {
            fprintf(stderr, "[audio] no sound device: decoding to a null sink\n");
        }
    }
    if (!sHaveDevice) pthread_create(&sNull, NULL, nullSinkThread, NULL);
    audioApplyVolume();
    return true;
}

void audioShutdown(void) {
    if (!sMpv) return;
    atomic_store(&sQuitting, true);   // keep draining the FIFO until mpv is gone, then stop the threads
    mpv_terminate_destroy(sMpv);
    sMpv = NULL;
    atomic_store(&sRun, false);
    pthread_join(sReader, NULL);
    if (sHaveDevice) {
        StopAudioStream(sStream);
        UnloadAudioStream(sStream);
        CloseAudioDevice();
    } else pthread_join(sNull, NULL);
    if (sFd >= 0) close(sFd);
    unlink(sFifo);
}

const char *audioOutputName(void) {
    if (sHaveDevice) return "sound device (miniaudio)";
    return g_machine.noAudio ? "none (--no-audio, null sink)" : "none (no sound device, null sink)";
}

void audioApplyVolume(void) {
    if (!sMpv) return;
    double v = g_machine.audio.volume * 100.0 / 21.0;
    mpv_set_property_async(sMpv, 0, "volume", MPV_FORMAT_DOUBLE, &v);
}

static void resetStreamInfo(void) {
    g_machine.audio.codec[0] = 0;
    g_machine.audio.bitrateK = 0;
    g_machine.audio.sampleRate = 0;
    g_machine.audio.icyName[0] = 0;
    g_machine.audio.track[0] = 0;
    g_machine.audio.error[0] = 0;
    g_machine.audio.sound = false;
    g_machine.audio.cacheSec = 0;
    sLastLog[0] = 0;
}

static void loadUrl(const char *url) {
    atomic_fetch_add(&sFlushGen, 1);
    const char *cmd[] = {"loadfile", url, "replace", NULL};
    mpv_command_async(sMpv, 0, cmd);
}

void audioPlayUrl(const char *url) {
    if (!sMpv || !url || !url[0]) return;
    resetStreamInfo();
    g_machine.audio.buffering = 0;
    g_machine.audio.startMs = millis();
    sRetries = 0;
    sRetryAtMs = 0;
    loadUrl(url);
}

void audioStop(void) {
    if (!sMpv) return;
    atomic_fetch_add(&sFlushGen, 1);
    const char *cmd[] = {"stop", NULL};
    mpv_command_async(sMpv, 0, cmd);
    resetStreamInfo();
    g_machine.audio.buffering = -1;
    sRetryAtMs = 0;
}

int audioPcmMono(float *out, int n) {
    if (n > VIS_RING) n = VIS_RING;
    const unsigned w = atomic_load(&sVisW);
    for (int i = 0; i < n; i++) out[i] = sVis[(w - (unsigned) n + (unsigned) i) % VIS_RING];
    return n;
}

static void copyStr(char *dst, size_t n, const mpv_event_property *p) {
    if (p->format == MPV_FORMAT_STRING && p->data) snprintf(dst, n, "%s", *(char **) p->data);
    else dst[0] = 0;
}

// FNV-1a over what the UI shows from the stream: property events only cost a frame when one of these changes
// (mpv reports cache duration / bitrate many times a second; a world-map redraw for each would waste CPU).
static uint32_t visibleHash(void) {
    const Machine *m = &g_machine;
    uint32_t h = 2166136261u;
    // bitrate and cache seconds are left out: they only show on the clock face, which redraws every second anyway
    const int ints[3] = {m->audio.sampleRate, m->audio.buffering, m->audio.sound};
    const unsigned char *b = (const unsigned char *) ints;
    for (size_t i = 0; i < sizeof ints; i++) { h ^= b[i]; h *= 16777619u; }
    const char *strs[4] = {m->audio.codec, m->audio.track, m->audio.icyName, m->audio.error};
    for (int k = 0; k < 4; k++) for (const char *c = strs[k]; *c; c++) { h ^= (unsigned char) *c; h *= 16777619u; }
    return h;
}

static bool hasCi(const char *hay, const char *needle) {
    if (!hay || !needle || !needle[0]) return false;
    return strcasestr(hay, needle) != NULL;
}

static const char *classifyError(const char *msg) {
    if (!msg || !msg[0]) return "failed";
    if (hasCi(msg, "404") || hasCi(msg, "not found")) return "not found";
    if (hasCi(msg, "451") || hasCi(msg, "region") || hasCi(msg, "geo")) return "not available in your region";
    if (hasCi(msg, "403") || hasCi(msg, "401") || hasCi(msg, "forbidden") || hasCi(msg, "unauthorized") ||
        hasCi(msg, "access denied"))
        return "access denied";
    if (hasCi(msg, "format") || hasCi(msg, "codec") || hasCi(msg, "unrecognized") || hasCi(msg, "demux") ||
        hasCi(msg, "decode") || hasCi(msg, "no audio"))
        return "unplayable format";
    if (hasCi(msg, "timeout") || hasCi(msg, "timed out") || hasCi(msg, "connection") || hasCi(msg, "network") ||
        hasCi(msg, "resolve") || hasCi(msg, "refused") || hasCi(msg, "reset") || hasCi(msg, "unreachable") ||
        hasCi(msg, "tls") || hasCi(msg, "ssl") || hasCi(msg, "500") || hasCi(msg, "502") || hasCi(msg, "503") ||
        hasCi(msg, "504"))
        return "connection problem";
    return "failed";
}

void audioPoll(void) {
    if (!sMpv) return;
    const uint32_t before = visibleHash();
    for (;;) {
        mpv_event *ev = mpv_wait_event(sMpv, 0);
        if (ev->event_id == MPV_EVENT_NONE) break;
        if (ev->event_id != MPV_EVENT_PROPERTY_CHANGE && ev->event_id != MPV_EVENT_GET_PROPERTY_REPLY) requestRedraw();
        if (ev->event_id == MPV_EVENT_AUDIO_RECONFIG || ev->event_id == MPV_EVENT_FILE_LOADED) {
            // observers only fire on a change: re-tuning the same stream would leave the cleared fields empty
            mpv_get_property_async(sMpv, 1, "audio-codec-name", MPV_FORMAT_STRING);
            mpv_get_property_async(sMpv, 3, "audio-params/samplerate", MPV_FORMAT_INT64);
            mpv_get_property_async(sMpv, 7, "metadata/by-key/icy-name", MPV_FORMAT_STRING);
            mpv_get_property_async(sMpv, 6, "metadata/by-key/icy-title", MPV_FORMAT_STRING);
        }
        switch (ev->event_id) {
            case MPV_EVENT_GET_PROPERTY_REPLY:
                if (ev->error < 0) break;
                __attribute__((fallthrough));   // same payload as a change
            case MPV_EVENT_PROPERTY_CHANGE: {
                mpv_event_property *p = ev->data;
                switch (ev->reply_userdata) {
                    case 1: copyStr(g_machine.audio.codec, sizeof g_machine.audio.codec, p); break;
                    case 2: if (p->format == MPV_FORMAT_DOUBLE) g_machine.audio.bitrateK = (int) (*(double *) p->data / 1000.0 + 0.5); break;
                    case 3: if (p->format == MPV_FORMAT_INT64) g_machine.audio.sampleRate = (int) *(int64_t *) p->data; break;
                    case 4: if (p->format == MPV_FORMAT_FLAG && *(int *) p->data && g_machine.audio.playing) g_machine.audio.buffering = 0; break;
                    case 5:
                        if (p->format == MPV_FORMAT_INT64 && g_machine.audio.buffering >= 0)
                            g_machine.audio.buffering = (int) *(int64_t *) p->data;
                        break;
                    case 6: copyStr(g_machine.audio.track, sizeof g_machine.audio.track, p); break;
                    case 7: copyStr(g_machine.audio.icyName, sizeof g_machine.audio.icyName, p); break;
                    case 8:
                        // media-title is the URL's file name until the stream sends metadata: only a fallback
                        break;
                    case 9: g_machine.audio.cacheSec = p->format == MPV_FORMAT_DOUBLE ? (float) *(double *) p->data : 0.f; break;
                }
                break;
            }
            case MPV_EVENT_LOG_MESSAGE: {
                mpv_event_log_message *m = ev->data;
                snprintf(sLastLog, sizeof sLastLog, "%s", m->text);
                size_t L = strlen(sLastLog);
                while (L && (sLastLog[L - 1] == '\n' || sLastLog[L - 1] == ' ')) sLastLog[--L] = 0;
                fprintf(stderr, "[mpv] %s: %s\n", m->prefix, sLastLog);
                break;
            }
            case MPV_EVENT_END_FILE: {
                mpv_event_end_file *e = ev->data;
                if (!g_machine.audio.playing) break;
                if (e->reason == MPV_END_FILE_REASON_ERROR) {
                    snprintf(g_machine.audio.error, sizeof g_machine.audio.error, "%s%s%s", mpv_error_string(e->error),
                             sLastLog[0] ? ": " : "", sLastLog);
                    fprintf(stderr, "[audio] stream failed: %s\n", g_machine.audio.error);
                    uiWarn(g_machine.audio.error, 6000);
                    g_machine.audio.playing = false;
                    g_machine.audio.stopped = true;
                    g_machine.audio.buffering = -1;
                    rmOnStreamError(classifyError(g_machine.audio.error));
                } else if (e->reason == MPV_END_FILE_REASON_EOF) {
                    // a live stream ended (server or network dropped it): reconnect, it is not the station's fault
                    if (sRetries < 5) {
                        sRetries++;
                        sRetryAtMs = millis() + 1000u * (unsigned) sRetries;
                        uiWarn("Stream ended: reconnecting...", 3000);
                    } else {
                        g_machine.audio.playing = false;
                        g_machine.audio.stopped = true;
                        uiWarn("Stream ended", 4000);
                        rmOnStreamError("connection problem");
                    }
                }
                break;
            }
            default: break;
        }
    }
    if (sRetryAtMs && (int32_t) (millis() - sRetryAtMs) >= 0) {
        sRetryAtMs = 0;
        if (g_machine.audio.playing) { g_machine.audio.buffering = 0; loadUrl(g_machine.audio.stream); }
    }
    // "sound" = PCM reached the ring in the last half second; that also ends "Connecting..."
    const uint32_t last = atomic_load(&sLastPcmMs);
    const bool prevSound = g_machine.audio.sound;
    const bool sound = g_machine.audio.playing && last && (millis() - last) < 600 && last >= g_machine.audio.startMs;
    if (sound != prevSound) { g_machine.audio.sound = sound; requestRedraw(); }
    if (sound) {
        if (g_machine.audio.buffering >= 0) { g_machine.audio.buffering = -1; requestRedraw(); }
        g_machine.audio.lastPcmMs = last;
        if (!prevSound || !g_machine.rm.heard || g_machine.rm.ttfsActive) rmOnSound();
    }
    if (visibleHash() != before) requestRedraw();
}
