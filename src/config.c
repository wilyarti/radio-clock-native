// ~/.config/radioclock/config.ini: plain key=value lines (slots, volume, mode, alarm, display), written
// atomically (tmp + rename) a couple of seconds after the last change and on exit.
#include "rc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>

static const char *const kDefaults[8] = {
    // the firmware's factory slots 1-8 (src/storage_functions.cpp loadParamatersOnBoot)
    "http://radiorecord.hostingradio.ru/hbass96.aacp",
    "http://serpent0.duckdns.org:8088/mbcsfm.pls",
    "https://ice.creacast.com/sudradio_aac",
    "http://www.abc.net.au/res/streaming/audio/aac/radio_national.pls",
    "http://icecast.vgtrk.cdnvideo.ru/vestifm_mp3_192kbps",
    "http://173.226.180.143/alexjonesshow-mp3",
    "https://icecast-rian.cdnvideo.ru/voicerus",
    "http://radiorecord.hostingradio.ru/hbass96.aacp",
};

void configPath(char *out, size_t n, const char *file) { snprintf(out, n, "%s/%s", g_machine.configDir, file); }

static void mkdirs(const char *path) {
    char tmp[512];
    snprintf(tmp, sizeof tmp, "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') { *p = 0; mkdir(tmp, 0755); *p = '/'; }
    }
    mkdir(tmp, 0755);
}

void configDefaults(void) {
    Machine *m = &g_machine;
    for (int i = 0; i < kMaxStations; i++) {
        snprintf(m->defaultUrl[i], kUrlMax, "%s", i < 8 ? kDefaults[i] : "");
        snprintf(m->stationUrl[i], kUrlMax, "%s", m->defaultUrl[i]);
        m->stationName[i][0] = 0;
        m->rm.slotStar[i] = -1;
    }
    m->currentStation = 0;
    snprintf(m->audio.stream, kUrlMax, "%s", m->defaultUrl[0]);
    m->audio.volume = 10;
    m->audio.stopped = true;
    m->audio.buffering = -1;
    m->alarmHours = 7;
    m->alarmMinutes = 0;
    m->alarmVolume = 12;
    m->alarmEnabled = false;
    m->alarmFiredKey = -1;
    m->ui.mode = HM_CLOCK;
    m->ui.visTimeoutSec = 60;
    m->ui.pressedId = -1;
    m->ui.stRemoveSlot = -1;
    m->ui.listRows = 5;
    m->rm.selStar = m->rm.selGeo = -1;
    m->rm.playFg = true;
    m->sentry.enabled = true;
    m->vis.style = VIS_SPECTRUM;
    m->vis.specPeak = -40.f;
    m->vis.ref = -30.f;
    m->vis.ringPalTo = 1;
    m->vis.specFloor = -100.f;
    const char *home = getenv("XDG_CONFIG_HOME");
    if (home && home[0]) snprintf(m->configDir, sizeof m->configDir, "%s/radioclock", home);
    else snprintf(m->configDir, sizeof m->configDir, "%s/.config/radioclock", getenv("HOME") ? getenv("HOME") : ".");
}

void configLoad(void) {
    Machine *m = &g_machine;
    char path[600];
    configPath(path, sizeof path, "config.ini");
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[1200];
    while (fgets(line, sizeof line, f)) {
        size_t L = strlen(line);
        while (L && (line[L - 1] == '\n' || line[L - 1] == '\r')) line[--L] = 0;
        if (!line[0] || line[0] == '#') continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        const char *k = line, *v = eq + 1;
        int slot;
        if (sscanf(k, "station_%d", &slot) == 1 && slot >= 0 && slot < kMaxStations) snprintf(m->stationUrl[slot], kUrlMax, "%s", v);
        else if (sscanf(k, "stname_%d", &slot) == 1 && slot >= 0 && slot < kMaxStations)
            snprintf(m->stationName[slot], sizeof m->stationName[slot], "%s", v);
        else if (!strcmp(k, "volume")) m->audio.volume = atoi(v);
        else if (!strcmp(k, "currentStation")) m->currentStation = atoi(v);
        else if (!strcmp(k, "currentStream")) snprintf(m->audio.stream, kUrlMax, "%s", v);
        else if (!strcmp(k, "playerStopped")) m->audio.stopped = atoi(v) != 0;
        else if (!strcmp(k, "playUuid")) snprintf(m->rm.playUuid, sizeof m->rm.playUuid, "%s", v);
        else if (!strcmp(k, "playName")) snprintf(m->rm.playName, sizeof m->rm.playName, "%s", v);
        else if (!strcmp(k, "alarm_hours")) m->alarmHours = atoi(v) % 24;
        else if (!strcmp(k, "alarm_minutes")) m->alarmMinutes = atoi(v) % 60;
        else if (!strcmp(k, "alarm_enabled")) m->alarmEnabled = atoi(v) != 0;
        else if (!strcmp(k, "alarm_volume")) m->alarmVolume = atoi(v);
        else if (!strcmp(k, "mode")) m->ui.mode = atoi(v);
        else if (!strcmp(k, "panelCollapsed")) m->ui.panelCollapsed = atoi(v) != 0;
        else if (!strcmp(k, "visTimeout")) m->ui.visTimeoutSec = atoi(v);
        else if (!strcmp(k, "visStyle")) m->vis.style = atoi(v);
        else if (!strcmp(k, "data_dir")) { if (!m->dataDir[0]) snprintf(m->dataDir, sizeof m->dataDir, "%s", v); }
        else if (!strcmp(k, "scale")) { if (!m->winScale) m->winScale = atoi(v); }
        else if (!strcmp(k, "trendingWin")) m->rm.trendingWin = atoi(v) ? 1 : 0;
        else if (!strcmp(k, "sentry_enabled")) m->sentry.enabled = atoi(v) != 0;
    }
    fclose(f);
    if (m->audio.volume < 0 || m->audio.volume > 21) m->audio.volume = 10;
    if (m->alarmVolume < 0 || m->alarmVolume > 21) m->alarmVolume = 12;
    if (m->ui.mode < HM_CLOCK || m->ui.mode > HM_VIS) m->ui.mode = HM_CLOCK;
    if (m->currentStation < -1 || m->currentStation >= kMaxStations) m->currentStation = -1;
    if (m->vis.style < 0 || m->vis.style >= VIS_STYLE_COUNT) m->vis.style = VIS_SPECTRUM;
}

void configSave(void) {
    Machine *m = &g_machine;
    mkdirs(m->configDir);
    char path[600], tmp[620];
    configPath(path, sizeof path, "config.ini");
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) { fprintf(stderr, "[config] cannot write %s: %s\n", tmp, strerror(errno)); return; }
    fprintf(f, "# radioclock settings (written by the program; safe to edit while it is not running)\n");
    fprintf(f, "volume=%d\ncurrentStation=%d\ncurrentStream=%s\nplayerStopped=%d\n", m->audio.volume, m->currentStation,
            m->audio.stream, m->audio.stopped ? 1 : 0);
    fprintf(f, "playUuid=%s\nplayName=%s\n", m->rm.playUuid, m->rm.playName);
    fprintf(f, "alarm_hours=%d\nalarm_minutes=%d\nalarm_enabled=%d\nalarm_volume=%d\n", m->alarmHours, m->alarmMinutes,
            m->alarmEnabled ? 1 : 0, m->alarmVolume);
    fprintf(f, "mode=%d\npanelCollapsed=%d\nvisTimeout=%d\nvisStyle=%d\ntrendingWin=%d\nsentry_enabled=%d\n", m->ui.mode,
            m->ui.panelCollapsed ? 1 : 0, m->ui.visTimeoutSec, m->vis.style, m->rm.trendingWin,
            m->sentry.enabled ? 1 : 0);
    if (m->dataDir[0]) fprintf(f, "data_dir=%s\n", m->dataDir);
    if (m->winScale) fprintf(f, "scale=%d\n", m->winScale);
    for (int i = 0; i < kMaxStations; i++) {
        fprintf(f, "station_%d=%s\n", i, m->stationUrl[i]);
        if (m->stationName[i][0]) fprintf(f, "stname_%d=%s\n", i, m->stationName[i]);
    }
    fclose(f);
    rename(tmp, path);
    m->dirty = false;
}

void configMarkDirty(void) {
    g_machine.dirty = true;
    g_machine.dirtyMs = millis();
}
