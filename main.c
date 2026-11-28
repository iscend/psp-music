/*
 * InGame Music - PSP Street (E1000) / CFW icin oyun ici MP3 calar
 *
 * Muzikler : ms0:/MUSIC klasorundeki mp3 dosyalari
 * Baslatma: oyunda PlayStation (HOME) tusuna ilk basista muzik baslar.
 * Devam    : kaldigi sarki + konum + ses seviyesi SAVE_FILE'a kaydedilir,
 *            sonraki oyun/oturumda oradan devam eder.
 * Kontroller (SELECT basili tutarken):
 *   R        -> sonraki sarki
 *   L        -> onceki sarki
 *   CROSS    -> duraklat / devam
 *   VOL UP   -> muzik sesi +
 *   VOL DOWN -> muzik sesi -
 */
#include <pspkernel.h>
#include <pspctrl.h>
#include <pspaudio.h>
#include <pspmp3.h>
#include <psputility.h>
#include <pspiofilemgr.h>
#include <string.h>
#include <stdio.h>

PSP_MODULE_INFO("IngameMusic", PSP_MODULE_KERNEL, 1, 0);

#define MUSIC_DIR    "ms0:/MUSIC"
#define SAVE_FILE    "ms0:/seplugins/ingame_music.dat"
#define START_BTN    PSP_CTRL_HOME      /* muzigi baslatan tus */
#define SAVE_EVERY   (5 * 1000000)      /* konum kayit araligi (us) */
#define HOLD_BTN     PSP_CTRL_SELECT
#define MAX_TRACKS   128
#define NAME_LEN     128
#define MP3_BUF_SIZE (16 * 1024)
#define PCM_BUF_SIZE (1152 * 4)
#define VOL_MAX      0x8000
#define VOL_STEP     0x0800

static char  playlist[MAX_TRACKS][NAME_LEN];
static int   track_count = 0;

static unsigned char mp3_buf[MP3_BUF_SIZE] __attribute__((aligned(64)));
static unsigned char pcm_buf[PCM_BUF_SIZE] __attribute__((aligned(64)));
static short         out_buf[PCM_BUF_SIZE]  __attribute__((aligned(64)));

static volatile int running = 1;
static int paused = 0;
static int volume = 0x5000;
static unsigned int old_buttons = 0;
static int last_read_end = 0;           /* dosyadan okunan son bayt konumu */

enum { RES_ENDED = 0, RES_NEXT = 1, RES_PREV = -1, RES_ERROR = 2 };

/* ---------- yardimcilar ---------- */

static char lc(char c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

static int has_mp3_ext(const char *n)
{
    int l = strlen(n);
    return l > 4 && n[l-4] == '.' && lc(n[l-3]) == 'm' &&
           lc(n[l-2]) == 'p' && n[l-1] == '3';
}

static const char *parse_int(const char *p, int *out)
{
    int v = 0;
    while (*p == ' ') p++;
    while (*p >= '0' && *p <= '9') { v = v * 10 + (*p - '0'); p++; }
    *out = v;
    return p;
}

static void scan_music(void)
{
    SceUID d = sceIoDopen(MUSIC_DIR);
    if (d < 0) return;
    SceIoDirent e;
    memset(&e, 0, sizeof(e));
    while (track_count < MAX_TRACKS && sceIoDread(d, &e) > 0) {
        int nl = strlen(e.d_name);
        if (!FIO_S_ISDIR(e.d_stat.st_mode) && has_mp3_ext(e.d_name) &&
            nl + sizeof(MUSIC_DIR) + 1 < NAME_LEN) {
            char *dst = playlist[track_count++];
            memcpy(dst, MUSIC_DIR "/", sizeof(MUSIC_DIR));
            memcpy(dst + sizeof(MUSIC_DIR), e.d_name, nl + 1);
        }
        memset(&e, 0, sizeof(e));
    }
    sceIoDclose(d);
}

/* ID3v2 etiketinin boyutu (yoksa 0) */
static int id3v2_size(SceUID fd)
{
    unsigned char h[10];
    sceIoLseek32(fd, 0, PSP_SEEK_SET);
    if (sceIoRead(fd, h, 10) != 10) return 0;
    if (h[0] != 'I' || h[1] != 'D' || h[2] != '3') return 0;
    return ((h[6] & 0x7f) << 21) | ((h[7] & 0x7f) << 14) |
           ((h[8] & 0x7f) << 7)  |  (h[9] & 0x7f);
}

static int fill_stream(SceUID fd, int h)
{
    SceUChar8 *dst; SceInt32 towrite, srcpos;
    if (sceMp3GetInfoToAddStreamData(h, &dst, &towrite, &srcpos) < 0) return -1;
    if (sceIoLseek32(fd, srcpos, PSP_SEEK_SET) < 0) return -1;
    int n = sceIoRead(fd, dst, towrite);
    if (n < 0) return -1;
    if (sceMp3NotifyAddStreamData(h, n) < 0) return -1;
    last_read_end = srcpos + n;
    return n;
}

/* ---------- kaydet / yukle ---------- */

static void save_state(const char *path, int offset)
{
    char buf[NAME_LEN + 40];
    int len = snprintf(buf, sizeof(buf), "%d %d\n%s\n", offset, volume, path);
    SceUID f = sceIoOpen(SAVE_FILE, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    if (f < 0) return;
    sceIoWrite(f, buf, len);
    sceIoClose(f);
}

/* Kayitli parcanin indeksini ve ofsetini dondurur (yoksa 0/0) */
static void load_state(int *idx, int *offset)
{
    char buf[NAME_LEN + 40], path[NAME_LEN];
    int off = 0, vol = 0;
    *idx = 0; *offset = 0;

    SceUID f = sceIoOpen(SAVE_FILE, PSP_O_RDONLY, 0);
    if (f < 0) return;
    int n = sceIoRead(f, buf, sizeof(buf) - 1);
    sceIoClose(f);
    if (n <= 0) return;
    buf[n] = 0;

    const char *p = parse_int(buf, &off);
    p = parse_int(p, &vol);
    while (*p == ' ' || *p == '\r' || *p == '\n') p++;
    int k = 0;
    while (*p && *p != '\r' && *p != '\n' && k < NAME_LEN - 1) path[k++] = *p++;
    path[k] = 0;
    if (k == 0) return;
    if (vol >= 0 && vol <= VOL_MAX) volume = vol;
    for (int i = 0; i < track_count; i++) {
        if (strcmp(playlist[i], path) == 0) {
            *idx = i;
            *offset = off > 0 ? off : 0;
            return;
        }
    }
}

/* Tus kontrolu: -1/0/1 donerse parca degistir */
static int poll_buttons(void)
{
    SceCtrlData pad;
    int ret = 0;
    sceCtrlPeekBufferPositive(&pad, 1);
    unsigned int pressed = pad.Buttons & ~old_buttons;
    old_buttons = pad.Buttons;

    if (!(pad.Buttons & HOLD_BTN)) return 0;

    if (pressed & PSP_CTRL_RTRIGGER) ret = RES_NEXT;
    if (pressed & PSP_CTRL_LTRIGGER) ret = RES_PREV;
    if (pressed & PSP_CTRL_CROSS)    paused = !paused;
    if (pressed & PSP_CTRL_VOLUP)   { volume += VOL_STEP; if (volume > VOL_MAX) volume = VOL_MAX; }
    if (pressed & PSP_CTRL_VOLDOWN) { volume -= VOL_STEP; if (volume < 0) volume = 0; }
    return ret;
}

/* ---------- tek sarki cal ---------- */

static int play_track(const char *path, int resume_off)
{
    int result = RES_ENDED;
    int handle = -1, ach = -1;
    SceUID fd = sceIoOpen(path, PSP_O_RDONLY, 0);
    if (fd < 0) return RES_ERROR;

    int start = id3v2_size(fd);
    int end   = sceIoLseek32(fd, 0, PSP_SEEK_END);
    if (end <= start) { sceIoClose(fd); return RES_ERROR; }

    if (resume_off > start && resume_off < end - 4096) start = resume_off;
    last_read_end = start;
    unsigned int last_save = sceKernelGetSystemTimeLow();

    SceMp3InitArg arg;
    memset(&arg, 0, sizeof(arg));
    arg.mp3StreamStart = start;
    arg.mp3StreamEnd   = end;
    arg.mp3Buf     = mp3_buf;
    arg.mp3BufSize = MP3_BUF_SIZE;
    arg.pcmBuf     = pcm_buf;
    arg.pcmBufSize = PCM_BUF_SIZE;

    handle = sceMp3ReserveMp3Handle(&arg);
    if (handle < 0) { sceIoClose(fd); return RES_ERROR; }

    if (fill_stream(fd, handle) < 0 || sceMp3Init(handle) < 0) {
        result = RES_ERROR;
        goto done;
    }
    sceMp3SetLoopNum(handle, 0);

    int rate = sceMp3GetSamplingRate(handle);
    int chn  = sceMp3GetMp3ChannelNum(handle);
    int cur_samples = 0;

    for (;;) {
        int was_paused = paused;
        int r = poll_buttons();
        int cur_pos = last_read_end - MP3_BUF_SIZE;   /* tampondaki ~1sn geri */
        if (cur_pos < start) cur_pos = start;

        if (r) { result = r; break; }
        if (!running) { save_state(path, cur_pos); result = RES_ENDED; break; }
        if (paused != was_paused && paused) save_state(path, cur_pos);
        if (paused) { sceKernelDelayThread(50000); continue; }

        if (sceKernelGetSystemTimeLow() - last_save > SAVE_EVERY) {
            save_state(path, cur_pos);
            last_save = sceKernelGetSystemTimeLow();
        }

        if (sceMp3CheckStreamDataNeeded(handle) > 0) {
            if (fill_stream(fd, handle) < 0) { result = RES_ERROR; break; }
        }

        short *pcm;
        int bytes = sceMp3Decode(handle, &pcm);
        if (bytes <= 0) break;                      /* sarki bitti */

        int samples = bytes / (2 * (chn > 0 ? chn : 2));

        if (samples != cur_samples) {               /* kanal (yeniden) ayir */
            if (ach >= 0) sceAudioSRCChRelease();
            ach = sceAudioSRCChReserve(samples, rate, 2);
            if (ach < 0) { result = RES_ERROR; break; }
            cur_samples = samples;
        }

        short *src = pcm;
        if (chn == 1) {                             /* mono -> stereo */
            for (int i = 0; i < samples; i++) out_buf[2*i] = out_buf[2*i+1] = pcm[i];
            src = out_buf;
        }
        sceAudioSRCOutputBlocking(volume, src);
    }

    if (ach >= 0) sceAudioSRCChRelease();
done:
    sceMp3ReleaseMp3Handle(handle);
    sceIoClose(fd);
    return result;
}

/* ---------- ana thread ---------- */

static int player_thread(SceSize args, void *argp)
{
    /* oyunun acilmasini bekle, sonra moduller hazir olsun */
    sceKernelDelayThread(5 * 1000000);

    sceUtilityLoadModule(PSP_MODULE_AV_AVCODEC);
    sceUtilityLoadModule(PSP_MODULE_AV_MP3);
    sceMp3InitResource();

    scan_music();
    if (track_count == 0) goto out;

    /* PlayStation (HOME) tusuna basilana kadar bekle */
    SceCtrlData pad;
    for (;;) {
        if (!running) goto out;
        sceCtrlPeekBufferPositive(&pad, 1);
        if (pad.Buttons & START_BTN) break;
        sceKernelDelayThread(30000);
    }
    old_buttons = pad.Buttons;

    int idx = 0, resume = 0, errors = 0;
    load_state(&idx, &resume);

    while (running) {
        int r = play_track(playlist[idx], resume);
        resume = 0;                       /* sadece ilk parca kaldigi yerden */

        if (r == RES_ERROR) {
            if (++errors >= track_count) {          /* hepsi bozuksa vazgec */
                sceKernelDelayThread(2 * 1000000);
                errors = 0;
            }
        } else {
            errors = 0;
        }

        if (!running) break;
        if (r == RES_PREV) idx = (idx + track_count - 1) % track_count;
        else               idx = (idx + 1) % track_count;
        save_state(playlist[idx], 0);     /* yeni parca basindan baslar */
    }

out:
    sceMp3TermResource();
    sceKernelExitDeleteThread(0);
    return 0;
}

int module_start(SceSize args, void *argp)
{
    SceUID th = sceKernelCreateThread("IngameMusic", player_thread, 0x30, 0x4000, 0, NULL);
    if (th >= 0) sceKernelStartThread(th, 0, NULL);
    return 0;
}

int module_stop(SceSize args, void *argp)
{
    running = 0;
    sceKernelDelayThread(200000);
    return 0;
}
