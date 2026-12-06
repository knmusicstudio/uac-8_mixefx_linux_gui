#ifndef UAC8_PROTO_H
#define UAC8_PROTO_H

#include <stdint.h>
#include <stdbool.h>

#define UAC8_NUM_ANALOG_IN    8
#define UAC8_NUM_HW_CH        18  /* IN1..8(0..7), SPDIF L/R(8..9), ADAT1..8(10..17) */
#define UAC8_NUM_IN_STRIPS    17  /* IN1..8(0..7), S/PDIF(8), ADAT1..8(9..16) */
#define UAC8_NUM_DAW_CH       20
#define UAC8_NUM_DAW_PAIRS    10
#define UAC8_NUM_BUSES        10
#define UAC8_METER_BYTES      66

/* SysEx コマンド */
#define UAC8_CMD_DUMP_DATA    0x28
#define UAC8_CMD_DUMP_REQ     0x29
#define UAC8_CMD_METER        0x2A
#define UAC8_CMD_PARAM        0x31

/* パラメータグループ */
#define UAC8_GRP_INPUT        0x10
#define UAC8_GRP_MIX_IN_BASE  0x20 /* 0x20..0x29 */
#define UAC8_GRP_MIX_DAW_BASE 0x30 /* 0x30..0x39 */
#define UAC8_GRP_MASTER       0x40
#define UAC8_GRP_EFFECT       0x50
#define UAC8_GRP_SYSTEM       0x60
#define UAC8_GRP_GLOBAL       0x61 /* 書き込み禁止 (状態読取のみ) */

/* Grp 0x10 (INPUT) */
#define UAC8_IN_GAIN          0x00 /* ch 0..7, 0..60 */
#define UAC8_IN_LOCUT         0x01 /* ch 0..7, 0..1 */
#define UAC8_IN_PAD           0x02 /* ch 0, 0=0dB, 1=-6dB, 2=-12dB */
#define UAC8_IN_PHASE         0x03 /* ch 0..17, 0..1 */
#define UAC8_IN_48V           0x05 /* ch 0=(1-4), ch 1=(5-8), 0..1 */
#define UAC8_IN_HIZ           0x07 /* ch 0=(IN1), ch 1=(IN2), 0..1 */
#define UAC8_IN_LINK          0x08 /* ch 0..7, AUTO GAIN 0..1 */

/* Grp 0x20..0x29 / 0x30..0x39 (MIXER) */
#define UAC8_MIX_MUTE         0x00 /* 0..1 */
#define UAC8_MIX_SOLO         0x01 /* 0..1 */
#define UAC8_MIX_EFX_SEND     0x02 /* 14bit signed Q7 dB */
#define UAC8_MIX_PAN          0x04 /* 0..100 (50=Center) */
#define UAC8_MIX_FADER        0x05 /* 14bit signed Q7 dB */
#define UAC8_DAW_PHASE        0x07 /* Grp 0x30 ch 0..19, 0..1 */

/* Grp 0x40 (MASTER / OUTPUT) */
#define UAC8_MST_MUTE         0x00 /* ch 0..9, 0..1 */
#define UAC8_MST_LOOPBACK     0x01 /* ch 0, 0=OFF, 1=ON */
#define UAC8_MST_PHONES2_SRC  0x02 /* ch 0, 0..4 */
#define UAC8_MST_EFX_RET_MUTE 0x03 /* ch 0..9, 0..1 */
#define UAC8_MST_EFX_RET      0x04 /* ch 0..9, 14bit signed Q7 dB */
#define UAC8_MST_FADER        0x07 /* ch 0..9, 14bit signed Q7 dB */

/* Grp 0x50 (EFFECT) */
#define UAC8_EFX_ON           0x00 /* ch 0, 0..1 */
#define UAC8_EFX_TYPE         0x01 /* ch 0, 0..7 */

/* Grp 0x60 / 0x61 (SYSTEM / GLOBAL) */
#define UAC8_SYS_SAMPLERATE   0x00 /* 1..6 -> 44.1k..192k */
#define UAC8_SYS_CLOCK        0x01 /* 0=INTERNAL, 1=S/PDIF, 2=ADAT, 3=WORD CLOCK */
#define UAC8_GLB_LOOPBACK     0x00
#define UAC8_GLB_UPSAMPLING   0x01
#define UAC8_GLB_PHONE2_SRC   0x12 /* ch 0, 0..4 */
#define UAC8_GLB_POWER_MGMT   0x14 /* ch 0, 0=OFF, 1=ON */

/* Q7 dB 定数 (1dB = 128) */
#define UAC8_Q7_INF           (-8128) /* (64, 64) = -inf */
#define UAC8_Q7_MIN_AUDIBLE   (-8064) /* -63.0 dB */
#define UAC8_Q7_ZERO_DB       (0)     /*   0.0 dB */
#define UAC8_Q7_MAX_DB        (768)   /*  +6.0 dB */

#define UAC8_UI_FADER_MAX     200
#define UAC8_UI_FADER_ZERO    150

static inline int16_t uac8_decode_q7(uint8_t v1, uint8_t v2)
{
    uint16_t u14 = ((uint16_t)(v1 & 0x7F)) | (((uint16_t)(v2 & 0x7F)) << 7);
    return (u14 & 0x2000) ? (int16_t)(u14 | 0xC000) : (int16_t)u14;
}

static inline void uac8_encode_q7(int16_t q7, uint8_t *v1, uint8_t *v2)
{
    if (q7 <= UAC8_Q7_INF) q7 = UAC8_Q7_INF;
    if (q7 > UAC8_Q7_MAX_DB) q7 = UAC8_Q7_MAX_DB;
    uint16_t u14 = ((uint16_t)q7) & 0x3FFF;
    *v1 = (uint8_t)(u14 & 0x7F);
    *v2 = (uint8_t)((u14 >> 7) & 0x7F);
}

typedef struct {
    uint8_t mute;
    uint8_t solo;
    uint8_t pan;      /* 0..100, 50=Center */
    int16_t fader_q7; /* -8128..768 */
} uac8_strip_t;

typedef struct {
    uint8_t gain[UAC8_NUM_ANALOG_IN];
    uint8_t locut[UAC8_NUM_ANALOG_IN];
    uint8_t hiz[2];
    uint8_t phantom48v[2];
    uint8_t auto_link[UAC8_NUM_ANALOG_IN];
    uint8_t pad;
    uint8_t phase[UAC8_NUM_HW_CH];
    int16_t efx_send_q7[UAC8_NUM_HW_CH];

    uint8_t daw_phase[UAC8_NUM_DAW_CH];
    int16_t daw_efx_send_q7[UAC8_NUM_DAW_CH];

    uac8_strip_t bus_in[UAC8_NUM_BUSES][UAC8_NUM_HW_CH];
    uac8_strip_t bus_daw[UAC8_NUM_BUSES][UAC8_NUM_DAW_CH];

    int16_t master_fader_q7[UAC8_NUM_BUSES];
    uint8_t master_mute[UAC8_NUM_BUSES];
    int16_t efx_return_q7[UAC8_NUM_BUSES];
    uint8_t efx_ret_mute[UAC8_NUM_BUSES];
    uint8_t power_mgmt;
    uint8_t phones2_src;

    uint8_t efx_on;
    uint8_t efx_type; /* 0..7 */
    uint8_t sample_rate;
    uint8_t clock_src;
    uint8_t loopback;
    uint8_t upsampling;

    uint8_t meter_raw[UAC8_METER_BYTES];
    uint8_t meter_peak[UAC8_METER_BYTES];
    bool    clip_latched[UAC8_NUM_ANALOG_IN];
} uac8_state_t;

#endif /* UAC8_PROTO_H */
