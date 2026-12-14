#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdbool.h>
#include <ctype.h>
#include <math.h>
#include <errno.h>
#include <sys/stat.h>
#include <pthread.h>
#include <unistd.h>
#include <alsa/asoundlib.h>
#include <gtk/gtk.h>

#include "uac8_proto.h"
#include "uac8_gl.h"

#define TX_QUEUE_CAP 512
#define PRESET_MAGIC 0x38434155U

static const char *IN_NAMES[UAC8_NUM_IN_STRIPS] = {
    "INPUT 1", "INPUT 2", "INPUT 3", "INPUT 4",
    "INPUT 5", "INPUT 6", "INPUT 7", "INPUT 8", "S/PDIF",
    "ADAT 1", "ADAT 2", "ADAT 3", "ADAT 4",
    "ADAT 5", "ADAT 6", "ADAT 7", "ADAT 8"
};

static const char *DAW_NAMES[UAC8_NUM_DAW_PAIRS] = {
    "DAW 1/2",   "DAW 3/4",   "DAW 5/6",   "DAW 7/8",   "DAW 9/10",
    "DAW 11/12", "DAW 13/14", "DAW 15/16", "DAW 17/18", "DAW 19/20"
};

static const char *BUS_NAMES[UAC8_NUM_BUSES] = {
    "MAIN OUT",     "LINE OUT 1/2", "LINE OUT 3/4", "LINE OUT 5/6", "LINE OUT 7/8",
    "S/PDIF OUT",   "ADAT OUT 1/2", "ADAT OUT 3/4", "ADAT OUT 5/6", "ADAT OUT 7/8"
};

static const char *EFX_NAMES[8] = {
    "ROOM 1", "ROOM 2", "HALL 1", "HALL 2", "PLATE 1", "PLATE 2", "ECHO 1", "ECHO 2"
};

static const char *CLK_NAMES[4] = { "INTERNAL", "S/PDIF", "ADAT", "WORD CLOCK" };
static const char *SR_NAMES[6]  = { "44.1kHz", "48kHz", "88.2kHz", "96kHz", "176.4kHz", "192kHz" };

static inline int strip_to_hw_ch(int s) { return (s <= 8) ? s : (s + 1); }

typedef struct { uint8_t grp, ch, param, v1, v2; } tx_item_t;

typedef enum {
    EDIT_GAIN = 0,
    EDIT_IN_EFX,
    EDIT_DAW_EFX,
    EDIT_EFX_RET,
    EDIT_IN_PAN,
    EDIT_DAW_PAN,
    EDIT_IN_FADER,
    EDIT_DAW_FADER,
    EDIT_MST_FADER
} edit_kind_t;

typedef struct {
    edit_kind_t kind;
    int idx;
    GtkWidget *lbl;
} readout_edit_t;

typedef struct {
    snd_rawmidi_t *midi_in, *midi_out;
    pthread_t rx_thread, tx_thread;
    pthread_mutex_t lock;
    pthread_cond_t tx_cond;
    volatile bool running;
    bool connected, dump_requested;
    tx_item_t tx_queue[TX_QUEUE_CAP];
    int tx_count;

    uac8_state_t st;
    uint8_t meter_hold[UAC8_METER_BYTES];
    uint8_t meter_hold_ttl[UAC8_METER_BYTES];
    bool    meter_over[UAC8_METER_BYTES];
    uint8_t decay_div;

    int active_bus, alsa_card; bool alsa_sr_seen;
    bool show_digital, show_daw_ext, updating_ui;
    bool mem_save_armed, mem_blink_phase;
    guint meter_timer_id, mem_blink_timer_id;
    char current_file_path[512];

    GtkWidget *window, *status_lbl, *comp_info_lbl;
    GtkWidget *dig_exp_btn, *daw_exp_btn;
    GtkWidget *in_top_cols[UAC8_NUM_IN_STRIPS], *mix_in_cols[UAC8_NUM_IN_STRIPS], *in_flow_lbl[UAC8_NUM_IN_STRIPS];
    GtkWidget *daw_top_cols[UAC8_NUM_DAW_PAIRS], *mix_daw_cols[UAC8_NUM_DAW_PAIRS], *daw_flow_lbl[UAC8_NUM_DAW_PAIRS];

    GtkWidget *gain_lbl[8], *clip_led[8], *gain_knob[8], *auto_btn[8], *locut_btn[8];
    GtkWidget *hiz_btn[2], *phantom_btn[2], *pad_btn[3];
    GtkWidget *in_phase_btn[UAC8_NUM_IN_STRIPS], *in_efx_lbl[UAC8_NUM_IN_STRIPS];
    GtkWidget *in_efx_knob[UAC8_NUM_IN_STRIPS], *in_meter[UAC8_NUM_IN_STRIPS];

    GtkWidget *sr_dot[6], *clk_btn[4], *clk_led[4], *laptop_gl;
    GtkWidget *loopback_btn, *pwr_mgmt_btn, *mi_pwr_mgmt, *upsampling_btn, *mi_upsampling;
    GtkWidget *mem_btn[3], *mem_save_btn;
    GtkWidget *daw_phase_btn[UAC8_NUM_DAW_PAIRS], *daw_efx_lbl[UAC8_NUM_DAW_PAIRS];
    GtkWidget *daw_efx_knob[UAC8_NUM_DAW_PAIRS], *daw_meter[UAC8_NUM_DAW_PAIRS];

    GtkWidget *efx_on_btn, *efx_type_knob, *efx_type_lbl;
    GtkWidget *output_hdr_lbl, *master_meter, *efx_ret_lbl, *efx_ret_knob;
    GtkWidget *master_mute_btn, *master_fader, *master_fader_lbl;

    GtkWidget *mix_in_pan_lbl[UAC8_NUM_IN_STRIPS], *mix_in_pan_knob[UAC8_NUM_IN_STRIPS];
    GtkWidget *mix_in_mute[UAC8_NUM_IN_STRIPS], *mix_in_solo[UAC8_NUM_IN_STRIPS];
    GtkWidget *mix_in_fader[UAC8_NUM_IN_STRIPS], *mix_in_fader_lbl[UAC8_NUM_IN_STRIPS];

    GtkWidget *mix_daw_pan_lbl[UAC8_NUM_DAW_PAIRS], *mix_daw_pan_knob[UAC8_NUM_DAW_PAIRS];
    GtkWidget *mix_daw_mute[UAC8_NUM_DAW_PAIRS], *mix_daw_solo[UAC8_NUM_DAW_PAIRS];
    GtkWidget *mix_daw_fader[UAC8_NUM_DAW_PAIRS], *mix_daw_fader_lbl[UAC8_NUM_DAW_PAIRS];

    GtkWidget *mix_bus_title, *bus_tab_btn[UAC8_NUM_BUSES], *ph2_btn[5];
    meter_cfg_t m_in_cfg[UAC8_NUM_IN_STRIPS], m_daw_cfg[UAC8_NUM_DAW_PAIRS], m_mst_cfg;
} app_ctx_t;

static app_ctx_t g_app;

/* --- Bridge functions for uac8_gl.c --- */
int  uac8_get_active_bus(void) { return g_app.active_bus; }
bool uac8_is_updating_ui(void) { return g_app.updating_ui; }

static uint8_t scale_meter_seg(uint8_t raw)
{
    if (raw == 0) return 0;
    if (raw <= 8) return raw;
    uint8_t s = (uint8_t)((raw + 15) / 16);
    return s > 8 ? 8 : s;
}

void uac8_get_meter_chan(int idx, uint8_t *out_val, uint8_t *out_hold, bool *out_over)
{
    pthread_mutex_lock(&g_app.lock);
    if (idx >= 0 && idx < UAC8_METER_BYTES) {
        *out_val  = scale_meter_seg(g_app.st.meter_raw[idx]);
        *out_hold = g_app.meter_hold[idx];
        *out_over = g_app.meter_over[idx];
    } else {
        *out_val = 0; *out_hold = 0; *out_over = false;
    }
    pthread_mutex_unlock(&g_app.lock);
}

void uac8_clear_meter_over(int l_idx, int r_idx)
{
    pthread_mutex_lock(&g_app.lock);
    if (l_idx >= 0 && l_idx < UAC8_METER_BYTES) {
        g_app.meter_over[l_idx] = false;
        g_app.meter_hold[l_idx] = 0;
        if (l_idx < 8) g_app.st.clip_latched[l_idx] = false;
    }
    if (r_idx >= 0 && r_idx < UAC8_METER_BYTES) {
        g_app.meter_over[r_idx] = false;
        g_app.meter_hold[r_idx] = 0;
        if (r_idx < 8) g_app.st.clip_latched[r_idx] = false;
    }
    pthread_mutex_unlock(&g_app.lock);
}

static void clear_all_peaks_and_clips(void)
{
    pthread_mutex_lock(&g_app.lock);
    memset(g_app.st.meter_peak, 0, sizeof(g_app.st.meter_peak));
    memset(g_app.st.clip_latched, 0, sizeof(g_app.st.clip_latched));
    memset(g_app.meter_hold, 0, sizeof(g_app.meter_hold));
    memset(g_app.meter_over, 0, sizeof(g_app.meter_over));
    pthread_mutex_unlock(&g_app.lock);
}

void uac8_get_conn_loopback(bool *out_conn, bool *out_lb)
{
    pthread_mutex_lock(&g_app.lock);
    *out_conn = g_app.connected;
    *out_lb = (g_app.active_bus == 0 && g_app.st.loopback != 0);
    pthread_mutex_unlock(&g_app.lock);
}

static bool query_clip_led(int ch)
{
    pthread_mutex_lock(&g_app.lock);
    bool on = (ch >= 0 && ch < 8) ? g_app.st.clip_latched[ch] : false;
    pthread_mutex_unlock(&g_app.lock);
    return on;
}

static void click_clip_led(int ch)
{
    pthread_mutex_lock(&g_app.lock);
    if (ch >= 0 && ch < 8) {
        g_app.st.clip_latched[ch] = false;
        g_app.meter_over[ch] = false;
    }
    pthread_mutex_unlock(&g_app.lock);
}

static bool query_sr_led(int idx)
{
    pthread_mutex_lock(&g_app.lock);
    bool on = (g_app.st.sample_rate == idx);
    pthread_mutex_unlock(&g_app.lock);
    return on;
}

static bool query_clk_led(int cid)
{
    pthread_mutex_lock(&g_app.lock);
    bool on = (g_app.st.clock_src == cid);
    pthread_mutex_unlock(&g_app.lock);
    return on;
}

/* --- Value conversion --- */
static int16_t pos_to_q7(int pos)
{
    if (pos <= 0) return UAC8_Q7_INF;
    if (pos >= UAC8_UI_FADER_MAX) return UAC8_Q7_MAX_DB;
    if (pos == UAC8_UI_FADER_ZERO) return UAC8_Q7_ZERO_DB;
    double db = (pos < 50) ? (-63.0 + (pos - 1) * (33.0 / 49.0))
              : (pos < 150) ? (-30.0 + (pos - 50) * 0.3)
              : ((pos - 150) * 0.12);
    int q = (int)lround(db * 128.0);
    return (int16_t)(q < UAC8_Q7_MIN_AUDIBLE ? UAC8_Q7_MIN_AUDIBLE : (q > UAC8_Q7_MAX_DB ? UAC8_Q7_MAX_DB : q));
}

static int q7_to_pos(int16_t q7)
{
    if (q7 <= UAC8_Q7_INF) return 0;
    if (q7 >= UAC8_Q7_MAX_DB) return UAC8_UI_FADER_MAX;
    if (q7 == 0) return UAC8_UI_FADER_ZERO;
    double db = (double)q7 / 128.0;
    int p = (db <= -30.0) ? (1 + (int)lround((db + 63.0) * (49.0 / 33.0)))
          : (db < 0.0)    ? (50 + (int)lround((db + 30.0) / 0.3))
          : (150 + (int)lround(db / 0.12));
    return p < 1 ? 1 : (p > UAC8_UI_FADER_MAX ? UAC8_UI_FADER_MAX : p);
}

static int16_t parse_db_to_q7(const char *s, int16_t max_q7)
{
    while (*s && isspace((unsigned char)*s)) s++;
    if (!*s || strcasestr(s, "inf") || strcmp(s, "-~") == 0) return UAC8_Q7_INF;
    char *end = NULL;
    double db = strtod(s, &end);
    if (end == s || db <= -63.5) return UAC8_Q7_INF;
    int q = (int)lround(db * 128.0);
    if (q < UAC8_Q7_MIN_AUDIBLE) q = UAC8_Q7_MIN_AUDIBLE;
    if (q > max_q7) q = max_q7;
    return (int16_t)q;
}

static uint8_t parse_pan_str(const char *s)
{
    while (*s && isspace((unsigned char)*s)) s++;
    if (!*s || strcasecmp(s, "C") == 0) return 50;
    if (*s == 'L' || *s == 'l') {
        int v = atoi(s + 1);
        v = v < 0 ? 0 : (v > 50 ? 50 : v);
        return (uint8_t)(50 - v);
    }
    if (*s == 'R' || *s == 'r') {
        int v = atoi(s + 1);
        v = v < 0 ? 0 : (v > 50 ? 50 : v);
        return (uint8_t)(50 + v);
    }
    int v = atoi(s);
    if (v < -50) v = -50;
    if (v > 50)  v = 50;
    return (uint8_t)(50 + v);
}

static void fmt_q7(int16_t q7, char *buf, size_t n)
{
    if (q7 <= UAC8_Q7_INF) { snprintf(buf, n, "-inf"); return; }
    double db = (double)q7 / 128.0;
    if (fabs(db) < 0.05) snprintf(buf, n, "0");
    else if (db > 0.0)   snprintf(buf, n, "+%.1f", db);
    else                 snprintf(buf, n, "%.0f", db);
}

static void fmt_pan(uint8_t v, char *buf, size_t n)
{
    if (v > 100 || v == 50) snprintf(buf, n, "0");
    else if (v < 50)        snprintf(buf, n, "L%d", 50 - v);
    else                    snprintf(buf, n, "R%d", v - 50);
}

/* --- ALSA RawMIDI communication --- */
static bool is_allowed_sysex_write(uint8_t grp, uint8_t ch, uint8_t param)
{
    if (grp < UAC8_GRP_GLOBAL) return true;
    if (grp == UAC8_GRP_GLOBAL && ch == 0 && (param == UAC8_GLB_POWER_MGMT || param == UAC8_GLB_UPSAMPLING || param == UAC8_GLB_PHONE2_SRC)) return true;
    return false;
}

static bool open_uac8_midi(app_ctx_t *app)
{
    pthread_mutex_lock(&app->lock);
    if (app->midi_in)  { snd_rawmidi_close(app->midi_in);  app->midi_in = NULL; }
    if (app->midi_out) { snd_rawmidi_close(app->midi_out); app->midi_out = NULL; }
    app->connected = false; app->alsa_card = -1;
    int card = -1;
    while (snd_card_next(&card) >= 0 && card >= 0) {
        char *name = NULL;
        if (snd_card_get_name(card, &name) == 0 && name) {
            bool ok = (strstr(name, "UAC-8") != NULL);
            free(name);
            if (ok) {
                char dev[32];
                snprintf(dev, sizeof(dev), "hw:%d,0,1", card);
                if (snd_rawmidi_open(&app->midi_in, &app->midi_out, dev, SND_RAWMIDI_NONBLOCK) == 0) {
                    snd_rawmidi_params_t *p;
                    snd_rawmidi_params_alloca(&p);
                    snd_rawmidi_params_current(app->midi_in, p);
                    snd_rawmidi_params_set_buffer_size(app->midi_in, p, 65536);
                    snd_rawmidi_params(app->midi_in, p);
                    app->connected = true;
                    break;
                }
            }
        }
    }
    pthread_mutex_unlock(&app->lock);
    return app->connected;
}

static void send_uac8_param(app_ctx_t *app, uint8_t grp, uint8_t ch, uint8_t param, uint8_t v1, uint8_t v2)
{
    if (!is_allowed_sysex_write(grp, ch, param)) return;
    v1 &= 0x7F; v2 &= 0x7F;
    pthread_mutex_lock(&app->lock);
    for (int i = 0; i < app->tx_count; i++) {
        if (app->tx_queue[i].grp == grp && app->tx_queue[i].ch == ch && app->tx_queue[i].param == param) {
            app->tx_queue[i].v1 = v1; app->tx_queue[i].v2 = v2;
            pthread_cond_signal(&app->tx_cond);
            pthread_mutex_unlock(&app->lock);
            return;
        }
    }
    if (app->tx_count < TX_QUEUE_CAP) {
        app->tx_queue[app->tx_count++] = (tx_item_t){ grp, ch, param, v1, v2 };
        pthread_cond_signal(&app->tx_cond);
    }
    pthread_mutex_unlock(&app->lock);
}

static void send_uac8_q7(app_ctx_t *app, uint8_t grp, uint8_t ch, uint8_t param, int16_t q7)
{
    uint8_t v1, v2;
    uac8_encode_q7(q7, &v1, &v2);
    send_uac8_param(app, grp, ch, param, v1, v2);
}

static void request_uac8_dump(app_ctx_t *app)
{
    pthread_mutex_lock(&app->lock);
    app->dump_requested = true;
    pthread_cond_signal(&app->tx_cond);
    pthread_mutex_unlock(&app->lock);
}

static void write_sysex_pkt(app_ctx_t *app, const uint8_t *pkt, size_t len)
{
    if (!app->connected || !app->midi_out) return;
    size_t off = 0;
    for (int tries = 0; off < len && tries < 20; tries++) {
        ssize_t r = snd_rawmidi_write(app->midi_out, pkt + off, len - off);
        if (r > 0) off += (size_t)r;
        else if (r == -EAGAIN) usleep(3000);
        else break;
    }
    snd_rawmidi_drain(app->midi_out);
}

static void *midi_tx_worker(void *arg)
{
    app_ctx_t *app = (app_ctx_t *)arg;
    while (app->running) {
        bool do_dump = false, has_item = false;
        tx_item_t it = {0};
        pthread_mutex_lock(&app->lock);
        while (app->running && !app->dump_requested && app->tx_count == 0)
            pthread_cond_wait(&app->tx_cond, &app->lock);
        if (!app->running) { pthread_mutex_unlock(&app->lock); break; }
        if (app->dump_requested) { app->dump_requested = false; do_dump = true; }
        else if (app->tx_count > 0) {
            it = app->tx_queue[0];
            if (--app->tx_count > 0)
                memmove(&app->tx_queue[0], &app->tx_queue[1], sizeof(tx_item_t) * (size_t)app->tx_count);
            has_item = true;
        }
        pthread_mutex_unlock(&app->lock);

        if (do_dump) {
            const uint8_t req[6] = { 0xF0, 0x52, 0x00, 0x6C, UAC8_CMD_DUMP_REQ, 0xF7 };
            write_sysex_pkt(app, req, sizeof(req));
            usleep(30000);
        } else if (has_item && is_allowed_sysex_write(it.grp, it.ch, it.param)) {
            const uint8_t pkt[11] = { 0xF0, 0x52, 0x00, 0x6C, UAC8_CMD_PARAM, it.grp, it.ch, it.param, it.v1, it.v2, 0xF7 };
            write_sysex_pkt(app, pkt, sizeof(pkt));
            usleep(28000);
        }
    }
    return NULL;
}

static int find_uac8_pcm_card(void)
{
    char path[128], buf[256];
    for (int c = 0; c < 16; c++) {
        snprintf(path, sizeof(path), "/proc/asound/card%d/pcm0p/info", c);
        FILE *fp = fopen(path, "r");
        if (!fp) continue;
        size_t n = fread(buf, 1, sizeof(buf) - 1, fp);
        fclose(fp);
        buf[n] = 0;
        if (strstr(buf, "UAC-8")) return c;
    }
    return -1;
}

static int read_alsa_hw_sr(app_ctx_t *app)
{
    if (app->alsa_card < 0) app->alsa_card = find_uac8_pcm_card();
    if (app->alsa_card < 0) return -1;
    static const char * const subs[2] = { "pcm0p/sub0", "pcm0c/sub0" };
    char path[128], buf[512];
    bool card_ok = false;
    for (int i = 0; i < 2; i++) {
        snprintf(path, sizeof(path), "/proc/asound/card%d/%s/hw_params", app->alsa_card, subs[i]);
        FILE *fp = fopen(path, "r");
        if (!fp) continue;
        card_ok = true;
        size_t n = fread(buf, 1, sizeof(buf) - 1, fp);
        fclose(fp);
        buf[n] = 0;
        for (char *ln = buf; *ln; ) {
            if (strncmp(ln, "rate:", 5) == 0) {
                unsigned long hz = strtoul(ln + 5, NULL, 10);
                if (hz == 44100) return 0;
                if (hz == 48000) return 1;
                if (hz == 88200) return 2;
                if (hz == 96000) return 3;
                if (hz == 176400) return 4;
                if (hz == 192000) return 5;
            }
            char *nl = strchr(ln, 10);
            if (!nl) break;
            ln = nl + 1;
        }
    }
    if (!card_ok) app->alsa_card = -1;
    return -1;
}

static void apply_record(uac8_state_t *st, uint8_t grp, uint8_t ch, uint8_t param, uint8_t v1, uint8_t v2)
{
    if (grp == UAC8_GRP_INPUT) {
        if (param == UAC8_IN_GAIN && ch < 8) st->gain[ch] = v1;
        else if (param == UAC8_IN_LOCUT && ch < 8) st->locut[ch] = v1;
        else if (param == UAC8_IN_PAD && ch == 0 && v1 < 3) st->pad = v1;
        else if (param == UAC8_IN_PHASE && ch < UAC8_NUM_HW_CH) st->phase[ch] = v1;
        else if (param == UAC8_IN_48V && ch < 2) st->phantom48v[ch] = v1;
        else if (param == UAC8_IN_HIZ && ch < 2) st->hiz[ch] = v1;
        else if (param == UAC8_IN_LINK && ch < 8) st->auto_link[ch] = v1;
    } else if (grp >= UAC8_GRP_MIX_IN_BASE && grp < UAC8_GRP_MIX_IN_BASE + UAC8_NUM_BUSES) {
        int b = grp - UAC8_GRP_MIX_IN_BASE;
        if (ch < UAC8_NUM_HW_CH) {
            if (param == UAC8_MIX_MUTE) st->bus_in[b][ch].mute = v1;
            else if (param == UAC8_MIX_SOLO) st->bus_in[b][ch].solo = v1;
            else if (param == UAC8_MIX_EFX_SEND && b == 0) st->efx_send_q7[ch] = uac8_decode_q7(v1, v2);
            else if (param == UAC8_MIX_PAN) st->bus_in[b][ch].pan = (v1 <= 100) ? v1 : 50;
            else if (param == UAC8_MIX_FADER) st->bus_in[b][ch].fader_q7 = uac8_decode_q7(v1, v2);
        }
    } else if (grp >= UAC8_GRP_MIX_DAW_BASE && grp < UAC8_GRP_MIX_DAW_BASE + UAC8_NUM_BUSES) {
        int b = grp - UAC8_GRP_MIX_DAW_BASE;
        if (ch < UAC8_NUM_DAW_CH) {
            if (param == UAC8_MIX_MUTE) st->bus_daw[b][ch].mute = v1;
            else if (param == UAC8_MIX_SOLO) st->bus_daw[b][ch].solo = v1;
            else if (param == UAC8_MIX_EFX_SEND && b == 0) st->daw_efx_send_q7[ch] = uac8_decode_q7(v1, v2);
            else if (param == UAC8_MIX_PAN) st->bus_daw[b][ch].pan = (v1 <= 100) ? v1 : 50;
            else if (param == UAC8_MIX_FADER) st->bus_daw[b][ch].fader_q7 = uac8_decode_q7(v1, v2);
            else if (param == UAC8_DAW_PHASE && b == 0) st->daw_phase[ch] = v1;
        }
    } else if (grp == UAC8_GRP_MASTER) {
        if (param == UAC8_MST_MUTE && ch < UAC8_NUM_BUSES) st->master_mute[ch] = v1 ? 1 : 0;
        else if (param == UAC8_MST_LOOPBACK && ch == 0) st->loopback = v1 ? 1 : 0;
        else if (param == UAC8_MST_EFX_RET_MUTE && ch < UAC8_NUM_BUSES) st->efx_ret_mute[ch] = v1 ? 1 : 0;
        else if (param == UAC8_MST_EFX_RET && ch < UAC8_NUM_BUSES) st->efx_return_q7[ch] = uac8_decode_q7(v1, v2);
        else if (param == UAC8_MST_FADER && ch < UAC8_NUM_BUSES) st->master_fader_q7[ch] = uac8_decode_q7(v1, v2);
    } else if (grp == UAC8_GRP_EFFECT && ch == 0) {
        if (param == UAC8_EFX_ON) st->efx_on = v1 ? 1 : 0;
        else if (param == UAC8_EFX_TYPE && v1 < 8) st->efx_type = v1;
    } else if (grp == UAC8_GRP_SYSTEM && ch == 0) {
        if (param == UAC8_SYS_SAMPLERATE) { int hw = read_alsa_hw_sr(&g_app); if (hw >= 0) { st->sample_rate = (uint8_t)hw; g_app.alsa_sr_seen = true; } else if (v1 >= 1 && v1 <= 6) st->sample_rate = (uint8_t)(v1 - 1); else if (v1 == 0) st->sample_rate = 0; }
        else if (param == UAC8_SYS_CLOCK && v1 < 4) st->clock_src = v1;
    } else if (grp == UAC8_GRP_GLOBAL && ch == 0) { if (param == UAC8_GLB_POWER_MGMT) st->power_mgmt = v1 ? 1 : 0;
        else if (param == UAC8_GLB_PHONE2_SRC && v1 < 5) st->phones2_src = v1;
        else if (param == UAC8_GLB_UPSAMPLING) st->upsampling = v1 ? 1 : 0;
    }
}

static void sync_ui_from_state(app_ctx_t *app);

static gboolean idle_sync_cb(gpointer data)
{
    app_ctx_t *app = (app_ctx_t *)data;
    pthread_mutex_lock(&app->lock);
    bool busy = (app->tx_count > 0);
    pthread_mutex_unlock(&app->lock);
    if (!busy) sync_ui_from_state(app);
    return G_SOURCE_REMOVE;
}

static void *midi_rx_worker(void *arg)
{
    app_ctx_t *app = (app_ctx_t *)arg;
    uint8_t rbuf[512], sbuf[16384];
    size_t slen = 0;
    bool in_sx = false;

    while (app->running) {
        if (!app->connected || !app->midi_in) { usleep(50000); continue; }
        ssize_t n = snd_rawmidi_read(app->midi_in, rbuf, sizeof(rbuf));
        if (n < 0) { usleep(n == -EAGAIN ? 2000 : 10000); continue; }
        for (ssize_t i = 0; i < n; i++) {
            uint8_t b = rbuf[i];
            if (b == 0xF0) { in_sx = true; slen = 0; sbuf[slen++] = b; }
            else if (b == 0xF7 && in_sx) {
                if (slen < sizeof(sbuf)) {
                    sbuf[slen++] = b;
                    if (slen >= 7 && sbuf[1] == 0x52 && sbuf[2] == 0x00 && sbuf[3] == 0x6C) {
                        uint8_t cmd = sbuf[4];
                        if (cmd == UAC8_CMD_METER && slen >= 5 + UAC8_METER_BYTES + 1) {
                            pthread_mutex_lock(&app->lock);
                            for (int k = 0; k < UAC8_METER_BYTES; k++) {
                                uint8_t v = sbuf[5 + k];
                                uint8_t seg = scale_meter_seg(v);
                                app->st.meter_raw[k] = v;
                                if (seg >= 8) {
                                    app->meter_over[k] = true;
                                    if (k < 8) app->st.clip_latched[k] = true;
                                } else if (seg >= app->meter_hold[k]) {
                                    app->meter_hold[k] = seg;
                                    app->meter_hold_ttl[k] = 28;
                                }
                            }
                            pthread_mutex_unlock(&app->lock);
                        } else if (cmd == UAC8_CMD_PARAM && slen >= 11) {
                            pthread_mutex_lock(&app->lock);
                            apply_record(&app->st, sbuf[5], sbuf[6], sbuf[7], sbuf[8], sbuf[9]);
                            pthread_mutex_unlock(&app->lock);
                            g_idle_add(idle_sync_cb, app);
                        } else if (cmd == UAC8_CMD_DUMP_DATA && slen > 100) {
                            pthread_mutex_lock(&app->lock);
                            for (size_t off = 7; off + 5 <= slen - 1; off += 5)
                                apply_record(&app->st, sbuf[off], sbuf[off+1], sbuf[off+2], sbuf[off+3], sbuf[off+4]);
                            pthread_mutex_unlock(&app->lock);
                            g_idle_add(idle_sync_cb, app);
                        }
                    }
                }
                in_sx = false; slen = 0;
            } else if (in_sx && !(b & 0x80) && slen < sizeof(sbuf)) {
                sbuf[slen++] = b;
            }
        }
    }
    return NULL;
}

static gboolean on_meter_tick(gpointer data)
{
    app_ctx_t *app = (app_ctx_t *)data;
    if (!app->running) return G_SOURCE_REMOVE;

    pthread_mutex_lock(&app->lock);
    app->decay_div++;
    for (int k = 0; k < UAC8_METER_BYTES; k++) {
        uint8_t cur = scale_meter_seg(app->st.meter_raw[k]);
        if (app->meter_hold[k] > cur) {
            if (app->meter_hold_ttl[k] > 0) app->meter_hold_ttl[k]--;
            else if ((app->decay_div & 3) == 0) app->meter_hold[k]--;
        } else if (cur < 8) {
            app->meter_hold[k] = cur;
        }
    }
    pthread_mutex_unlock(&app->lock);

    for (int i = 0; i < UAC8_NUM_IN_STRIPS; i++) {
        if (gtk_widget_get_visible(app->in_meter[i]))
            gtk_gl_area_queue_render(GTK_GL_AREA(app->in_meter[i]));
        if (i < 8)
            gtk_gl_area_queue_render(GTK_GL_AREA(app->clip_led[i]));
    }
    for (int p = 0; p < UAC8_NUM_DAW_PAIRS; p++) {
        if (gtk_widget_get_visible(app->daw_meter[p]))
            gtk_gl_area_queue_render(GTK_GL_AREA(app->daw_meter[p]));
    }
    gtk_gl_area_queue_render(GTK_GL_AREA(app->master_meter));
    if ((app->decay_div & 3) == 0) {
        int hw_sr = read_alsa_hw_sr(app);
        if (hw_sr >= 0) { app->alsa_sr_seen = true;
            bool sr_chg = false;
            pthread_mutex_lock(&app->lock);
            if (app->st.sample_rate != (uint8_t)hw_sr) { app->st.sample_rate = (uint8_t)hw_sr; sr_chg = true; }
            pthread_mutex_unlock(&app->lock);
            if (sr_chg) sync_ui_from_state(app);
        }
    }
    return G_SOURCE_CONTINUE;
}

/* --- State management / Presets --- */
static void push_full_state_to_hw(app_ctx_t *app)
{
    pthread_mutex_lock(&app->lock);
    uac8_state_t st = app->st;
    pthread_mutex_unlock(&app->lock);

    send_uac8_param(app, UAC8_GRP_INPUT, 0, UAC8_IN_48V, st.phantom48v[0], 0);
    send_uac8_param(app, UAC8_GRP_INPUT, 1, UAC8_IN_48V, st.phantom48v[1], 0);
    send_uac8_param(app, UAC8_GRP_INPUT, 0, UAC8_IN_HIZ, st.hiz[0], 0);
    send_uac8_param(app, UAC8_GRP_INPUT, 1, UAC8_IN_HIZ, st.hiz[1], 0);
    send_uac8_param(app, UAC8_GRP_INPUT, 0, UAC8_IN_PAD, st.pad, 0);
    for (int i = 0; i < 8; i++) {
        send_uac8_param(app, UAC8_GRP_INPUT, (uint8_t)i, UAC8_IN_GAIN, st.gain[i], 0);
        send_uac8_param(app, UAC8_GRP_INPUT, (uint8_t)i, UAC8_IN_LOCUT, st.locut[i], 0);
        send_uac8_param(app, UAC8_GRP_INPUT, (uint8_t)i, UAC8_IN_LINK, st.auto_link[i], 0);
    }
    for (int i = 0; i < UAC8_NUM_HW_CH; i++) {
        send_uac8_param(app, UAC8_GRP_INPUT, (uint8_t)i, UAC8_IN_PHASE, st.phase[i], 0);
        send_uac8_q7(app, UAC8_GRP_MIX_IN_BASE, (uint8_t)i, UAC8_MIX_EFX_SEND, st.efx_send_q7[i]);
    }
    for (int i = 0; i < UAC8_NUM_DAW_CH; i++) {
        send_uac8_param(app, UAC8_GRP_MIX_DAW_BASE, (uint8_t)i, UAC8_DAW_PHASE, st.daw_phase[i], 0);
        send_uac8_q7(app, UAC8_GRP_MIX_DAW_BASE, (uint8_t)i, UAC8_MIX_EFX_SEND, st.daw_efx_send_q7[i]);
    }
    send_uac8_param(app, UAC8_GRP_EFFECT, 0, UAC8_EFX_ON, st.efx_on, 0);
    send_uac8_param(app, UAC8_GRP_EFFECT, 0, UAC8_EFX_TYPE, st.efx_type, 0);
    send_uac8_param(app, UAC8_GRP_GLOBAL, 0, UAC8_GLB_PHONE2_SRC, st.phones2_src, 0);
    send_uac8_param(app, UAC8_GRP_MASTER, 0, UAC8_MST_LOOPBACK, st.loopback ? 1 : 0, 0);

    for (int b = 0; b < UAC8_NUM_BUSES; b++) {
        send_uac8_param(app, UAC8_GRP_MASTER, (uint8_t)b, UAC8_MST_MUTE, st.master_mute[b], 0);
        send_uac8_param(app, UAC8_GRP_MASTER, (uint8_t)b, UAC8_MST_EFX_RET_MUTE, 0, 0);
        send_uac8_q7(app, UAC8_GRP_MASTER, (uint8_t)b, UAC8_MST_EFX_RET, st.efx_return_q7[b]);
        send_uac8_q7(app, UAC8_GRP_MASTER, (uint8_t)b, UAC8_MST_FADER, st.master_fader_q7[b]);
        for (int i = 0; i < UAC8_NUM_HW_CH; i++) {
            uac8_strip_t s = st.bus_in[b][i];
            send_uac8_param(app, (uint8_t)(UAC8_GRP_MIX_IN_BASE + b), (uint8_t)i, UAC8_MIX_MUTE, s.mute, 0);
            send_uac8_param(app, (uint8_t)(UAC8_GRP_MIX_IN_BASE + b), (uint8_t)i, UAC8_MIX_SOLO, s.solo, 0);
            send_uac8_param(app, (uint8_t)(UAC8_GRP_MIX_IN_BASE + b), (uint8_t)i, UAC8_MIX_PAN, s.pan, 0);
            send_uac8_q7(app, (uint8_t)(UAC8_GRP_MIX_IN_BASE + b), (uint8_t)i, UAC8_MIX_FADER, s.fader_q7);
        }
        for (int i = 0; i < UAC8_NUM_DAW_CH; i++) {
            uac8_strip_t s = st.bus_daw[b][i];
            send_uac8_param(app, (uint8_t)(UAC8_GRP_MIX_DAW_BASE + b), (uint8_t)i, UAC8_MIX_MUTE, s.mute, 0);
            send_uac8_param(app, (uint8_t)(UAC8_GRP_MIX_DAW_BASE + b), (uint8_t)i, UAC8_MIX_SOLO, s.solo, 0);
            send_uac8_param(app, (uint8_t)(UAC8_GRP_MIX_DAW_BASE + b), (uint8_t)i, UAC8_MIX_PAN, s.pan, 0);
            send_uac8_q7(app, (uint8_t)(UAC8_GRP_MIX_DAW_BASE + b), (uint8_t)i, UAC8_MIX_FADER, s.fader_q7);
        }
    }
}

static bool save_state_file(const char *path, const uac8_state_t *st)
{
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;
    uint32_t m = PRESET_MAGIC;
    bool ok = (fwrite(&m, 4, 1, fp) == 1 && fwrite(st, sizeof(*st), 1, fp) == 1);
    fclose(fp);
    return ok;
}

static bool load_state_file(const char *path, uac8_state_t *out_st)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;
    uint32_t m = 0; uac8_state_t tmp;
    bool ok = (fread(&m, 4, 1, fp) == 1 && m == PRESET_MAGIC && fread(&tmp, sizeof(tmp), 1, fp) == 1);
    fclose(fp);
    if (ok) {
        tmp.sample_rate = out_st->sample_rate;
        tmp.clock_src   = out_st->clock_src;
        tmp.power_mgmt  = out_st->power_mgmt;
        tmp.upsampling  = out_st->upsampling;
        memset(tmp.meter_raw, 0, sizeof(tmp.meter_raw));
        memset(tmp.meter_peak, 0, sizeof(tmp.meter_peak));
        *out_st = tmp;
    }
    return ok;
}

static void init_default_state(uac8_state_t *st)
{
    uint8_t sr = st->sample_rate, clk = st->clock_src, pm = st->power_mgmt, ups = st->upsampling;
    memset(st, 0, sizeof(*st));
    st->sample_rate = sr; st->clock_src = clk; st->power_mgmt = pm; st->upsampling = ups;
    st->efx_on = 1;
    for (int i = 0; i < UAC8_NUM_HW_CH; i++) st->efx_send_q7[i] = UAC8_Q7_INF;
    for (int i = 0; i < UAC8_NUM_DAW_CH; i++) st->daw_efx_send_q7[i] = UAC8_Q7_INF;
    for (int b = 0; b < UAC8_NUM_BUSES; b++) {
        st->master_fader_q7[b] = UAC8_Q7_ZERO_DB;
        st->efx_return_q7[b] = UAC8_Q7_INF;
        for (int i = 0; i < UAC8_NUM_HW_CH; i++) st->bus_in[b][i] = (uac8_strip_t){ 0, 0, 50, UAC8_Q7_INF };
        for (int d = 0; d < UAC8_NUM_DAW_CH; d++) st->bus_daw[b][d] = (uac8_strip_t){ 0, 0, 50, (d < 2) ? UAC8_Q7_ZERO_DB : UAC8_Q7_INF };
    }
}

static void get_preset_path(int slot, char *buf, size_t n)
{
    const char *home = getenv("HOME");
    if (!home) home = "/tmp";
    char dir[480];
    snprintf(dir, sizeof(dir), "%s/.config/uac8-mixefx", home);
    mkdir(dir, 0755);
    snprintf(buf, n, "%s/memory_%d.uac8", dir, slot + 1);
}

/* Disable ADAT5-8 at 88.2/96kHz, ADAT3-8 at 176.4/192kHz */
static void update_visibility(app_ctx_t *app)
{
    pthread_mutex_lock(&app->lock);
    uint8_t sr = app->st.sample_rate;
    pthread_mutex_unlock(&app->lock);

    int max_adat = (sr >= 4) ? 2 : ((sr >= 2) ? 4 : 8);
    int max_daw_pairs = (sr >= 4) ? 7 : ((sr >= 2) ? 8 : 10);

    for (int s = 8; s < UAC8_NUM_IN_STRIPS; s++) {
        if (app->in_top_cols[s]) gtk_widget_set_visible(app->in_top_cols[s], app->show_digital);
        gtk_widget_set_visible(app->mix_in_cols[s], app->show_digital);
        gtk_widget_set_visible(app->in_flow_lbl[s], app->show_digital);
        if (s >= 9) {
            bool adat_ok = ((s - 9) < max_adat);
            if (app->in_top_cols[s]) gtk_widget_set_sensitive(app->in_top_cols[s], adat_ok);
            gtk_widget_set_sensitive(app->mix_in_cols[s], adat_ok);
            gtk_widget_set_sensitive(app->in_flow_lbl[s], adat_ok);
        }
    }
    for (int p = 1; p < UAC8_NUM_DAW_PAIRS; p++) {
        gtk_widget_set_visible(app->daw_top_cols[p], app->show_daw_ext);
        gtk_widget_set_visible(app->mix_daw_cols[p], app->show_daw_ext);
        gtk_widget_set_visible(app->daw_flow_lbl[p], app->show_daw_ext);
        bool daw_ok = (p < max_daw_pairs);
        gtk_widget_set_sensitive(app->daw_top_cols[p], daw_ok);
        gtk_widget_set_sensitive(app->mix_daw_cols[p], daw_ok);
        gtk_widget_set_sensitive(app->daw_flow_lbl[p], daw_ok);
    }
    for (int b = 6; b < UAC8_NUM_BUSES; b++) {
        int adat_pair_end = (b - 6 + 1) * 2;
        gtk_widget_set_sensitive(app->bus_tab_btn[b], adat_pair_end <= max_adat);
    }
    if (app->upsampling_btn) gtk_widget_set_sensitive(app->upsampling_btn, sr < 2);
    if (app->mi_upsampling) gtk_widget_set_sensitive(app->mi_upsampling, sr < 2);
    if (app->dig_exp_btn)
        gtk_button_set_label(GTK_BUTTON(app->dig_exp_btn), app->show_digital ? "DIGITAL ◀" : "DIGITAL ▶");
    if (app->daw_exp_btn)
        gtk_button_set_label(GTK_BUTTON(app->daw_exp_btn), app->show_daw_ext ? "DAW3-20 ◀" : "DAW3-20 ▶");
}

static void format_bus_hdr(const uac8_state_t *st, int bus, bool with_mix, char *buf, size_t n)
{
    bool p1 = (bus == 0);
    bool p2 = (bus < 5 && st->phones2_src == bus);
    const char *sfx = with_mix ? " MIXER" : "";
    if (p1 && p2) snprintf(buf, n, "%s & PHONES 1/2%s", BUS_NAMES[bus], sfx);
    else if (p1)  snprintf(buf, n, "%s & PHONES 1%s", BUS_NAMES[bus], sfx);
    else if (p2)  snprintf(buf, n, "%s & PHONES 2%s", BUS_NAMES[bus], sfx);
    else          snprintf(buf, n, "%s%s", BUS_NAMES[bus], sfx);
}

static void sync_ui_from_state(app_ctx_t *app)
{
    char buf[64];
    app->updating_ui = true;

    pthread_mutex_lock(&app->lock);
    uac8_state_t st = app->st;
    int bus = app->active_bus;
    bool conn = app->connected;
    int max_adat_sr = (st.sample_rate >= 4) ? 2 : ((st.sample_rate >= 2) ? 4 : 8);
    if (bus >= 6 && (bus - 6 + 1) * 2 > max_adat_sr) { bus = 0; app->active_bus = 0; }
    pthread_mutex_unlock(&app->lock);

    gtk_label_set_text(GTK_LABEL(app->status_lbl), conn ? "● ONLINE" : "○ OFFLINE");
    snprintf(buf, sizeof(buf), "[ %s | CLK: %s ]",
             SR_NAMES[st.sample_rate < 6 ? st.sample_rate : 0],
             CLK_NAMES[st.clock_src < 4 ? st.clock_src : 0]);

    for (int i = 0; i < 8; i++) {
        gl_knob_set_val(app->gain_knob[i], st.gain[i]);
        snprintf(buf, sizeof(buf), "%d", st.gain[i]);
        gtk_label_set_text(GTK_LABEL(app->gain_lbl[i]), buf);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app->auto_btn[i]), st.auto_link[i] != 0);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app->locut_btn[i]), st.locut[i] != 0);
    }
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app->hiz_btn[0]), st.hiz[0] != 0);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app->hiz_btn[1]), st.hiz[1] != 0);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app->phantom_btn[0]), st.phantom48v[0] != 0);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app->phantom_btn[1]), st.phantom48v[1] != 0);
    for (int i = 0; i < 3; i++) gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app->pad_btn[i]), st.pad == i);

    for (int s = 0; s < UAC8_NUM_IN_STRIPS; s++) {
        int hw = strip_to_hw_ch(s);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app->in_phase_btn[s]), st.phase[hw] != 0);
        gl_knob_set_val(app->in_efx_knob[s], q7_to_pos(st.efx_send_q7[hw]));
        fmt_q7(st.efx_send_q7[hw], buf, sizeof(buf));
        gtk_label_set_text(GTK_LABEL(app->in_efx_lbl[s]), buf);
    }

    for (int i = 0; i < 6; i++) gtk_gl_area_queue_render(GTK_GL_AREA(app->sr_dot[i]));
    for (int i = 0; i < 4; i++) {
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app->clk_btn[i]), st.clock_src == i);
        gtk_gl_area_queue_render(GTK_GL_AREA(app->clk_led[i]));
    }
    if (app->laptop_gl) gtk_gl_area_queue_render(GTK_GL_AREA(app->laptop_gl));
    if (app->loopback_btn) {
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app->loopback_btn), st.loopback != 0);
        gtk_widget_set_sensitive(app->loopback_btn, bus == 0);
    }
    if (app->pwr_mgmt_btn)
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app->pwr_mgmt_btn), st.power_mgmt != 0);
    if (app->mi_pwr_mgmt)
        gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(app->mi_pwr_mgmt), st.power_mgmt != 0);
    bool ups_ok = (st.sample_rate < 2);
    if (app->upsampling_btn) {
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app->upsampling_btn), ups_ok && st.upsampling != 0);
        gtk_widget_set_sensitive(app->upsampling_btn, ups_ok);
    }
    if (app->mi_upsampling) {
        gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(app->mi_upsampling), ups_ok && st.upsampling != 0);
        gtk_widget_set_sensitive(app->mi_upsampling, ups_ok);
    }

    for (int p = 0; p < UAC8_NUM_DAW_PAIRS; p++) {
        int ch = p * 2;
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app->daw_phase_btn[p]), st.daw_phase[ch] != 0);
        gl_knob_set_val(app->daw_efx_knob[p], q7_to_pos(st.daw_efx_send_q7[ch]));
        fmt_q7(st.daw_efx_send_q7[ch], buf, sizeof(buf));
        gtk_label_set_text(GTK_LABEL(app->daw_efx_lbl[p]), buf);
    }

    uint8_t et = st.efx_type < 8 ? st.efx_type : 0;
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app->efx_on_btn), st.efx_on != 0);
    gl_knob_set_val(app->efx_type_knob, et);
    gtk_label_set_text(GTK_LABEL(app->efx_type_lbl), EFX_NAMES[et]);

    format_bus_hdr(&st, bus, false, buf, sizeof(buf));
    gtk_label_set_text(GTK_LABEL(app->output_hdr_lbl), buf);
    gl_knob_set_val(app->efx_ret_knob, q7_to_pos(st.efx_return_q7[bus]));
    fmt_q7(st.efx_return_q7[bus], buf, sizeof(buf));
    gtk_label_set_text(GTK_LABEL(app->efx_ret_lbl), buf);

    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app->master_mute_btn), st.master_mute[bus] != 0);
    int mpos = q7_to_pos(st.master_fader_q7[bus]);
    gl_fader_set_val(app->master_fader, mpos > 150 ? 150 : mpos);
    fmt_q7(st.master_fader_q7[bus], buf, sizeof(buf));
    gtk_label_set_text(GTK_LABEL(app->master_fader_lbl), buf);

    for (int s = 0; s < UAC8_NUM_IN_STRIPS; s++) {
        int hw = strip_to_hw_ch(s);
        uac8_strip_t stp = st.bus_in[bus][hw];
        gl_knob_set_val(app->mix_in_pan_knob[s], stp.pan);
        fmt_pan(stp.pan, buf, sizeof(buf));
        gtk_label_set_text(GTK_LABEL(app->mix_in_pan_lbl[s]), buf);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app->mix_in_mute[s]), stp.mute != 0);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app->mix_in_solo[s]), stp.solo != 0);
        gl_fader_set_val(app->mix_in_fader[s], q7_to_pos(stp.fader_q7));
        fmt_q7(stp.fader_q7, buf, sizeof(buf));
        gtk_label_set_text(GTK_LABEL(app->mix_in_fader_lbl[s]), buf);
    }

    for (int p = 0; p < UAC8_NUM_DAW_PAIRS; p++) {
        int ch = p * 2;
        uac8_strip_t stp = st.bus_daw[bus][ch];
        gl_knob_set_val(app->mix_daw_pan_knob[p], stp.pan);
        fmt_pan(stp.pan, buf, sizeof(buf));
        gtk_label_set_text(GTK_LABEL(app->mix_daw_pan_lbl[p]), buf);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app->mix_daw_mute[p]), stp.mute != 0);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app->mix_daw_solo[p]), stp.solo != 0);
        gl_fader_set_val(app->mix_daw_fader[p], q7_to_pos(stp.fader_q7));
        fmt_q7(stp.fader_q7, buf, sizeof(buf));
        gtk_label_set_text(GTK_LABEL(app->mix_daw_fader_lbl[p]), buf);
    }

    format_bus_hdr(&st, bus, true, buf, sizeof(buf));
    gtk_label_set_text(GTK_LABEL(app->mix_bus_title), buf);
    for (int b = 0; b < UAC8_NUM_BUSES; b++) gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app->bus_tab_btn[b]), b == bus);
    for (int b = 0; b < 5; b++) gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app->ph2_btn[b]), st.phones2_src == b);

    update_visibility(app);
    app->updating_ui = false;
}

/* --- Knob / Fader callbacks --- */
static void cb_in_gain(int ch, double val)
{
    uint8_t v = (uint8_t)lround(val);
    char buf[16]; snprintf(buf, sizeof(buf), "%d", v);
    gtk_label_set_text(GTK_LABEL(g_app.gain_lbl[ch]), buf);
    pthread_mutex_lock(&g_app.lock); g_app.st.gain[ch] = v; pthread_mutex_unlock(&g_app.lock);
    send_uac8_param(&g_app, UAC8_GRP_INPUT, (uint8_t)ch, UAC8_IN_GAIN, v, 0);
}

static void apply_in_efx_q7(int s, int16_t q7)
{
    int hw = strip_to_hw_ch(s);
    char buf[16]; fmt_q7(q7, buf, sizeof(buf));
    gtk_label_set_text(GTK_LABEL(g_app.in_efx_lbl[s]), buf);
    pthread_mutex_lock(&g_app.lock);
    g_app.st.efx_send_q7[hw] = q7;
    if (s == 8) g_app.st.efx_send_q7[9] = q7;
    pthread_mutex_unlock(&g_app.lock);
    send_uac8_q7(&g_app, UAC8_GRP_MIX_IN_BASE, (uint8_t)hw, UAC8_MIX_EFX_SEND, q7);
    if (s == 8) send_uac8_q7(&g_app, UAC8_GRP_MIX_IN_BASE, 9, UAC8_MIX_EFX_SEND, q7);
}
static void cb_in_efx(int s, double val) { apply_in_efx_q7(s, pos_to_q7((int)lround(val))); }

static void apply_daw_efx_q7(int p, int16_t q7)
{
    int ch = p * 2;
    char buf[16]; fmt_q7(q7, buf, sizeof(buf));
    gtk_label_set_text(GTK_LABEL(g_app.daw_efx_lbl[p]), buf);
    pthread_mutex_lock(&g_app.lock);
    g_app.st.daw_efx_send_q7[ch] = g_app.st.daw_efx_send_q7[ch + 1] = q7;
    pthread_mutex_unlock(&g_app.lock);
    send_uac8_q7(&g_app, UAC8_GRP_MIX_DAW_BASE, (uint8_t)ch, UAC8_MIX_EFX_SEND, q7);
    send_uac8_q7(&g_app, UAC8_GRP_MIX_DAW_BASE, (uint8_t)(ch + 1), UAC8_MIX_EFX_SEND, q7);
}
static void cb_daw_efx(int p, double val) { apply_daw_efx_q7(p, pos_to_q7((int)lround(val))); }

static void cb_efx_type(int id, double val)
{
    (void)id;
    uint8_t v = (uint8_t)lround(val);
    if (v > 7) v = 7;
    gtk_label_set_text(GTK_LABEL(g_app.efx_type_lbl), EFX_NAMES[v]);
    pthread_mutex_lock(&g_app.lock); g_app.st.efx_type = v; pthread_mutex_unlock(&g_app.lock);
    send_uac8_param(&g_app, UAC8_GRP_EFFECT, 0, UAC8_EFX_TYPE, v, 0);
}

static void apply_efx_ret_q7(int16_t q7)
{
    char buf[16]; fmt_q7(q7, buf, sizeof(buf));
    gtk_label_set_text(GTK_LABEL(g_app.efx_ret_lbl), buf);
    pthread_mutex_lock(&g_app.lock);
    int b = g_app.active_bus;
    g_app.st.efx_return_q7[b] = q7;
    pthread_mutex_unlock(&g_app.lock);
    send_uac8_q7(&g_app, UAC8_GRP_MASTER, (uint8_t)b, UAC8_MST_EFX_RET, q7);
}
static void cb_efx_ret(int id, double val) { (void)id; apply_efx_ret_q7(pos_to_q7((int)lround(val))); }

static void cb_mix_in_pan(int s, double val)
{
    int hw = strip_to_hw_ch(s);
    uint8_t v = (uint8_t)lround(val);
    char buf[16]; fmt_pan(v, buf, sizeof(buf));
    gtk_label_set_text(GTK_LABEL(g_app.mix_in_pan_lbl[s]), buf);
    pthread_mutex_lock(&g_app.lock);
    int b = g_app.active_bus;
    g_app.st.bus_in[b][hw].pan = v;
    if (s == 8) g_app.st.bus_in[b][9].pan = v;
    pthread_mutex_unlock(&g_app.lock);
    send_uac8_param(&g_app, (uint8_t)(UAC8_GRP_MIX_IN_BASE + b), (uint8_t)hw, UAC8_MIX_PAN, v, 0);
    if (s == 8) send_uac8_param(&g_app, (uint8_t)(UAC8_GRP_MIX_IN_BASE + b), 9, UAC8_MIX_PAN, v, 0);
}

static void cb_mix_daw_pan(int p, double val)
{
    int ch = p * 2;
    uint8_t v = (uint8_t)lround(val);
    char buf[16]; fmt_pan(v, buf, sizeof(buf));
    gtk_label_set_text(GTK_LABEL(g_app.mix_daw_pan_lbl[p]), buf);
    pthread_mutex_lock(&g_app.lock);
    int b = g_app.active_bus;
    g_app.st.bus_daw[b][ch].pan = g_app.st.bus_daw[b][ch + 1].pan = v;
    pthread_mutex_unlock(&g_app.lock);
    send_uac8_param(&g_app, (uint8_t)(UAC8_GRP_MIX_DAW_BASE + b), (uint8_t)ch, UAC8_MIX_PAN, v, 0);
    send_uac8_param(&g_app, (uint8_t)(UAC8_GRP_MIX_DAW_BASE + b), (uint8_t)(ch + 1), UAC8_MIX_PAN, v, 0);
}

static void apply_mix_in_fader_q7(int s, int16_t q7)
{
    int hw = strip_to_hw_ch(s);
    char buf[16]; fmt_q7(q7, buf, sizeof(buf));
    gtk_label_set_text(GTK_LABEL(g_app.mix_in_fader_lbl[s]), buf);
    pthread_mutex_lock(&g_app.lock);
    int b = g_app.active_bus;
    g_app.st.bus_in[b][hw].fader_q7 = q7;
    if (s == 8) g_app.st.bus_in[b][9].fader_q7 = q7;
    pthread_mutex_unlock(&g_app.lock);
    send_uac8_q7(&g_app, (uint8_t)(UAC8_GRP_MIX_IN_BASE + b), (uint8_t)hw, UAC8_MIX_FADER, q7);
    if (s == 8) send_uac8_q7(&g_app, (uint8_t)(UAC8_GRP_MIX_IN_BASE + b), 9, UAC8_MIX_FADER, q7);
}
static void cb_mix_in_fader(int s, int pos) { apply_mix_in_fader_q7(s, pos_to_q7(pos)); }

static void apply_mix_daw_fader_q7(int p, int16_t q7)
{
    int ch = p * 2;
    char buf[16]; fmt_q7(q7, buf, sizeof(buf));
    gtk_label_set_text(GTK_LABEL(g_app.mix_daw_fader_lbl[p]), buf);
    pthread_mutex_lock(&g_app.lock);
    int b = g_app.active_bus;
    g_app.st.bus_daw[b][ch].fader_q7 = g_app.st.bus_daw[b][ch + 1].fader_q7 = q7;
    pthread_mutex_unlock(&g_app.lock);
    send_uac8_q7(&g_app, (uint8_t)(UAC8_GRP_MIX_DAW_BASE + b), (uint8_t)ch, UAC8_MIX_FADER, q7);
    send_uac8_q7(&g_app, (uint8_t)(UAC8_GRP_MIX_DAW_BASE + b), (uint8_t)(ch + 1), UAC8_MIX_FADER, q7);
}
static void cb_mix_daw_fader(int p, int pos) { apply_mix_daw_fader_q7(p, pos_to_q7(pos)); }

static void apply_master_fader_q7(int16_t q7)
{
    if (q7 > UAC8_Q7_ZERO_DB) q7 = UAC8_Q7_ZERO_DB;
    char buf[16]; fmt_q7(q7, buf, sizeof(buf));
    gtk_label_set_text(GTK_LABEL(g_app.master_fader_lbl), buf);
    pthread_mutex_lock(&g_app.lock);
    int b = g_app.active_bus;
    g_app.st.master_fader_q7[b] = q7;
    pthread_mutex_unlock(&g_app.lock);
    send_uac8_q7(&g_app, UAC8_GRP_MASTER, (uint8_t)b, UAC8_MST_FADER, q7);
}
static void cb_master_fader(int id, int pos) { (void)id; apply_master_fader_q7(pos_to_q7(pos)); }

/* --- Direct numeric input on click --- */
static void on_entry_activate(GtkEntry *e, gpointer d)
{
    (void)e;
    gtk_dialog_response(GTK_DIALOG(d), GTK_RESPONSE_ACCEPT);
}

static gboolean on_readout_clicked(GtkWidget *w, GdkEventButton *ev, gpointer d)
{
    (void)w;
    if (ev->button != 1 || !gtk_widget_is_sensitive(w)) return FALSE;
    readout_edit_t *ed = (readout_edit_t *)d;

    GtkWidget *dlg = gtk_dialog_new_with_buttons("Enter Value", GTK_WINDOW(g_app.window),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        "Cancel", GTK_RESPONSE_CANCEL, "OK", GTK_RESPONSE_ACCEPT, NULL);
    GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
    GtkWidget *entry = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(entry), gtk_label_get_text(GTK_LABEL(ed->lbl)));
    g_signal_connect(entry, "activate", G_CALLBACK(on_entry_activate), dlg);
    gtk_container_set_border_width(GTK_CONTAINER(box), 6);
    gtk_container_add(GTK_CONTAINER(box), entry);
    gtk_widget_show_all(dlg);
    gtk_widget_grab_focus(entry);

    if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
        const char *txt = gtk_entry_get_text(GTK_ENTRY(entry));
        g_app.updating_ui = true;
        switch (ed->kind) {
            case EDIT_GAIN: {
                int v = atoi(txt);
                v = v < 0 ? 0 : (v > 60 ? 60 : v);
                gl_knob_set_val(g_app.gain_knob[ed->idx], v);
                cb_in_gain(ed->idx, v);
                break;
            }
            case EDIT_IN_EFX: {
                int16_t q7 = parse_db_to_q7(txt, UAC8_Q7_MAX_DB);
                gl_knob_set_val(g_app.in_efx_knob[ed->idx], q7_to_pos(q7));
                apply_in_efx_q7(ed->idx, q7);
                break;
            }
            case EDIT_DAW_EFX: {
                int16_t q7 = parse_db_to_q7(txt, UAC8_Q7_MAX_DB);
                gl_knob_set_val(g_app.daw_efx_knob[ed->idx], q7_to_pos(q7));
                apply_daw_efx_q7(ed->idx, q7);
                break;
            }
            case EDIT_EFX_RET: {
                int16_t q7 = parse_db_to_q7(txt, UAC8_Q7_MAX_DB);
                gl_knob_set_val(g_app.efx_ret_knob, q7_to_pos(q7));
                apply_efx_ret_q7(q7);
                break;
            }
            case EDIT_IN_PAN: {
                uint8_t p = parse_pan_str(txt);
                gl_knob_set_val(g_app.mix_in_pan_knob[ed->idx], p);
                cb_mix_in_pan(ed->idx, p);
                break;
            }
            case EDIT_DAW_PAN: {
                uint8_t p = parse_pan_str(txt);
                gl_knob_set_val(g_app.mix_daw_pan_knob[ed->idx], p);
                cb_mix_daw_pan(ed->idx, p);
                break;
            }
            case EDIT_IN_FADER: {
                int16_t q7 = parse_db_to_q7(txt, UAC8_Q7_MAX_DB);
                gl_fader_set_val(g_app.mix_in_fader[ed->idx], q7_to_pos(q7));
                apply_mix_in_fader_q7(ed->idx, q7);
                break;
            }
            case EDIT_DAW_FADER: {
                int16_t q7 = parse_db_to_q7(txt, UAC8_Q7_MAX_DB);
                gl_fader_set_val(g_app.mix_daw_fader[ed->idx], q7_to_pos(q7));
                apply_mix_daw_fader_q7(ed->idx, q7);
                break;
            }
            case EDIT_MST_FADER: {
                int16_t q7 = parse_db_to_q7(txt, UAC8_Q7_ZERO_DB);
                gl_fader_set_val(g_app.master_fader, q7_to_pos(q7));
                apply_master_fader_q7(q7);
                break;
            }
        }
        g_app.updating_ui = false;
    }
    gtk_widget_destroy(dlg);
    return TRUE;
}

static GtkWidget *mk_editable_readout(const char *init_txt, edit_kind_t kind, int idx, GtkWidget **out_lbl)
{
    GtkWidget *eb = gtk_event_box_new();
    GtkWidget *lbl = gtk_label_new(init_txt);
    gtk_style_context_add_class(gtk_widget_get_style_context(lbl), "readout");
    gtk_container_add(GTK_CONTAINER(eb), lbl);

    readout_edit_t *ed = g_new0(readout_edit_t, 1);
    *ed = (readout_edit_t){ kind, idx, lbl };
    g_object_set_data_full(G_OBJECT(eb), "rd_edit", ed, g_free);
    g_signal_connect(eb, "button-press-event", G_CALLBACK(on_readout_clicked), ed);
    *out_lbl = lbl;
    return eb;
}

/* --- Button / Toggle callbacks --- */
static gboolean idle_fit_window(gpointer d) { (void)d; if (g_app.window) { gtk_window_set_resizable(GTK_WINDOW(g_app.window), FALSE);
    gtk_window_resize(GTK_WINDOW(g_app.window), 1, 1); gtk_widget_queue_draw(g_app.window); } return G_SOURCE_REMOVE; }

static void on_digital_toggled(GtkToggleButton *b, gpointer d)
{
    (void)d;
    g_app.show_digital = gtk_toggle_button_get_active(b);
    update_visibility(&g_app);
    g_idle_add(idle_fit_window, NULL);
}

static void on_daw_ext_toggled(GtkToggleButton *b, gpointer d)
{
    (void)d;
    g_app.show_daw_ext = gtk_toggle_button_get_active(b);
    update_visibility(&g_app);
    g_idle_add(idle_fit_window, NULL);
}

static void on_auto_toggled(GtkToggleButton *b, gpointer d)
{
    if (g_app.updating_ui) return;
    int ch = GPOINTER_TO_INT(d); uint8_t v = gtk_toggle_button_get_active(b) ? 1 : 0;
    pthread_mutex_lock(&g_app.lock); g_app.st.auto_link[ch] = v; pthread_mutex_unlock(&g_app.lock);
    send_uac8_param(&g_app, UAC8_GRP_INPUT, (uint8_t)ch, UAC8_IN_LINK, v, 0);
}

static void on_hiz_toggled(GtkToggleButton *b, gpointer d)
{
    if (g_app.updating_ui) return;
    int ch = GPOINTER_TO_INT(d); uint8_t v = gtk_toggle_button_get_active(b) ? 1 : 0;
    pthread_mutex_lock(&g_app.lock); g_app.st.hiz[ch] = v; pthread_mutex_unlock(&g_app.lock);
    send_uac8_param(&g_app, UAC8_GRP_INPUT, (uint8_t)ch, UAC8_IN_HIZ, v, 0);
}

static void on_phantom_toggled(GtkToggleButton *b, gpointer d)
{
    if (g_app.updating_ui) return;
    int blk = GPOINTER_TO_INT(d); uint8_t v = gtk_toggle_button_get_active(b) ? 1 : 0;
    pthread_mutex_lock(&g_app.lock); g_app.st.phantom48v[blk] = v; pthread_mutex_unlock(&g_app.lock);
    send_uac8_param(&g_app, UAC8_GRP_INPUT, (uint8_t)blk, UAC8_IN_48V, v, 0);
}

static void on_pad_toggled(GtkToggleButton *b, gpointer d)
{
    if (g_app.updating_ui) return;
    int idx = GPOINTER_TO_INT(d);
    if (!gtk_toggle_button_get_active(b)) { sync_ui_from_state(&g_app); return; }
    pthread_mutex_lock(&g_app.lock); g_app.st.pad = (uint8_t)idx; pthread_mutex_unlock(&g_app.lock);
    send_uac8_param(&g_app, UAC8_GRP_INPUT, 0, UAC8_IN_PAD, (uint8_t)idx, 0);
    sync_ui_from_state(&g_app);
}

static void on_locut_toggled(GtkToggleButton *b, gpointer d)
{
    if (g_app.updating_ui) return;
    int ch = GPOINTER_TO_INT(d); uint8_t v = gtk_toggle_button_get_active(b) ? 1 : 0;
    pthread_mutex_lock(&g_app.lock); g_app.st.locut[ch] = v; pthread_mutex_unlock(&g_app.lock);
    send_uac8_param(&g_app, UAC8_GRP_INPUT, (uint8_t)ch, UAC8_IN_LOCUT, v, 0);
}

static void on_in_phase_toggled(GtkToggleButton *b, gpointer d)
{
    if (g_app.updating_ui) return;
    int s = GPOINTER_TO_INT(d), hw = strip_to_hw_ch(s);
    uint8_t v = gtk_toggle_button_get_active(b) ? 1 : 0;
    pthread_mutex_lock(&g_app.lock);
    g_app.st.phase[hw] = v;
    if (s == 8) g_app.st.phase[9] = v;
    pthread_mutex_unlock(&g_app.lock);
    send_uac8_param(&g_app, UAC8_GRP_INPUT, (uint8_t)hw, UAC8_IN_PHASE, v, 0);
    if (s == 8) send_uac8_param(&g_app, UAC8_GRP_INPUT, 9, UAC8_IN_PHASE, v, 0);
}

static void on_daw_phase_toggled(GtkToggleButton *b, gpointer d)
{
    if (g_app.updating_ui) return;
    int p = GPOINTER_TO_INT(d), ch = p * 2;
    uint8_t v = gtk_toggle_button_get_active(b) ? 1 : 0;
    pthread_mutex_lock(&g_app.lock);
    g_app.st.daw_phase[ch] = g_app.st.daw_phase[ch + 1] = v;
    pthread_mutex_unlock(&g_app.lock);
    send_uac8_param(&g_app, UAC8_GRP_MIX_DAW_BASE, (uint8_t)ch, UAC8_DAW_PHASE, v, 0);
    send_uac8_param(&g_app, UAC8_GRP_MIX_DAW_BASE, (uint8_t)(ch + 1), UAC8_DAW_PHASE, v, 0);
}

static gboolean clk_verify_timeout_cb(gpointer d)
{
    uint8_t req_clk = (uint8_t)GPOINTER_TO_INT(d);
    pthread_mutex_lock(&g_app.lock);
    bool revert = (g_app.st.clock_src == req_clk && req_clk != 0);
    if (revert) g_app.st.clock_src = 0;
    pthread_mutex_unlock(&g_app.lock);
    if (revert) {
        send_uac8_param(&g_app, UAC8_GRP_SYSTEM, 0, UAC8_SYS_CLOCK, 0, 0);
        sync_ui_from_state(&g_app);
    }
    return G_SOURCE_REMOVE;
}

static void on_clk_toggled(GtkToggleButton *b, gpointer d)
{
    if (g_app.updating_ui) return;
    int idx = GPOINTER_TO_INT(d);
    if (!gtk_toggle_button_get_active(b)) { sync_ui_from_state(&g_app); return; }
    pthread_mutex_lock(&g_app.lock); g_app.st.clock_src = (uint8_t)idx; pthread_mutex_unlock(&g_app.lock);
    send_uac8_param(&g_app, UAC8_GRP_SYSTEM, 0, UAC8_SYS_CLOCK, (uint8_t)idx, 0);
    sync_ui_from_state(&g_app);
    if (idx != 0) g_timeout_add(350, clk_verify_timeout_cb, GINT_TO_POINTER(idx));
}


static void set_pwr_mgmt_state(uint8_t v)
{
    pthread_mutex_lock(&g_app.lock); g_app.st.power_mgmt = v ? 1 : 0; pthread_mutex_unlock(&g_app.lock);
    send_uac8_param(&g_app, UAC8_GRP_GLOBAL, 0, UAC8_GLB_POWER_MGMT, v ? 1 : 0, 0);
    sync_ui_from_state(&g_app);
}

static void on_loopback_toggled(GtkToggleButton *b, gpointer d)
{
    (void)d;
    if (g_app.updating_ui) return;
    uint8_t v = gtk_toggle_button_get_active(b) ? 1 : 0;
    pthread_mutex_lock(&g_app.lock); g_app.st.loopback = v; pthread_mutex_unlock(&g_app.lock);
    send_uac8_param(&g_app, UAC8_GRP_MASTER, 0, UAC8_MST_LOOPBACK, v, 0);
    sync_ui_from_state(&g_app);
}

static void on_pwr_mgmt_toggled(GtkToggleButton *b, gpointer d)
{
    (void)d;
    if (g_app.updating_ui) return;
    set_pwr_mgmt_state(gtk_toggle_button_get_active(b) ? 1 : 0);
}

static void on_menu_pwr_mgmt_toggled(GtkCheckMenuItem *mi, gpointer d)
{
    (void)d;
    if (g_app.updating_ui) return;
    set_pwr_mgmt_state(gtk_check_menu_item_get_active(mi) ? 1 : 0);
}

static void set_upsampling_state(uint8_t v)
{
    pthread_mutex_lock(&g_app.lock);
    if (g_app.st.sample_rate >= 2) { pthread_mutex_unlock(&g_app.lock); sync_ui_from_state(&g_app); return; }
    g_app.st.upsampling = v ? 1 : 0;
    pthread_mutex_unlock(&g_app.lock);
    send_uac8_param(&g_app, UAC8_GRP_GLOBAL, 0, UAC8_GLB_UPSAMPLING, v ? 1 : 0, 0);
    sync_ui_from_state(&g_app);
}

static void on_upsampling_toggled(GtkToggleButton *b, gpointer d)
{
    (void)d;
    if (g_app.updating_ui) return;
    set_upsampling_state(gtk_toggle_button_get_active(b) ? 1 : 0);
}

static void on_menu_upsampling_toggled(GtkCheckMenuItem *mi, gpointer d)
{
    (void)d;
    if (g_app.updating_ui) return;
    set_upsampling_state(gtk_check_menu_item_get_active(mi) ? 1 : 0);
}

static void on_efx_on_toggled(GtkToggleButton *b, gpointer d)
{
    (void)d;
    if (g_app.updating_ui) return;
    uint8_t v = gtk_toggle_button_get_active(b) ? 1 : 0;
    pthread_mutex_lock(&g_app.lock); g_app.st.efx_on = v; pthread_mutex_unlock(&g_app.lock);
    send_uac8_param(&g_app, UAC8_GRP_EFFECT, 0, UAC8_EFX_ON, v, 0);
}

static void on_master_mute_toggled(GtkToggleButton *b, gpointer d)
{
    (void)d;
    if (g_app.updating_ui) return;
    uint8_t v = gtk_toggle_button_get_active(b) ? 1 : 0;
    pthread_mutex_lock(&g_app.lock);
    int bus = g_app.active_bus;
    g_app.st.master_mute[bus] = v;
    pthread_mutex_unlock(&g_app.lock);
    send_uac8_param(&g_app, UAC8_GRP_MASTER, (uint8_t)bus, UAC8_MST_MUTE, v, 0);
}

static void on_mix_in_mute_toggled(GtkToggleButton *b, gpointer d)
{
    if (g_app.updating_ui) return;
    int s = GPOINTER_TO_INT(d), hw = strip_to_hw_ch(s);
    uint8_t v = gtk_toggle_button_get_active(b) ? 1 : 0;
    pthread_mutex_lock(&g_app.lock);
    int bus = g_app.active_bus;
    g_app.st.bus_in[bus][hw].mute = v;
    if (s == 8) g_app.st.bus_in[bus][9].mute = v;
    pthread_mutex_unlock(&g_app.lock);
    send_uac8_param(&g_app, (uint8_t)(UAC8_GRP_MIX_IN_BASE + bus), (uint8_t)hw, UAC8_MIX_MUTE, v, 0);
    if (s == 8) send_uac8_param(&g_app, (uint8_t)(UAC8_GRP_MIX_IN_BASE + bus), 9, UAC8_MIX_MUTE, v, 0);
}

static void on_mix_in_solo_toggled(GtkToggleButton *b, gpointer d)
{
    if (g_app.updating_ui) return;
    int s = GPOINTER_TO_INT(d), hw = strip_to_hw_ch(s);
    uint8_t v = gtk_toggle_button_get_active(b) ? 1 : 0;
    pthread_mutex_lock(&g_app.lock);
    int bus = g_app.active_bus;
    g_app.st.bus_in[bus][hw].solo = v;
    if (s == 8) g_app.st.bus_in[bus][9].solo = v;
    pthread_mutex_unlock(&g_app.lock);
    send_uac8_param(&g_app, (uint8_t)(UAC8_GRP_MIX_IN_BASE + bus), (uint8_t)hw, UAC8_MIX_SOLO, v, 0);
    if (s == 8) send_uac8_param(&g_app, (uint8_t)(UAC8_GRP_MIX_IN_BASE + bus), 9, UAC8_MIX_SOLO, v, 0);
}

static void on_mix_daw_mute_toggled(GtkToggleButton *b, gpointer d)
{
    if (g_app.updating_ui) return;
    int p = GPOINTER_TO_INT(d), ch = p * 2;
    uint8_t v = gtk_toggle_button_get_active(b) ? 1 : 0;
    pthread_mutex_lock(&g_app.lock);
    int bus = g_app.active_bus;
    g_app.st.bus_daw[bus][ch].mute = g_app.st.bus_daw[bus][ch + 1].mute = v;
    pthread_mutex_unlock(&g_app.lock);
    send_uac8_param(&g_app, (uint8_t)(UAC8_GRP_MIX_DAW_BASE + bus), (uint8_t)ch, UAC8_MIX_MUTE, v, 0);
    send_uac8_param(&g_app, (uint8_t)(UAC8_GRP_MIX_DAW_BASE + bus), (uint8_t)(ch + 1), UAC8_MIX_MUTE, v, 0);
}

static void on_mix_daw_solo_toggled(GtkToggleButton *b, gpointer d)
{
    if (g_app.updating_ui) return;
    int p = GPOINTER_TO_INT(d), ch = p * 2;
    uint8_t v = gtk_toggle_button_get_active(b) ? 1 : 0;
    pthread_mutex_lock(&g_app.lock);
    int bus = g_app.active_bus;
    g_app.st.bus_daw[bus][ch].solo = g_app.st.bus_daw[bus][ch + 1].solo = v;
    pthread_mutex_unlock(&g_app.lock);
    send_uac8_param(&g_app, (uint8_t)(UAC8_GRP_MIX_DAW_BASE + bus), (uint8_t)ch, UAC8_MIX_SOLO, v, 0);
    send_uac8_param(&g_app, (uint8_t)(UAC8_GRP_MIX_DAW_BASE + bus), (uint8_t)(ch + 1), UAC8_MIX_SOLO, v, 0);
}

static void on_bus_tab_clicked(GtkToggleButton *b, gpointer d)
{
    if (g_app.updating_ui) return;
    int bus = GPOINTER_TO_INT(d);
    if (!gtk_toggle_button_get_active(b)) { sync_ui_from_state(&g_app); return; }
    pthread_mutex_lock(&g_app.lock); g_app.active_bus = bus; pthread_mutex_unlock(&g_app.lock);
    sync_ui_from_state(&g_app);
}

static void on_ph2_clicked(GtkToggleButton *b, gpointer d)
{
    if (g_app.updating_ui) return;
    int bus = GPOINTER_TO_INT(d);
    if (!gtk_toggle_button_get_active(b)) { sync_ui_from_state(&g_app); return; }
    pthread_mutex_lock(&g_app.lock); g_app.st.phones2_src = (uint8_t)bus; pthread_mutex_unlock(&g_app.lock);
    send_uac8_param(&g_app, UAC8_GRP_GLOBAL, 0, UAC8_GLB_PHONE2_SRC, (uint8_t)bus, 0);
    sync_ui_from_state(&g_app);
}

/* --- MEMORY 1-3 blink save / FACTORY RESET confirmation --- */
static void set_mem_btns_blink(bool on)
{
    for (int i = 0; i < 3; i++) {
        GtkStyleContext *sc = gtk_widget_get_style_context(g_app.mem_btn[i]);
        if (on) gtk_style_context_add_class(sc, "mem-blink");
        else    gtk_style_context_remove_class(sc, "mem-blink");
    }
}

static gboolean on_mem_blink_tick(gpointer d)
{
    (void)d;
    if (!g_app.mem_save_armed) {
        set_mem_btns_blink(false);
        g_app.mem_blink_timer_id = 0;
        return G_SOURCE_REMOVE;
    }
    g_app.mem_blink_phase = !g_app.mem_blink_phase;
    set_mem_btns_blink(g_app.mem_blink_phase);
    return G_SOURCE_CONTINUE;
}

static void on_mem_save_toggled(GtkToggleButton *b, gpointer d)
{
    (void)d;
    if (g_app.updating_ui) return;
    g_app.mem_save_armed = gtk_toggle_button_get_active(b);
    if (g_app.mem_save_armed) {
        g_app.mem_blink_phase = true;
        set_mem_btns_blink(true);
        if (g_app.mem_blink_timer_id == 0)
            g_app.mem_blink_timer_id = g_timeout_add(300, on_mem_blink_tick, NULL);
    } else {
        set_mem_btns_blink(false);
    }
}

static void on_mem_slot_clicked(GtkButton *b, gpointer d)
{
    (void)b; int slot = GPOINTER_TO_INT(d);
    char path[512]; get_preset_path(slot, path, sizeof(path));
    if (g_app.mem_save_armed) {
        pthread_mutex_lock(&g_app.lock); uac8_state_t snap = g_app.st; pthread_mutex_unlock(&g_app.lock);
        save_state_file(path, &snap);
        g_app.mem_save_armed = false;
        set_mem_btns_blink(false);
        g_app.updating_ui = true;
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g_app.mem_save_btn), FALSE);
        g_app.updating_ui = false;
    } else {
        pthread_mutex_lock(&g_app.lock); bool ok = load_state_file(path, &g_app.st); pthread_mutex_unlock(&g_app.lock);
        if (ok) { sync_ui_from_state(&g_app); push_full_state_to_hw(&g_app); }
    }
}

static void on_factory_reset_clicked(GtkButton *b, gpointer d)
{
    (void)b; (void)d;
    GtkWidget *dlg = gtk_message_dialog_new(GTK_WINDOW(g_app.window),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE,
        "Reset UAC-8 hardware settings to factory defaults?\n(Settings saved in MEMORY 1-3 will not be erased)");
    gtk_dialog_add_buttons(GTK_DIALOG(dlg), "Cancel", GTK_RESPONSE_CANCEL, "Reset", GTK_RESPONSE_ACCEPT, NULL);
    if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
        pthread_mutex_lock(&g_app.lock); init_default_state(&g_app.st); pthread_mutex_unlock(&g_app.lock);
        clear_all_peaks_and_clips();
        sync_ui_from_state(&g_app);
        push_full_state_to_hw(&g_app);
    }
    gtk_widget_destroy(dlg);
}

static void on_clear_peaks(GtkButton *b, gpointer d) { (void)b; (void)d; clear_all_peaks_and_clips(); }

static void on_clear_solos(GtkButton *b, gpointer d)
{
    (void)b; (void)d;
    pthread_mutex_lock(&g_app.lock);
    int bus = g_app.active_bus;
    for (int i = 0; i < UAC8_NUM_HW_CH; i++) g_app.st.bus_in[bus][i].solo = 0;
    for (int i = 0; i < UAC8_NUM_DAW_CH; i++) g_app.st.bus_daw[bus][i].solo = 0;
    pthread_mutex_unlock(&g_app.lock);
    for (int i = 0; i < UAC8_NUM_HW_CH; i++) send_uac8_param(&g_app, (uint8_t)(UAC8_GRP_MIX_IN_BASE + bus), (uint8_t)i, UAC8_MIX_SOLO, 0, 0);
    for (int i = 0; i < UAC8_NUM_DAW_CH; i++) send_uac8_param(&g_app, (uint8_t)(UAC8_GRP_MIX_DAW_BASE + bus), (uint8_t)i, UAC8_MIX_SOLO, 0, 0);
    sync_ui_from_state(&g_app);
}

static void on_clear_mutes(GtkButton *b, gpointer d)
{
    (void)b; (void)d;
    pthread_mutex_lock(&g_app.lock);
    int bus = g_app.active_bus;
    for (int i = 0; i < UAC8_NUM_HW_CH; i++) g_app.st.bus_in[bus][i].mute = 0;
    for (int i = 0; i < UAC8_NUM_DAW_CH; i++) g_app.st.bus_daw[bus][i].mute = 0;
    pthread_mutex_unlock(&g_app.lock);
    for (int i = 0; i < UAC8_NUM_HW_CH; i++) send_uac8_param(&g_app, (uint8_t)(UAC8_GRP_MIX_IN_BASE + bus), (uint8_t)i, UAC8_MIX_MUTE, 0, 0);
    for (int i = 0; i < UAC8_NUM_DAW_CH; i++) send_uac8_param(&g_app, (uint8_t)(UAC8_GRP_MIX_DAW_BASE + bus), (uint8_t)i, UAC8_MIX_MUTE, 0, 0);
    sync_ui_from_state(&g_app);
}

static void on_copy_mix_to(GtkButton *b, gpointer d)
{
    (void)b; (void)d;
    GtkWidget *dlg = gtk_dialog_new_with_buttons("COPY MIX TO", GTK_WINDOW(g_app.window),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        "Cancel", GTK_RESPONSE_CANCEL, "Copy", GTK_RESPONSE_ACCEPT, NULL);
    GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
    GtkWidget *combo = gtk_combo_box_text_new();
    for (int i = 0; i < UAC8_NUM_BUSES; i++) gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(combo), BUS_NAMES[i]);
    gtk_combo_box_set_active(GTK_COMBO_BOX(combo), (g_app.active_bus + 1) % UAC8_NUM_BUSES);
    gtk_container_add(GTK_CONTAINER(box), combo);
    gtk_widget_show_all(dlg);
    if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
        int dst = gtk_combo_box_get_active(GTK_COMBO_BOX(combo)), src = g_app.active_bus;
        if (dst >= 0 && dst != src) {
            pthread_mutex_lock(&g_app.lock);
            memcpy(g_app.st.bus_in[dst], g_app.st.bus_in[src], sizeof(g_app.st.bus_in[src]));
            memcpy(g_app.st.bus_daw[dst], g_app.st.bus_daw[src], sizeof(g_app.st.bus_daw[src]));
            pthread_mutex_unlock(&g_app.lock);
            for (int i = 0; i < UAC8_NUM_HW_CH; i++) {
                uac8_strip_t s = g_app.st.bus_in[dst][i];
                send_uac8_param(&g_app, (uint8_t)(UAC8_GRP_MIX_IN_BASE + dst), (uint8_t)i, UAC8_MIX_MUTE, s.mute, 0);
                send_uac8_param(&g_app, (uint8_t)(UAC8_GRP_MIX_IN_BASE + dst), (uint8_t)i, UAC8_MIX_SOLO, s.solo, 0);
                send_uac8_param(&g_app, (uint8_t)(UAC8_GRP_MIX_IN_BASE + dst), (uint8_t)i, UAC8_MIX_PAN, s.pan, 0);
                send_uac8_q7(&g_app, (uint8_t)(UAC8_GRP_MIX_IN_BASE + dst), (uint8_t)i, UAC8_MIX_FADER, s.fader_q7);
            }
            for (int i = 0; i < UAC8_NUM_DAW_CH; i++) {
                uac8_strip_t s = g_app.st.bus_daw[dst][i];
                send_uac8_param(&g_app, (uint8_t)(UAC8_GRP_MIX_DAW_BASE + dst), (uint8_t)i, UAC8_MIX_MUTE, s.mute, 0);
                send_uac8_param(&g_app, (uint8_t)(UAC8_GRP_MIX_DAW_BASE + dst), (uint8_t)i, UAC8_MIX_SOLO, s.solo, 0);
                send_uac8_param(&g_app, (uint8_t)(UAC8_GRP_MIX_DAW_BASE + dst), (uint8_t)i, UAC8_MIX_PAN, s.pan, 0);
                send_uac8_q7(&g_app, (uint8_t)(UAC8_GRP_MIX_DAW_BASE + dst), (uint8_t)i, UAC8_MIX_FADER, s.fader_q7);
            }
        }
    }
    gtk_widget_destroy(dlg);
}

/* --- File / Device menus --- */
static void on_menu_open(GtkMenuItem *mi, gpointer d)
{
    (void)mi; (void)d;
    GtkWidget *dlg = gtk_file_chooser_dialog_new("Open...", GTK_WINDOW(g_app.window),
        GTK_FILE_CHOOSER_ACTION_OPEN, "Cancel", GTK_RESPONSE_CANCEL, "Open", GTK_RESPONSE_ACCEPT, NULL);
    if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
        char *fn = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dlg));
        if (fn) {
            pthread_mutex_lock(&g_app.lock); bool ok = load_state_file(fn, &g_app.st); pthread_mutex_unlock(&g_app.lock);
            if (ok) {
                snprintf(g_app.current_file_path, sizeof(g_app.current_file_path), "%s", fn);
                sync_ui_from_state(&g_app);
                push_full_state_to_hw(&g_app);
            }
            g_free(fn);
        }
    }
    gtk_widget_destroy(dlg);
}

static void on_menu_save_as(GtkMenuItem *mi, gpointer d)
{
    (void)mi; (void)d;
    GtkWidget *dlg = gtk_file_chooser_dialog_new("Save As...", GTK_WINDOW(g_app.window),
        GTK_FILE_CHOOSER_ACTION_SAVE, "Cancel", GTK_RESPONSE_CANCEL, "Save", GTK_RESPONSE_ACCEPT, NULL);
    gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(dlg), TRUE);
    gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(dlg), "mixer.uac8");
    if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
        char *fn = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dlg));
        if (fn) {
            pthread_mutex_lock(&g_app.lock); uac8_state_t snap = g_app.st; pthread_mutex_unlock(&g_app.lock);
            if (save_state_file(fn, &snap))
                snprintf(g_app.current_file_path, sizeof(g_app.current_file_path), "%s", fn);
            g_free(fn);
        }
    }
    gtk_widget_destroy(dlg);
}

static void on_menu_save(GtkMenuItem *mi, gpointer d)
{
    if (g_app.current_file_path[0] == '\0') { on_menu_save_as(mi, d); return; }
    pthread_mutex_lock(&g_app.lock); uac8_state_t snap = g_app.st; pthread_mutex_unlock(&g_app.lock);
    save_state_file(g_app.current_file_path, &snap);
}

static void on_menu_about(GtkMenuItem *mi, gpointer d)
{
    (void)mi; (void)d;
    GtkWidget *dlg = gtk_message_dialog_new(GTK_WINDOW(g_app.window),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        GTK_MESSAGE_INFO, GTK_BUTTONS_OK,
        "UAC-8 MixEfx (Linux OpenGL Edition)\nVersion 1.0.0\nALSA RawMIDI + GtkGLArea Hardware Mixer");
    gtk_dialog_run(GTK_DIALOG(dlg));
    gtk_widget_destroy(dlg);
}

static void on_menu_reload_hw(GtkMenuItem *mi, gpointer d) { (void)mi; (void)d; request_uac8_dump(&g_app); }
static void on_menu_reconnect(GtkMenuItem *mi, gpointer d) { (void)mi; (void)d; if (open_uac8_midi(&g_app)) request_uac8_dump(&g_app); sync_ui_from_state(&g_app); }

static void quit_app_completely(void);

static void on_window_destroy(GtkWidget *w, gpointer d)
{
    (void)w; (void)d;
    quit_app_completely();
}

static void apply_css(void)
{
    const char *css =
        "window { background-image: repeating-linear-gradient(180deg, #b6bac0 0px, #d0d4da 2px, #bec2c8 4px); color: #141619; font-family: 'Sans'; font-size: 9px; }"
        "menubar { background-image: linear-gradient(180deg, #f6f7f9, #e1e3e8); color: #141619; border-bottom: 1px solid #8a8f98; padding: 1px; } menu { background-color: #f4f5f7; color: #141619; border: 1px solid #8a8f98; } menuitem { color: #141619; } menuitem:hover { background-color: #ff8f00; color: #ffffff; } dialog, messagedialog { background-color: #e4e6ea; color: #141619; }"
        ".sec-frame { background-image: linear-gradient(180deg, #d7dade 0%, #c8ccd2 50%, #d3d6db 100%); border: 2px solid #16181c; border-radius: 4px; box-shadow: inset 0 1px 0 #eff1f5; padding: 2px; }"
        ".strip-col { background-image: linear-gradient(180deg, #e5e7eb 0%, #d4d7dd 52%, #dfe1e6 100%); border: 1px solid #969ba3; border-radius: 2px; padding: 2px 1px; }"
        ".dig-col { background-image: linear-gradient(180deg, #d4d8df 0%, #c3c7cf 52%, #ced2d9 100%); border: 1px solid #878c95; border-radius: 2px; padding: 2px 1px; }"
        ".daw-col { background-image: linear-gradient(180deg, #dcdfe4 0%, #cccfd6 52%, #d7dae0 100%); border: 1px solid #8f949d; border-radius: 2px; padding: 2px 2px; }"
        ".hdr-bar { background-image: linear-gradient(180deg, #2d3138 0%, #111316 55%, #1b1e23 100%); color: #ffffff; font-weight: bold; padding: 2px 6px; border-radius: 2px; }"
        ".hdr-exp-btn { background-image: linear-gradient(180deg, #ff981a, #e66400); color: #111111; border: 1px solid #7a3200; font-weight: bold; font-size: 8px; padding: 0 5px; border-radius: 3px; }"
        ".hdr-exp-btn:checked { background-image: linear-gradient(180deg, #ffaa2b, #f07000); color: #111111; border-color: #ffe0b2; }"
        ".ch-ana { color: #141619; font-weight: bold; }"
        ".ch-dig { color: #0a58b8; font-weight: bold; }"
        ".clip-tag { font-size: 7px; font-weight: bold; color: #2b2e34; }"
        ".readout { background-image: linear-gradient(180deg, #aeb3bb, #c4c8cf); color: #101214; border: 1px solid #7a7f88; border-radius: 2px; padding: 0 3px; font-weight: bold; min-height: 13px; } .strip-col:disabled, .dig-col:disabled, .daw-col:disabled { background-image: none; background-color: #c8cbd2; border-color: #a3a8b2; } label:disabled { color: #7a7f89; } .readout:disabled { background-image: none; background-color: #c2c5cc; color: #7a7f89; border-color: #9ba0aa; }"
        ".sub-bar { background-color: rgba(0,0,0,0.03); padding: 1px 0; }"
        ".brand-panel { background-image: linear-gradient(180deg, #e7e9ed 0%, #c5c9d0 60%, #d8dbe0 100%); border: 2px solid #16181c; border-radius: 4px; padding: 3px; }"
        ".zoom-logo { font-size: 16px; font-weight: 900; letter-spacing: 2px; color: #16181b; }"
        ".brand-title { font-size: 11px; font-weight: bold; color: #181a1e; }"
        ".mem-box { background-image: linear-gradient(180deg, #2a2d33, #17191d); color: #ffffff; border: 1px solid #0e1012; border-radius: 3px; padding: 3px; }"
        ".mem-blink { background-image: linear-gradient(180deg, #ffb300, #ef6c00); color: #111111; border-color: #ffe082; font-weight: bold; }"
        ".link-bar { color: #4e535c; font-size: 8px; font-weight: bold; }"
        "button, togglebutton { background-image: linear-gradient(180deg, #f5f6f8 0%, #d6d9df 100%); color: #181a1e; border: 1px solid #6c717a; border-radius: 3px; padding: 0 3px; min-height: 14px; min-width: 14px; }"
        "button:hover:not(:checked) { background-image: linear-gradient(180deg, #ffffff 0%, #e1e4ea 100%); }" "button:disabled, togglebutton:disabled { background-image: none; background-color: #c2c5cc; color: #7a7f89; border-color: #9ba0aa; }"
        "button:checked { background-image: linear-gradient(180deg, #ffee58 0%, #fbc02d 100%); color: #111111; border-color: #9e7400; font-weight: bold; }"
        ".clk-btn { font-size: 8px; padding: 1px 2px; }"
        ".clk-btn:checked { background-image: linear-gradient(180deg, #282c34 0%, #14161a 100%); color: #ffb300; border: 1px solid #ff8f00; font-weight: bold; }"
        ".mute-btn:checked { background-image: linear-gradient(180deg, #ff9800 0%, #e65100 100%); color: #111111; }"
        ".solo-btn:checked { background-image: linear-gradient(180deg, #ffee58 0%, #fbc02d 100%); color: #111111; }" ".eco-btn:checked, .eco-btn:checked:hover { background-image: linear-gradient(180deg, #ffee58 0%, #fbc02d 100%); color: #111111; border-color: #9e7400; font-weight: bold; }"
        ".bus-tab { font-weight: bold; border-radius: 4px 4px 1px 1px; }"
        ".bus-tab:checked { background-image: linear-gradient(180deg, #2a2d33 0%, #0f1114 100%); color: #ffffff; border-color: #000000; }"
        ".bus-dig { color: #0a58b8; font-weight: bold; border-radius: 4px 4px 1px 1px; }"
        ".bus-dig:checked { background-image: linear-gradient(180deg, #2a2d33 0%, #0f1114 100%); color: #5eb0ff; border-color: #000000; }"
        ".ph1-badge { background-image: linear-gradient(180deg, #32363e, #15171b); color: #ffffff; font-size: 8px; font-weight: bold; padding: 0 4px; border-radius: 7px; border: 1px solid #000000; }"
        ".ph2-btn { font-size: 8px; padding: 0 3px; border-radius: 7px; min-width: 13px; }"
        ".ph2-btn:checked, .ph2-btn:checked:hover { background-image: linear-gradient(180deg, #ff9100, #e65100); color: #ffffff; }";

    GtkCssProvider *prov = gtk_css_provider_new();
    gtk_css_provider_load_from_data(prov, css, -1, NULL);
    gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(prov), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(prov);
}

static GtkWidget *mk_icon_toggle(int icon_mode, const char *text)
{
    GtkWidget *btn = gtk_toggle_button_new();
    GtkWidget *hb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    gtk_widget_set_halign(hb, GTK_ALIGN_CENTER);
    GtkWidget *ico = gl_mk_gfx(icon_mode, 11, 11);
    gtk_widget_set_valign(ico, GTK_ALIGN_CENTER);
    GtkWidget *lbl = gtk_label_new(text);
    gtk_box_pack_start(GTK_BOX(hb), ico, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(hb), lbl, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(btn), hb);
    gtk_style_context_add_class(gtk_widget_get_style_context(btn), "eco-btn");
    g_signal_connect_swapped(btn, "toggled", G_CALLBACK(gtk_gl_area_queue_render), ico);
    return btn;
}

static gboolean on_window_delete_to_tray(GtkWidget *w, GdkEvent *ev, gpointer d);
static void init_tray_icon(GtkWidget *win);

static void build_ui(app_ctx_t *app)
{
    app->window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_resizable(GTK_WINDOW(app->window), FALSE);
    gtk_window_set_type_hint(GTK_WINDOW(app->window), GDK_WINDOW_TYPE_HINT_DIALOG);
    gtk_window_set_resizable(GTK_WINDOW(app->window), FALSE);
    gtk_window_set_type_hint(GTK_WINDOW(app->window), GDK_WINDOW_TYPE_HINT_DIALOG);
    g_signal_connect(app->window, "delete-event", G_CALLBACK(on_window_delete_to_tray), NULL);
    init_tray_icon(app->window);
    gtk_window_set_title(GTK_WINDOW(app->window), "UAC-8 MixEfx");
    gtk_window_set_resizable(GTK_WINDOW(app->window), TRUE);
    g_signal_connect(app->window, "destroy", G_CALLBACK(on_window_destroy), NULL);

    GtkWidget *root_vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_container_add(GTK_CONTAINER(app->window), root_vbox);

    /* Menu bar */
    GtkWidget *mbar = gtk_menu_bar_new();
    GtkWidget *mi_file = gtk_menu_item_new_with_label("File");
    GtkWidget *m_file = gtk_menu_new();
    GtkWidget *mi_open   = gtk_menu_item_new_with_label("Open...");
    GtkWidget *mi_save   = gtk_menu_item_new_with_label("Save");
    GtkWidget *mi_saveas = gtk_menu_item_new_with_label("Save As...");
    GtkWidget *mi_about  = gtk_menu_item_new_with_label("About UAC-8 MixEfx");
    GtkWidget *mi_quit   = gtk_menu_item_new_with_label("Exit");
    g_signal_connect(mi_open,   "activate", G_CALLBACK(on_menu_open), NULL);
    g_signal_connect(mi_save,   "activate", G_CALLBACK(on_menu_save), NULL);
    g_signal_connect(mi_saveas, "activate", G_CALLBACK(on_menu_save_as), NULL);
    g_signal_connect(mi_about,  "activate", G_CALLBACK(on_menu_about), NULL);
    g_signal_connect(mi_quit,   "activate", G_CALLBACK(on_window_destroy), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(m_file), mi_open);
    gtk_menu_shell_append(GTK_MENU_SHELL(m_file), mi_save);
    gtk_menu_shell_append(GTK_MENU_SHELL(m_file), mi_saveas);
    gtk_menu_shell_append(GTK_MENU_SHELL(m_file), gtk_separator_menu_item_new());
    gtk_menu_shell_append(GTK_MENU_SHELL(m_file), mi_about);
    gtk_menu_shell_append(GTK_MENU_SHELL(m_file), gtk_separator_menu_item_new());
    gtk_menu_shell_append(GTK_MENU_SHELL(m_file), mi_quit);
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(mi_file), m_file);

    GtkWidget *mi_dev = gtk_menu_item_new_with_label("Device");
    GtkWidget *m_dev = gtk_menu_new();
    GtkWidget *mi_sync   = gtk_menu_item_new_with_label("Reload Hardware Settings");
    GtkWidget *mi_reconn = gtk_menu_item_new_with_label("Reconnect MIDI Port");
    g_signal_connect(mi_sync,   "activate", G_CALLBACK(on_menu_reload_hw), NULL);
    g_signal_connect(mi_reconn, "activate", G_CALLBACK(on_menu_reconnect), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(m_dev), mi_sync);
    gtk_menu_shell_append(GTK_MENU_SHELL(m_dev), mi_reconn);
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(mi_dev), m_dev);
    gtk_menu_shell_append(GTK_MENU_SHELL(mbar), mi_file);
    GtkWidget *mi_sys = gtk_menu_item_new_with_label("System");
    GtkWidget *m_sys = gtk_menu_new();
    app->mi_pwr_mgmt = gtk_check_menu_item_new_with_label("Enable Power Management function.");
    g_signal_connect(app->mi_pwr_mgmt, "toggled", G_CALLBACK(on_menu_pwr_mgmt_toggled), NULL);
    app->mi_upsampling = gtk_check_menu_item_new_with_label("Enable Upsampling function (44.1 / 48 kHz).");
    g_signal_connect(app->mi_upsampling, "toggled", G_CALLBACK(on_menu_upsampling_toggled), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(m_sys), app->mi_upsampling);
    gtk_menu_shell_append(GTK_MENU_SHELL(m_sys), app->mi_pwr_mgmt);
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(mi_sys), m_sys);
    gtk_menu_shell_append(GTK_MENU_SHELL(mbar), mi_sys);
    gtk_menu_shell_append(GTK_MENU_SHELL(mbar), mi_dev);
    gtk_box_pack_start(GTK_BOX(root_vbox), mbar, FALSE, FALSE, 0);

    GtkWidget *body_hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_container_set_border_width(GTK_CONTAINER(body_hbox), 4);
    gtk_box_pack_start(GTK_BOX(root_vbox), body_hbox, TRUE, TRUE, 0);

    GtkWidget *left_vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
    GtkWidget *mid_flow_col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *right_vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_set_size_request(right_vbox, 152, -1);
    gtk_box_pack_start(GTK_BOX(body_hbox), left_vbox, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(body_hbox), mid_flow_col, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(body_hbox), right_vbox, FALSE, FALSE, 0);

    GtkWidget *bus_arrow = gl_mk_gfx(1, 22, 260);
    gtk_widget_set_valign(bus_arrow, GTK_ALIGN_END);
    gtk_box_pack_end(GTK_BOX(mid_flow_col), bus_arrow, FALSE, FALSE, 18);

    /* Top row (INPUT + COMPUTER) */
    GtkWidget *top_hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_box_pack_start(GTK_BOX(left_vbox), top_hbox, FALSE, FALSE, 0);

    /* ================= 1. INPUT Section ================= */
    GtkWidget *in_sec = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_style_context_add_class(gtk_widget_get_style_context(in_sec), "sec-frame");
    gtk_box_pack_start(GTK_BOX(top_hbox), in_sec, TRUE, TRUE, 0);

    GtkWidget *in_hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_style_context_add_class(gtk_widget_get_style_context(in_hdr), "hdr-bar");
    gtk_box_pack_start(GTK_BOX(in_hdr), gtk_label_new("INPUT"), FALSE, FALSE, 0);
    app->dig_exp_btn = gtk_toggle_button_new_with_label("DIGITAL ▶");
    gtk_style_context_add_class(gtk_widget_get_style_context(app->dig_exp_btn), "hdr-exp-btn");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app->dig_exp_btn), app->show_digital);
    g_signal_connect(app->dig_exp_btn, "toggled", G_CALLBACK(on_digital_toggled), NULL);
    gtk_box_pack_start(GTK_BOX(in_hdr), app->dig_exp_btn, FALSE, FALSE, 2);
    gtk_box_pack_start(GTK_BOX(in_sec), in_hdr, FALSE, FALSE, 0);

    GtkWidget *in_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 1);
    gtk_box_pack_start(GTK_BOX(in_sec), in_row, TRUE, TRUE, 0);

    /* Analog INPUT 1-8 block (48V(1-4) / 0 -6 -12 dB / 48V(5-8) right below AUTO) */
    GtkWidget *ana_vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
    gtk_box_pack_start(GTK_BOX(in_row), ana_vbox, TRUE, TRUE, 0);

    GtkWidget *ana_top_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 1);
    gtk_box_pack_start(GTK_BOX(ana_vbox), ana_top_row, FALSE, FALSE, 0);

    for (int s = 0; s < 8; s++) {
        GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
        gtk_style_context_add_class(gtk_widget_get_style_context(col), "strip-col");
        gtk_widget_set_size_request(col, 48, -1);
        gtk_box_pack_start(GTK_BOX(ana_top_row), col, TRUE, TRUE, 0);

        GtkWidget *nl = gtk_label_new(IN_NAMES[s]);
        gtk_style_context_add_class(gtk_widget_get_style_context(nl), "ch-ana");
        gtk_box_pack_start(GTK_BOX(col), nl, FALSE, FALSE, 0);

        GtkWidget *gr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
        GtkWidget *rd = mk_editable_readout("0", EDIT_GAIN, s, &app->gain_lbl[s]);
        GtkWidget *clip_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        app->clip_led[s] = gl_mk_led(10, 10, false, 0.96f, 0.15f, 0.15f, query_clip_led, click_clip_led, s);
        GtkWidget *cl_lbl = gtk_label_new("CLIP");
        gtk_style_context_add_class(gtk_widget_get_style_context(cl_lbl), "clip-tag");
        gtk_box_pack_start(GTK_BOX(clip_box), app->clip_led[s], FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(clip_box), cl_lbl, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(gr), rd, TRUE, TRUE, 0);
        gtk_box_pack_end(GTK_BOX(gr), clip_box, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(col), gr, FALSE, FALSE, 0);

        app->gain_knob[s] = gl_mk_knob(0, 60, 0, 0, false, 34, 28, cb_in_gain, s);
        gtk_box_pack_start(GTK_BOX(col), app->gain_knob[s], FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(col), gtk_label_new("GAIN"), FALSE, FALSE, 0);

        GtkWidget *ar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
        app->auto_btn[s] = gtk_toggle_button_new_with_label("AUTO");
        g_signal_connect(app->auto_btn[s], "toggled", G_CALLBACK(on_auto_toggled), GINT_TO_POINTER(s));
        if (s > 0) {
            GtkWidget *lk = gtk_label_new("─");
            gtk_style_context_add_class(gtk_widget_get_style_context(lk), "link-bar");
            gtk_box_pack_start(GTK_BOX(ar), lk, FALSE, FALSE, 0);
        }
        gtk_box_pack_start(GTK_BOX(ar), app->auto_btn[s], TRUE, TRUE, 0);
        if (s < 7) {
            GtkWidget *lk = gtk_label_new("─");
            gtk_style_context_add_class(gtk_widget_get_style_context(lk), "link-bar");
            gtk_box_pack_end(GTK_BOX(ar), lk, FALSE, FALSE, 0);
        }
        gtk_box_pack_start(GTK_BOX(col), ar, FALSE, FALSE, 0);
    }

    /* Sub-bar below AUTO: [48V(1-4)] [0 -6 -12 dB] [48V(5-8)] */
    GtkWidget *sub_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    gtk_style_context_add_class(gtk_widget_get_style_context(sub_bar), "sub-bar");
    gtk_box_pack_start(GTK_BOX(ana_vbox), sub_bar, FALSE, FALSE, 0);

    GtkWidget *ph1_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    gtk_widget_set_halign(ph1_box, GTK_ALIGN_CENTER);
    app->phantom_btn[0] = gtk_toggle_button_new_with_label("48V(1-4)");
    g_signal_connect(app->phantom_btn[0], "toggled", G_CALLBACK(on_phantom_toggled), GINT_TO_POINTER(0));
    
    gtk_box_pack_start(GTK_BOX(ph1_box), app->phantom_btn[0], FALSE, FALSE, 0);
    
    GtkWidget *ov1 = gtk_overlay_new(); gtk_overlay_add_overlay(GTK_OVERLAY(ov1), gl_mk_gfx(3, 160, 18)); gtk_container_add(GTK_CONTAINER(ov1), ph1_box); gtk_box_pack_start(GTK_BOX(sub_bar), ov1, TRUE, TRUE, 0);

    GtkWidget *pad_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 1);
    gtk_widget_set_halign(pad_box, GTK_ALIGN_CENTER);
    static const char *pad_lbls[3] = { "0", "-6", "-12" };
    for (int i = 0; i < 3; i++) {
        app->pad_btn[i] = gtk_toggle_button_new_with_label(pad_lbls[i]);
        g_signal_connect(app->pad_btn[i], "toggled", G_CALLBACK(on_pad_toggled), GINT_TO_POINTER(i));
        gtk_box_pack_start(GTK_BOX(pad_box), app->pad_btn[i], FALSE, FALSE, 0);
    }
    gtk_box_pack_start(GTK_BOX(pad_box), gtk_label_new("dB"), FALSE, FALSE, 1);
    gtk_box_pack_start(GTK_BOX(sub_bar), pad_box, FALSE, FALSE, 2);

    GtkWidget *ph2_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    gtk_widget_set_halign(ph2_box, GTK_ALIGN_CENTER);
    app->phantom_btn[1] = gtk_toggle_button_new_with_label("48V(5-8)");
    g_signal_connect(app->phantom_btn[1], "toggled", G_CALLBACK(on_phantom_toggled), GINT_TO_POINTER(1));
    
    gtk_box_pack_start(GTK_BOX(ph2_box), app->phantom_btn[1], FALSE, FALSE, 0);
    
    GtkWidget *ov2 = gtk_overlay_new(); gtk_overlay_add_overlay(GTK_OVERLAY(ov2), gl_mk_gfx(3, 160, 18)); gtk_container_add(GTK_CONTAINER(ov2), ph2_box); gtk_box_pack_start(GTK_BOX(sub_bar), ov2, TRUE, TRUE, 0);

    /* Analog lower half (Hi-Z / LO CUT / PHASE / EFX SEND / METER) */
    GtkWidget *ana_bot_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 1);
    gtk_box_pack_start(GTK_BOX(ana_vbox), ana_bot_row, TRUE, TRUE, 0);

    for (int s = 0; s < 8; s++) {
        GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
        gtk_style_context_add_class(gtk_widget_get_style_context(col), "strip-col");
        gtk_widget_set_size_request(col, 48, -1);
        app->in_top_cols[s] = col;
        gtk_box_pack_start(GTK_BOX(ana_bot_row), col, TRUE, TRUE, 0);

        if (s < 2) {
            app->hiz_btn[s] = mk_icon_toggle(4, "Hi-Z");
            g_signal_connect(app->hiz_btn[s], "toggled", G_CALLBACK(on_hiz_toggled), GINT_TO_POINTER(s));
            gtk_box_pack_start(GTK_BOX(col), app->hiz_btn[s], FALSE, FALSE, 0);
        } else {
            gtk_box_pack_start(GTK_BOX(col), gtk_label_new(""), FALSE, FALSE, 3);
        }

        app->locut_btn[s] = mk_icon_toggle(5, "LO CUT");
        g_signal_connect(app->locut_btn[s], "toggled", G_CALLBACK(on_locut_toggled), GINT_TO_POINTER(s));
        gtk_box_pack_start(GTK_BOX(col), app->locut_btn[s], FALSE, FALSE, 0);

        app->in_phase_btn[s] = mk_icon_toggle(6, "PHASE");
        g_signal_connect(app->in_phase_btn[s], "toggled", G_CALLBACK(on_in_phase_toggled), GINT_TO_POINTER(s));
        gtk_box_pack_start(GTK_BOX(col), app->in_phase_btn[s], FALSE, FALSE, 0);

        gtk_box_pack_start(GTK_BOX(col), mk_editable_readout("-inf", EDIT_IN_EFX, s, &app->in_efx_lbl[s]), FALSE, FALSE, 0);
        app->in_efx_knob[s] = gl_mk_knob(0, UAC8_UI_FADER_MAX, 0, 0, false, 34, 26, cb_in_efx, s);
        gtk_box_pack_start(GTK_BOX(col), app->in_efx_knob[s], FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(col), gtk_label_new("EFX SEND"), FALSE, FALSE, 0);

        app->m_in_cfg[s] = (meter_cfg_t){ strip_to_hw_ch(s), -1 };
        app->in_meter[s] = gl_mk_meter(&app->m_in_cfg[s], 40, 66);
        gtk_box_pack_end(GTK_BOX(col), app->in_meter[s], FALSE, FALSE, 0);
    }

    /* Digital inputs (S/PDIF, ADAT 1-8) */
    for (int s = 8; s < UAC8_NUM_IN_STRIPS; s++) {
        GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
        gtk_style_context_add_class(gtk_widget_get_style_context(col), "dig-col");
        gtk_widget_set_size_request(col, 46, -1);
        app->in_top_cols[s] = col;
        gtk_box_pack_start(GTK_BOX(in_row), col, TRUE, TRUE, 0);

        GtkWidget *nl = gtk_label_new(IN_NAMES[s]);
        gtk_style_context_add_class(gtk_widget_get_style_context(nl), "ch-dig");
        gtk_box_pack_start(GTK_BOX(col), nl, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(col), gtk_label_new(""), TRUE, TRUE, 0);

        app->in_phase_btn[s] = mk_icon_toggle(6, "PHASE");
        g_signal_connect(app->in_phase_btn[s], "toggled", G_CALLBACK(on_in_phase_toggled), GINT_TO_POINTER(s));
        gtk_box_pack_start(GTK_BOX(col), app->in_phase_btn[s], FALSE, FALSE, 0);

        gtk_box_pack_start(GTK_BOX(col), mk_editable_readout("-inf", EDIT_IN_EFX, s, &app->in_efx_lbl[s]), FALSE, FALSE, 0);
        app->in_efx_knob[s] = gl_mk_knob(0, UAC8_UI_FADER_MAX, 0, 0, false, 34, 26, cb_in_efx, s);
        gtk_box_pack_start(GTK_BOX(col), app->in_efx_knob[s], FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(col), gtk_label_new("EFX SEND"), FALSE, FALSE, 0);

        int hw = strip_to_hw_ch(s);
        app->m_in_cfg[s] = (meter_cfg_t){ hw, (s == 8) ? 9 : -1 };
        app->in_meter[s] = gl_mk_meter(&app->m_in_cfg[s], 40, 66);
        gtk_box_pack_end(GTK_BOX(col), app->in_meter[s], FALSE, FALSE, 0);
    }

    GtkWidget *comp_gap = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_size_request(comp_gap, 22, -1);
    GtkWidget *comp_arrow = gl_mk_gfx(0, 18, 22);
    gtk_widget_set_valign(comp_arrow, GTK_ALIGN_CENTER);
    gtk_widget_set_halign(comp_arrow, GTK_ALIGN_CENTER);
    gtk_box_pack_start(GTK_BOX(comp_gap), comp_arrow, TRUE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(top_hbox), comp_gap, FALSE, FALSE, 0);

    /* ================= 2. COMPUTER Section ================= */
    GtkWidget *comp_sec = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_style_context_add_class(gtk_widget_get_style_context(comp_sec), "sec-frame");
    gtk_box_pack_start(GTK_BOX(top_hbox), comp_sec, TRUE, TRUE, 0);

    GtkWidget *comp_hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_style_context_add_class(gtk_widget_get_style_context(comp_hdr), "hdr-bar");
    gtk_box_pack_start(GTK_BOX(comp_hdr), gtk_label_new("COMPUTER"), FALSE, FALSE, 0);
    app->daw_exp_btn = gtk_toggle_button_new_with_label("DAW3-20 ▶");
    gtk_style_context_add_class(gtk_widget_get_style_context(app->daw_exp_btn), "hdr-exp-btn");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app->daw_exp_btn), app->show_daw_ext);
    g_signal_connect(app->daw_exp_btn, "toggled", G_CALLBACK(on_daw_ext_toggled), NULL);
    gtk_box_pack_start(GTK_BOX(comp_hdr), app->daw_exp_btn, FALSE, FALSE, 2);
    gtk_box_pack_start(GTK_BOX(comp_sec), comp_hdr, FALSE, FALSE, 0);

    GtkWidget *daw_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 1);
    gtk_box_pack_start(GTK_BOX(comp_sec), daw_row, TRUE, TRUE, 0);

    GtkWidget *daw0_col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_style_context_add_class(gtk_widget_get_style_context(daw0_col), "daw-col");
    gtk_widget_set_size_request(daw0_col, 142, -1);
    app->daw_top_cols[0] = daw0_col;
    gtk_box_pack_start(GTK_BOX(daw_row), daw0_col, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(daw0_col), gtk_label_new("SAMPLE RATE"), FALSE, FALSE, 0);
    GtkWidget *sr_grid = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(sr_grid), 5);
    gtk_widget_set_halign(sr_grid, GTK_ALIGN_CENTER);
    static const char *sr_txt[6] = { "44.1", "48", "88.2", "96", "176.4", "192" };
    for (int i = 0; i < 6; i++) {
        GtkWidget *hb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
        app->sr_dot[i] = gl_mk_led(9, 9, false, 0.95f, 0.16f, 0.15f, query_sr_led, NULL, i);
        gtk_box_pack_start(GTK_BOX(hb), app->sr_dot[i], FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(hb), gtk_label_new(sr_txt[i]), FALSE, FALSE, 0);
        gtk_grid_attach(GTK_GRID(sr_grid), hb, i / 2, i % 2, 1, 1);
    }
    gtk_box_pack_start(GTK_BOX(daw0_col), sr_grid, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(daw0_col), gtk_label_new("CLOCK SOURCE"), FALSE, FALSE, 0);
    GtkWidget *clk_grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(clk_grid), 2);
    gtk_grid_set_column_spacing(GTK_GRID(clk_grid), 2);
    static const struct { int id; const char *lbl; int x, y; } clk_map[4] = {
        { 2, "ADAT", 0, 0 }, { 3, "WORD CLOCK", 1, 0 },
        { 1, "S/PDIF", 0, 1 }, { 0, "INTERNAL", 1, 1 }
    };
    for (int i = 0; i < 4; i++) {
        int cid = clk_map[i].id;
        app->clk_btn[cid] = gtk_toggle_button_new();
        gtk_style_context_add_class(gtk_widget_get_style_context(app->clk_btn[cid]), "clk-btn");
        GtkWidget *cb_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 3);
        app->clk_led[cid] = gl_mk_led(10, 10, true, 1.0f, 0.55f, 0.0f, query_clk_led, NULL, cid);
        gtk_box_pack_start(GTK_BOX(cb_box), app->clk_led[cid], FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(cb_box), gtk_label_new(clk_map[i].lbl), FALSE, FALSE, 0);
        gtk_container_add(GTK_CONTAINER(app->clk_btn[cid]), cb_box);
        g_signal_connect(app->clk_btn[cid], "toggled", G_CALLBACK(on_clk_toggled), GINT_TO_POINTER(cid));
        gtk_grid_attach(GTK_GRID(clk_grid), app->clk_btn[cid], clk_map[i].x, clk_map[i].y, 1, 1);
    }
    gtk_box_pack_start(GTK_BOX(daw0_col), clk_grid, FALSE, FALSE, 0);

    app->laptop_gl = gl_mk_laptop(136, 38);
    gtk_box_pack_start(GTK_BOX(daw0_col), app->laptop_gl, FALSE, FALSE, 0);
    GtkWidget *sys_hb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    app->loopback_btn = gtk_toggle_button_new_with_label("LOOPBACK");
    app->pwr_mgmt_btn = gtk_toggle_button_new_with_label("ECO");
    gtk_style_context_add_class(gtk_widget_get_style_context(app->pwr_mgmt_btn), "eco-btn");
    gtk_widget_set_tooltip_text(app->pwr_mgmt_btn, "Enable Power Management function.");
    g_signal_connect(app->loopback_btn, "toggled", G_CALLBACK(on_loopback_toggled), NULL);
    g_signal_connect(app->pwr_mgmt_btn, "toggled", G_CALLBACK(on_pwr_mgmt_toggled), NULL);
    gtk_box_pack_start(GTK_BOX(sys_hb), app->loopback_btn, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(sys_hb), app->pwr_mgmt_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(daw0_col), sys_hb, FALSE, FALSE, 1);
    app->upsampling_btn = gtk_toggle_button_new_with_label("UPSAMPLING");
    gtk_style_context_add_class(gtk_widget_get_style_context(app->upsampling_btn), "eco-btn");
    gtk_widget_set_tooltip_text(app->upsampling_btn, "Enable Upsampling function (44.1 / 48 kHz only).");
    g_signal_connect(app->upsampling_btn, "toggled", G_CALLBACK(on_upsampling_toggled), NULL);
    gtk_box_pack_start(GTK_BOX(daw0_col), app->upsampling_btn, FALSE, FALSE, 0);


    gtk_box_pack_start(GTK_BOX(daw0_col), gtk_label_new(""), TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(daw0_col), gtk_label_new("DAW 1/2"), FALSE, FALSE, 0);
    app->daw_phase_btn[0] = mk_icon_toggle(6, "PHASE");
    g_signal_connect(app->daw_phase_btn[0], "toggled", G_CALLBACK(on_daw_phase_toggled), GINT_TO_POINTER(0));
    gtk_box_pack_start(GTK_BOX(daw0_col), app->daw_phase_btn[0], FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(daw0_col), mk_editable_readout("-inf", EDIT_DAW_EFX, 0, &app->daw_efx_lbl[0]), FALSE, FALSE, 0);
    app->daw_efx_knob[0] = gl_mk_knob(0, UAC8_UI_FADER_MAX, 0, 0, false, 34, 26, cb_daw_efx, 0);
    gtk_box_pack_start(GTK_BOX(daw0_col), app->daw_efx_knob[0], FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(daw0_col), gtk_label_new("EFX SEND"), FALSE, FALSE, 0);

    app->m_daw_cfg[0] = (meter_cfg_t){ 26, 27 };
    app->daw_meter[0] = gl_mk_meter(&app->m_daw_cfg[0], 72, 66);
    gtk_box_pack_end(GTK_BOX(daw0_col), app->daw_meter[0], FALSE, FALSE, 0);

    for (int p = 1; p < UAC8_NUM_DAW_PAIRS; p++) {
        GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
        gtk_style_context_add_class(gtk_widget_get_style_context(col), "daw-col");
        gtk_widget_set_size_request(col, 48, -1);
        app->daw_top_cols[p] = col;
        gtk_box_pack_start(GTK_BOX(daw_row), col, TRUE, TRUE, 0);

        gtk_box_pack_start(GTK_BOX(col), gtk_label_new(""), TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(col), gtk_label_new(DAW_NAMES[p]), FALSE, FALSE, 0);

        app->daw_phase_btn[p] = mk_icon_toggle(6, "PHASE");
        g_signal_connect(app->daw_phase_btn[p], "toggled", G_CALLBACK(on_daw_phase_toggled), GINT_TO_POINTER(p));
        gtk_box_pack_start(GTK_BOX(col), app->daw_phase_btn[p], FALSE, FALSE, 0);

        gtk_box_pack_start(GTK_BOX(col), mk_editable_readout("-inf", EDIT_DAW_EFX, p, &app->daw_efx_lbl[p]), FALSE, FALSE, 0);
        app->daw_efx_knob[p] = gl_mk_knob(0, UAC8_UI_FADER_MAX, 0, 0, false, 34, 26, cb_daw_efx, p);
        gtk_box_pack_start(GTK_BOX(col), app->daw_efx_knob[p], FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(col), gtk_label_new("EFX SEND"), FALSE, FALSE, 0);

        app->m_daw_cfg[p] = (meter_cfg_t){ 26 + p * 2, 26 + p * 2 + 1 };
        app->daw_meter[p] = gl_mk_meter(&app->m_daw_cfg[p], 40, 66);
        gtk_box_pack_end(GTK_BOX(col), app->daw_meter[p], FALSE, FALSE, 0);
    }

    /* Middle signal flow arrow row */
    GtkWidget *flow_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 1);
    GtkWidget *flow_lead = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_size_request(flow_lead, 4, -1);
    gtk_box_pack_start(GTK_BOX(flow_row), flow_lead, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(left_vbox), flow_row, FALSE, FALSE, 0);
    for (int s = 0; s < UAC8_NUM_IN_STRIPS; s++) {
        app->in_flow_lbl[s] = gl_mk_gfx(2, 16, 12);
        gtk_style_context_add_class(gtk_widget_get_style_context(app->in_flow_lbl[s]), "flow-arrow");
        gtk_widget_set_size_request(app->in_flow_lbl[s], (s < 8) ? 48 : 46, -1);
        gtk_box_pack_start(GTK_BOX(flow_row), app->in_flow_lbl[s], TRUE, TRUE, 0);
    }
    GtkWidget *flow_gap = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_size_request(flow_gap, 30, -1);
    gtk_box_pack_start(GTK_BOX(flow_row), flow_gap, FALSE, FALSE, 0);
    for (int p = 0; p < UAC8_NUM_DAW_PAIRS; p++) {
        app->daw_flow_lbl[p] = gl_mk_gfx(2, 16, 12);
        gtk_style_context_add_class(gtk_widget_get_style_context(app->daw_flow_lbl[p]), "flow-arrow");
        gtk_widget_set_size_request(app->daw_flow_lbl[p], (p == 0) ? 142 : 48, -1);
        gtk_box_pack_start(GTK_BOX(flow_row), app->daw_flow_lbl[p], (p != 0), (p != 0), 0);
    }

    /* ================= 3. Bottom Mixer Section ================= */
    GtkWidget *mix_sec = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_style_context_add_class(gtk_widget_get_style_context(mix_sec), "sec-frame");
    gtk_box_pack_start(GTK_BOX(left_vbox), mix_sec, TRUE, TRUE, 0);

    GtkWidget *mix_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 1);
    gtk_box_pack_start(GTK_BOX(mix_sec), mix_row, TRUE, TRUE, 0);

    for (int s = 0; s < UAC8_NUM_IN_STRIPS; s++) {
        bool dig = (s >= 8);
        GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
        gtk_style_context_add_class(gtk_widget_get_style_context(col), dig ? "dig-col" : "strip-col");
        gtk_widget_set_size_request(col, dig ? 46 : 48, 286);
        app->mix_in_cols[s] = col;
        gtk_box_pack_start(GTK_BOX(mix_row), col, TRUE, TRUE, 0);

        GtkWidget *nl = gtk_label_new(IN_NAMES[s]);
        gtk_style_context_add_class(gtk_widget_get_style_context(nl), dig ? "ch-dig" : "ch-ana");
        gtk_box_pack_start(GTK_BOX(col), nl, FALSE, FALSE, 0);

        gtk_box_pack_start(GTK_BOX(col), mk_editable_readout("0", EDIT_IN_PAN, s, &app->mix_in_pan_lbl[s]), FALSE, FALSE, 0);
        app->mix_in_pan_knob[s] = gl_mk_knob(0, 100, 50, 0, true, 34, 28, cb_mix_in_pan, s);
        gtk_box_pack_start(GTK_BOX(col), app->mix_in_pan_knob[s], FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(col), gtk_label_new("PAN"), FALSE, FALSE, 0);

        GtkWidget *ms = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 1);
        app->mix_in_mute[s] = gtk_toggle_button_new_with_label("M");
        app->mix_in_solo[s] = gtk_toggle_button_new_with_label("S");
        gtk_style_context_add_class(gtk_widget_get_style_context(app->mix_in_mute[s]), "mute-btn");
        gtk_style_context_add_class(gtk_widget_get_style_context(app->mix_in_solo[s]), "solo-btn");
        g_signal_connect(app->mix_in_mute[s], "toggled", G_CALLBACK(on_mix_in_mute_toggled), GINT_TO_POINTER(s));
        g_signal_connect(app->mix_in_solo[s], "toggled", G_CALLBACK(on_mix_in_solo_toggled), GINT_TO_POINTER(s));
        gtk_box_pack_start(GTK_BOX(ms), app->mix_in_mute[s], TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(ms), app->mix_in_solo[s], TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(col), ms, FALSE, FALSE, 0);

        app->mix_in_fader[s] = gl_mk_fader(UAC8_UI_FADER_MAX, UAC8_UI_FADER_ZERO, 148, cb_mix_in_fader, s);
        gtk_box_pack_start(GTK_BOX(col), app->mix_in_fader[s], TRUE, TRUE, 0);

        gtk_box_pack_end(GTK_BOX(col), mk_editable_readout("-inf", EDIT_IN_FADER, s, &app->mix_in_fader_lbl[s]), FALSE, FALSE, 0);
    }

    GtkWidget *mix_gap = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_size_request(mix_gap, 30, -1);
    GtkWidget *msep = gtk_separator_new(GTK_ORIENTATION_VERTICAL);
    gtk_widget_set_halign(msep, GTK_ALIGN_CENTER);
    gtk_box_pack_start(GTK_BOX(mix_gap), msep, TRUE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(mix_row), mix_gap, FALSE, FALSE, 0);

    for (int p = 0; p < UAC8_NUM_DAW_PAIRS; p++) {
        GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
        gtk_style_context_add_class(gtk_widget_get_style_context(col), "daw-col");
        gtk_widget_set_size_request(col, (p == 0) ? 142 : 48, 286);
        app->mix_daw_cols[p] = col;
        gtk_box_pack_start(GTK_BOX(mix_row), col, (p != 0), (p != 0), 0);

        gtk_box_pack_start(GTK_BOX(col), gtk_label_new(DAW_NAMES[p]), FALSE, FALSE, 0);

        gtk_box_pack_start(GTK_BOX(col), mk_editable_readout("0", EDIT_DAW_PAN, p, &app->mix_daw_pan_lbl[p]), FALSE, FALSE, 0);
        app->mix_daw_pan_knob[p] = gl_mk_knob(0, 100, 50, 0, true, 34, 28, cb_mix_daw_pan, p);
        gtk_box_pack_start(GTK_BOX(col), app->mix_daw_pan_knob[p], FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(col), gtk_label_new("PAN"), FALSE, FALSE, 0);

        GtkWidget *ms = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 1);
        app->mix_daw_mute[p] = gtk_toggle_button_new_with_label("M");
        app->mix_daw_solo[p] = gtk_toggle_button_new_with_label("S");
        gtk_style_context_add_class(gtk_widget_get_style_context(app->mix_daw_mute[p]), "mute-btn");
        gtk_style_context_add_class(gtk_widget_get_style_context(app->mix_daw_solo[p]), "solo-btn");
        g_signal_connect(app->mix_daw_mute[p], "toggled", G_CALLBACK(on_mix_daw_mute_toggled), GINT_TO_POINTER(p));
        g_signal_connect(app->mix_daw_solo[p], "toggled", G_CALLBACK(on_mix_daw_solo_toggled), GINT_TO_POINTER(p));
        gtk_box_pack_start(GTK_BOX(ms), app->mix_daw_mute[p], TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(ms), app->mix_daw_solo[p], TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(col), ms, FALSE, FALSE, 0);

        app->mix_daw_fader[p] = gl_mk_fader(UAC8_UI_FADER_MAX, UAC8_UI_FADER_ZERO, 148, cb_mix_daw_fader, p);
        gtk_box_pack_start(GTK_BOX(col), app->mix_daw_fader[p], TRUE, TRUE, 0);

        gtk_box_pack_end(GTK_BOX(col), mk_editable_readout("0", EDIT_DAW_FADER, p, &app->mix_daw_fader_lbl[p]), FALSE, FALSE, 0);
    }

    for (int s = 0; s < UAC8_NUM_IN_STRIPS; s++) {
        GtkSizeGroup *sg = gtk_size_group_new(GTK_SIZE_GROUP_HORIZONTAL);
        if (app->in_top_cols[s]) gtk_size_group_add_widget(sg, app->in_top_cols[s]);
        gtk_size_group_add_widget(sg, app->in_flow_lbl[s]);
        gtk_size_group_add_widget(sg, app->mix_in_cols[s]);
        g_object_unref(sg);
    }
    for (int p = 0; p < UAC8_NUM_DAW_PAIRS; p++) {
        GtkSizeGroup *sg = gtk_size_group_new(GTK_SIZE_GROUP_HORIZONTAL);
        gtk_size_group_add_widget(sg, app->daw_top_cols[p]);
        gtk_size_group_add_widget(sg, app->daw_flow_lbl[p]);
        gtk_size_group_add_widget(sg, app->mix_daw_cols[p]);
        g_object_unref(sg);
    }
    app->mix_bus_title = gtk_label_new("MAIN OUT & PHONES 1 MIXER");
    gtk_box_pack_end(GTK_BOX(mix_sec), app->mix_bus_title, FALSE, FALSE, 0);

    /* ================= 4. Right Column (BRAND / MEMORY + EFFECT + OUTPUT) */
    GtkWidget *brand_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
    gtk_style_context_add_class(gtk_widget_get_style_context(brand_box), "brand-panel");
    GtkWidget *z_lbl = gtk_label_new("ZOOM");
    gtk_style_context_add_class(gtk_widget_get_style_context(z_lbl), "zoom-logo");
    GtkWidget *logo = gtk_label_new("UAC-8\nMixEfx");
    gtk_label_set_justify(GTK_LABEL(logo), GTK_JUSTIFY_CENTER);
    gtk_style_context_add_class(gtk_widget_get_style_context(logo), "brand-title");
    gtk_box_pack_start(GTK_BOX(brand_box), z_lbl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(brand_box), logo, FALSE, FALSE, 0);

    app->status_lbl = gtk_label_new("● ONLINE");
    gtk_box_pack_start(GTK_BOX(brand_box), app->status_lbl, FALSE, FALSE, 0);

    GtkWidget *mem_panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_style_context_add_class(gtk_widget_get_style_context(mem_panel), "mem-box");
    gtk_box_pack_start(GTK_BOX(mem_panel), gtk_label_new("MEMORY"), FALSE, FALSE, 0);
    GtkWidget *mem_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    for (int i = 0; i < 3; i++) {
        char ml[4]; snprintf(ml, sizeof(ml), "%d", i + 1);
        app->mem_btn[i] = gtk_button_new_with_label(ml);
        g_signal_connect(app->mem_btn[i], "clicked", G_CALLBACK(on_mem_slot_clicked), GINT_TO_POINTER(i));
        gtk_box_pack_start(GTK_BOX(mem_row), app->mem_btn[i], TRUE, TRUE, 0);
    }
    app->mem_save_btn = gtk_toggle_button_new_with_label("SAVE");
    g_signal_connect(app->mem_save_btn, "toggled", G_CALLBACK(on_mem_save_toggled), NULL);
    gtk_box_pack_start(GTK_BOX(mem_row), app->mem_save_btn, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(mem_panel), mem_row, FALSE, FALSE, 0);

    GtkWidget *rst_btn = gtk_button_new_with_label("FACTORY RESET");
    g_signal_connect(rst_btn, "clicked", G_CALLBACK(on_factory_reset_clicked), NULL);
    gtk_box_pack_start(GTK_BOX(mem_panel), rst_btn, FALSE, FALSE, 1);
    gtk_box_pack_start(GTK_BOX(brand_box), mem_panel, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(right_vbox), brand_box, FALSE, FALSE, 0);

    /* EFFECT */
    GtkWidget *efx_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_style_context_add_class(gtk_widget_get_style_context(efx_box), "sec-frame");
    GtkWidget *efx_hdr = gtk_label_new("EFFECT");
    gtk_style_context_add_class(gtk_widget_get_style_context(efx_hdr), "hdr-bar");
    gtk_box_pack_start(GTK_BOX(efx_box), efx_hdr, FALSE, FALSE, 0);

    GtkWidget *efx_top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    app->efx_on_btn = gtk_toggle_button_new_with_label("ON");
    g_signal_connect(app->efx_on_btn, "toggled", G_CALLBACK(on_efx_on_toggled), NULL);
    gtk_box_pack_start(GTK_BOX(efx_top), app->efx_on_btn, FALSE, FALSE, 2);
    gtk_box_pack_start(GTK_BOX(efx_box), efx_top, FALSE, FALSE, 1);

    app->efx_type_knob = gl_mk_knob(0, 7, 0, 8, true, 120, 74, cb_efx_type, 0);
    gtk_box_pack_start(GTK_BOX(efx_box), app->efx_type_knob, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(efx_box), gtk_label_new("TYPE"), FALSE, FALSE, 0);
    app->efx_type_lbl = gtk_label_new("ROOM 1");
    gtk_style_context_add_class(gtk_widget_get_style_context(app->efx_type_lbl), "readout");
    gtk_box_pack_start(GTK_BOX(efx_box), app->efx_type_lbl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(right_vbox), efx_box, FALSE, FALSE, 0);

    /* OUTPUT (EFX RETURN double-click=-inf / single [M] mutes output) */
    GtkWidget *out_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_style_context_add_class(gtk_widget_get_style_context(out_box), "sec-frame");
    GtkWidget *out_hdr = gtk_label_new("OUTPUT");
    gtk_style_context_add_class(gtk_widget_get_style_context(out_hdr), "hdr-bar");
    gtk_box_pack_start(GTK_BOX(out_box), out_hdr, FALSE, FALSE, 0);

    app->output_hdr_lbl = gtk_label_new("MAIN OUT & PHONES 1");
    gtk_box_pack_start(GTK_BOX(out_box), app->output_hdr_lbl, FALSE, FALSE, 0);

    app->m_mst_cfg = (meter_cfg_t){ -2, -2 };
    app->master_meter = gl_mk_meter(&app->m_mst_cfg, 76, 64);
    gtk_box_pack_start(GTK_BOX(out_box), app->master_meter, FALSE, FALSE, 1);

    gtk_box_pack_start(GTK_BOX(out_box), mk_editable_readout("-inf", EDIT_EFX_RET, 0, &app->efx_ret_lbl), FALSE, FALSE, 0);
    app->efx_ret_knob = gl_mk_knob(0, UAC8_UI_FADER_MAX, 0, 0, true, 36, 28, cb_efx_ret, 0);
    gtk_box_pack_start(GTK_BOX(out_box), app->efx_ret_knob, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(out_box), gtk_label_new("EFX RETURN"), FALSE, FALSE, 0);

    GtkWidget *mm_wrap = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_halign(mm_wrap, GTK_ALIGN_CENTER);
    app->master_mute_btn = gtk_toggle_button_new_with_label("  M  ");
    gtk_style_context_add_class(gtk_widget_get_style_context(app->master_mute_btn), "mute-btn");
    g_signal_connect(app->master_mute_btn, "toggled", G_CALLBACK(on_master_mute_toggled), NULL);
    gtk_box_pack_start(GTK_BOX(mm_wrap), app->master_mute_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(out_box), mm_wrap, FALSE, FALSE, 1);

    app->master_fader = gl_mk_fader(UAC8_UI_FADER_ZERO, UAC8_UI_FADER_ZERO, 122, cb_master_fader, 0);
    gtk_box_pack_start(GTK_BOX(out_box), app->master_fader, TRUE, TRUE, 0);

    gtk_box_pack_end(GTK_BOX(out_box), mk_editable_readout("0", EDIT_MST_FADER, 0, &app->master_fader_lbl), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(right_vbox), out_box, TRUE, TRUE, 0);

    /* Bottom OUTPUT tab bar */
    GtkWidget *tab_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    gtk_container_set_border_width(GTK_CONTAINER(tab_bar), 3);
    gtk_box_pack_start(GTK_BOX(root_vbox), tab_bar, FALSE, FALSE, 0);

    for (int b = 0; b < UAC8_NUM_BUSES; b++) {
        GtkWidget *cell = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 1);
        app->bus_tab_btn[b] = gtk_toggle_button_new_with_label(BUS_NAMES[b]);
        gtk_style_context_add_class(gtk_widget_get_style_context(app->bus_tab_btn[b]), (b >= 5) ? "bus-dig" : "bus-tab");
        g_signal_connect(app->bus_tab_btn[b], "toggled", G_CALLBACK(on_bus_tab_clicked), GINT_TO_POINTER(b));
        gtk_box_pack_start(GTK_BOX(cell), app->bus_tab_btn[b], TRUE, TRUE, 0);

        if (b == 0) {
            GtkWidget *p1 = gtk_label_new("1");
            gtk_style_context_add_class(gtk_widget_get_style_context(p1), "ph1-badge");
            gtk_box_pack_start(GTK_BOX(cell), p1, FALSE, FALSE, 0);
        }
        if (b < 5) {
            app->ph2_btn[b] = gtk_toggle_button_new_with_label("2");
            gtk_style_context_add_class(gtk_widget_get_style_context(app->ph2_btn[b]), "ph2-btn");
            g_signal_connect(app->ph2_btn[b], "toggled", G_CALLBACK(on_ph2_clicked), GINT_TO_POINTER(b));
            gtk_box_pack_start(GTK_BOX(cell), app->ph2_btn[b], FALSE, FALSE, 0);
        }
        gtk_box_pack_start(GTK_BOX(tab_bar), cell, TRUE, TRUE, 0);
    }

    GtkWidget *b_copy  = gtk_button_new_with_label("COPY MIX TO");
    GtkWidget *b_peaks = gtk_button_new_with_label("CLEAR PEAKS");
    GtkWidget *b_solos = gtk_button_new_with_label("CLEAR SOLOS");
    GtkWidget *b_mutes = gtk_button_new_with_label("CLEAR MUTES");
    g_signal_connect(b_copy,  "clicked", G_CALLBACK(on_copy_mix_to), NULL);
    g_signal_connect(b_peaks, "clicked", G_CALLBACK(on_clear_peaks), NULL);
    g_signal_connect(b_solos, "clicked", G_CALLBACK(on_clear_solos), NULL);
    g_signal_connect(b_mutes, "clicked", G_CALLBACK(on_clear_mutes), NULL);
    gtk_box_pack_end(GTK_BOX(tab_bar), b_mutes, FALSE, FALSE, 1);
    gtk_box_pack_end(GTK_BOX(tab_bar), b_solos, FALSE, FALSE, 1);
    gtk_box_pack_end(GTK_BOX(tab_bar), b_peaks, FALSE, FALSE, 1);
    gtk_box_pack_end(GTK_BOX(tab_bar), b_copy,  FALSE, FALSE, 1);
}


static GtkStatusIcon *g_tray_icon = NULL;
static gboolean g_force_quit = FALSE;

static GdkPixbuf *create_uac8_tray_pixbuf(int size)
{
    cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, size, size);
    cairo_t *cr = cairo_create(surf);
    double s = (double)size;

    /* 1U Half-Rack Chassis (Silver-Gray Brushed Metal) */
    double y0 = s * 0.24, h = s * 0.52;
    cairo_pattern_t *body = cairo_pattern_create_linear(0, y0, 0, y0 + h);
    cairo_pattern_add_color_stop_rgb(body, 0.0, 0.88, 0.90, 0.93);
    cairo_pattern_add_color_stop_rgb(body, 0.5, 0.72, 0.75, 0.79);
    cairo_pattern_add_color_stop_rgb(body, 1.0, 0.55, 0.58, 0.63);
    cairo_set_source(cr, body);
    cairo_rectangle(cr, 1.0, y0, s - 2.0, h);
    cairo_fill(cr);
    cairo_pattern_destroy(body);

    /* Dark Rack Ears & Top/Bottom Bezel */
    cairo_set_source_rgb(cr, 0.14, 0.15, 0.18);
    cairo_rectangle(cr, 1.0, y0, s * 0.08, h);
    cairo_rectangle(cr, s - 1.0 - s * 0.08, y0, s * 0.08, h);
    cairo_fill(cr);
    cairo_set_line_width(cr, 1.1);
    cairo_rectangle(cr, 1.0, y0, s - 2.0, h);
    cairo_stroke(cr);

    /* Left: 4x XLR/TRS Combo Jacks (2x2 grid) */
    for (int col = 0; col < 2; col++) {
        for (int row = 0; row < 2; row++) {
            double jx = s * (0.19 + col * 0.15);
            double jy = y0 + h * (0.32 + row * 0.38);
            cairo_set_source_rgb(cr, 0.12, 0.13, 0.15);
            cairo_arc(cr, jx, jy, s * 0.055, 0, 2.0 * G_PI);
            cairo_fill(cr);
            cairo_set_source_rgb(cr, 0.45, 0.48, 0.53);
            cairo_arc(cr, jx, jy, s * 0.024, 0, 2.0 * G_PI);
            cairo_fill(cr);
        }
    }

    /* Center-Right: Dark LCD / Level Meter Display */
    double dx = s * 0.44, dy = y0 + h * 0.18, dw = s * 0.25, dh = h * 0.64;
    cairo_set_source_rgb(cr, 0.08, 0.09, 0.11);
    cairo_rectangle(cr, dx, dy, dw, dh);
    cairo_fill(cr);

    /* Green/Amber Level Bars inside LCD */
    cairo_set_source_rgb(cr, 0.18, 0.90, 0.35);
    cairo_rectangle(cr, dx + dw * 0.14, dy + dh * 0.25, dw * 0.52, dh * 0.18);
    cairo_rectangle(cr, dx + dw * 0.14, dy + dh * 0.57, dw * 0.68, dh * 0.18);
    cairo_fill(cr);
    cairo_set_source_rgb(cr, 1.0, 0.55, 0.0);
    cairo_rectangle(cr, dx + dw * 0.70, dy + dh * 0.25, dw * 0.16, dh * 0.18);
    cairo_fill(cr);

    /* Right: Main Output Knob & Phones Jack */
    double kx = s * 0.79, ky = y0 + h * 0.50;
    cairo_set_source_rgb(cr, 0.18, 0.20, 0.23);
    cairo_arc(cr, kx, ky, s * 0.075, 0, 2.0 * G_PI);
    cairo_fill(cr);
    cairo_set_source_rgb(cr, 0.92, 0.94, 0.97);
    cairo_arc(cr, kx, ky, s * 0.052, 0, 2.0 * G_PI);
    cairo_fill(cr);

    GdkPixbuf *pb = gdk_pixbuf_get_from_surface(surf, 0, 0, size, size);
    cairo_destroy(cr);
    cairo_surface_destroy(surf);
    return pb;
}

static void restore_from_tray(void)
{
    if (!g_app.window) return;
    gtk_widget_show(g_app.window);
    gtk_window_deiconify(GTK_WINDOW(g_app.window));
    gtk_window_present(GTK_WINDOW(g_app.window));
    gtk_widget_queue_draw(g_app.window);
}

static void quit_app_completely(void)
{
    g_force_quit = TRUE;
    g_app.running = false;
    if (g_app.meter_timer_id > 0)     { g_source_remove(g_app.meter_timer_id);     g_app.meter_timer_id = 0; }
    if (g_app.mem_blink_timer_id > 0) { g_source_remove(g_app.mem_blink_timer_id); g_app.mem_blink_timer_id = 0; }
    G_GNUC_BEGIN_IGNORE_DEPRECATIONS
    if (g_tray_icon) gtk_status_icon_set_visible(g_tray_icon, FALSE);
    G_GNUC_END_IGNORE_DEPRECATIONS
    if (g_app.window) gtk_widget_hide(g_app.window);
    if (gdk_display_get_default()) gdk_display_sync(gdk_display_get_default());
    pthread_mutex_lock(&g_app.lock);
    pthread_cond_broadcast(&g_app.tx_cond);
    pthread_mutex_unlock(&g_app.lock);
    _exit(0);
}

static gboolean on_window_delete_to_tray(GtkWidget *w, GdkEvent *ev, gpointer d)
{
    (void)ev; (void)d;
    if (g_force_quit) return FALSE;
    gtk_widget_hide(w);
    return TRUE;
}

static void on_tray_activate(GtkStatusIcon *si, gpointer d)
{
    (void)si; (void)d;
    if (gtk_widget_get_visible(g_app.window))
        gtk_widget_hide(g_app.window);
    else
        restore_from_tray();
}

static gboolean on_tray_mi_show_press(GtkWidget *w, GdkEventButton *ev, gpointer d)
{
    if (ev->button != 1) return FALSE;
    GtkWidget *parent = gtk_widget_get_parent(w);
    if (GTK_IS_MENU_SHELL(parent)) gtk_menu_shell_deactivate(GTK_MENU_SHELL(parent));
    on_tray_activate((GtkStatusIcon *)d, NULL);
    return TRUE;
}

static gboolean on_tray_mi_quit_press(GtkWidget *w, GdkEventButton *ev, gpointer d)
{
    (void)w; (void)d;
    if (ev->button != 1) return FALSE;
    quit_app_completely();
    return TRUE;
}

static void on_tray_mi_quit_activate(GtkMenuItem *mi, gpointer d)
{
    (void)mi; (void)d;
    quit_app_completely();
}

static void on_tray_popup(GtkStatusIcon *si, guint btn, guint act_time, gpointer d)
{
    (void)d;
    static GtkWidget *menu = NULL;
    if (!menu) {
        menu = gtk_menu_new();
        g_object_ref_sink(menu);
        GtkWidget *mi_show = gtk_menu_item_new_with_label("Show / Hide UAC-8 MixEfx");
        GtkWidget *mi_quit = gtk_menu_item_new_with_label("Exit");
        g_signal_connect(mi_show, "button-press-event", G_CALLBACK(on_tray_mi_show_press), si);
        g_signal_connect_swapped(mi_show, "activate", G_CALLBACK(on_tray_activate), si);
        g_signal_connect(mi_quit, "button-press-event", G_CALLBACK(on_tray_mi_quit_press), NULL);
        g_signal_connect(mi_quit, "activate", G_CALLBACK(on_tray_mi_quit_activate), NULL);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi_show);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi_quit);
        gtk_widget_show_all(menu);
    }
    G_GNUC_BEGIN_IGNORE_DEPRECATIONS
    gtk_menu_popup(GTK_MENU(menu), NULL, NULL, gtk_status_icon_position_menu, si, btn, act_time ? act_time : gtk_get_current_event_time());
    G_GNUC_END_IGNORE_DEPRECATIONS
}

static void init_tray_icon(GtkWidget *win)
{
    GdkPixbuf *pb32 = create_uac8_tray_pixbuf(32);
    GdkPixbuf *pb22 = create_uac8_tray_pixbuf(22);
    gtk_window_set_icon(GTK_WINDOW(win), pb32);
    G_GNUC_BEGIN_IGNORE_DEPRECATIONS
    g_tray_icon = gtk_status_icon_new_from_pixbuf(pb22);
    gtk_status_icon_set_tooltip_text(g_tray_icon, "ZOOM UAC-8 MixEfx");
    gtk_status_icon_set_visible(g_tray_icon, TRUE);
    G_GNUC_END_IGNORE_DEPRECATIONS
    g_signal_connect(g_tray_icon, "activate", G_CALLBACK(on_tray_activate), NULL);
    g_signal_connect(g_tray_icon, "popup-menu", G_CALLBACK(on_tray_popup), NULL);
    g_object_unref(pb32);
    g_object_unref(pb22);
}

int main(int argc, char **argv)
{
    memset(&g_app, 0, sizeof(g_app));
    pthread_mutex_init(&g_app.lock, NULL);
    pthread_cond_init(&g_app.tx_cond, NULL);

    g_app.show_digital = false;
    g_app.show_daw_ext = true;
    init_default_state(&g_app.st);

    setenv("GTK_THEME", "Adwaita:light", 1);
    gtk_init(&argc, &argv);
    g_object_set(gtk_settings_get_default(), "gtk-theme-name", "Adwaita", "gtk-application-prefer-dark-theme", FALSE, NULL);
    apply_css();

    open_uac8_midi(&g_app);
    build_ui(&g_app);
    sync_ui_from_state(&g_app);

    g_app.running = true;
    pthread_create(&g_app.rx_thread, NULL, midi_rx_worker, &g_app);
    pthread_create(&g_app.tx_thread, NULL, midi_tx_worker, &g_app);

    if (g_app.connected) request_uac8_dump(&g_app);

    g_app.meter_timer_id = g_timeout_add(16, on_meter_tick, &g_app);
    gtk_widget_show_all(g_app.window);
    update_visibility(&g_app);
    gtk_window_set_resizable(GTK_WINDOW(g_app.window), FALSE);
    gtk_window_resize(GTK_WINDOW(g_app.window), 1, 1);
    g_idle_add(idle_fit_window, NULL);
    gtk_main();

    pthread_join(g_app.rx_thread, NULL);
    pthread_join(g_app.tx_thread, NULL);
    if (g_app.midi_in)  snd_rawmidi_close(g_app.midi_in);
    if (g_app.midi_out) snd_rawmidi_close(g_app.midi_out);
    pthread_cond_destroy(&g_app.tx_cond);
    pthread_mutex_destroy(&g_app.lock);
    return 0;
}
