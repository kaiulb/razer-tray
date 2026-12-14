/* razer.h - minimal Razer HID control (90-byte feature reports).
 *
 * Protocol notes: docs/PROTOCOL.md.
 */
#pragma once
#include <windows.h>
#include <stdint.h>

#define RZ_VID 0x1532

typedef enum { RZ_MOUSE = 0, RZ_KEYBOARD = 1 } rz_kind;

typedef struct {
    uint16_t pid;
    rz_kind kind;
    int wireless;        /* reached through a dongle: longer waits, status 4 = device asleep/off */
    const char *name;
} rz_model;

typedef struct {
    const rz_model *model;
    wchar_t path[512];
} rz_dev;

/* Device status byte (response byte 0) */
enum { RZ_ST_NEW = 0, RZ_ST_BUSY = 1, RZ_ST_OK = 2, RZ_ST_FAIL = 3, RZ_ST_TIMEOUT = 4, RZ_ST_UNSUPPORTED = 5 };

/* Return codes: 0 = success, 1..5 = device status above, <0 = transport error */
enum { RZ_OK = 0, RZ_E_OPEN = -1, RZ_E_IO = -2, RZ_E_NORESP = -3, RZ_E_ARG = -4 };

/* Chroma */
enum { RZ_REGION_ALL = 0, RZ_REGION_BACKLIGHT = 5 };
enum { RZ_FX_OFF = 0, RZ_FX_STATIC = 1 };

extern const rz_model rz_models[];
extern int rz_verbose;

int rz_find(rz_dev *out, int max);              /* control interfaces of known models, returns count */
const rz_dev *rz_pick(const rz_dev *devs, int n, rz_kind kind); /* wired before wireless */
const char *rz_strerr(int rc);

int rz_cmd(const rz_dev *d, uint8_t size, uint8_t cls, uint8_t id,
           const uint8_t *args, int nargs, uint8_t *resp /* 80 bytes or NULL */);

int rz_battery(const rz_dev *d, int *pct);       /* 0..100 */
int rz_charging(const rz_dev *d, int *state);    /* 0 none/full, 1 charging, 4 fast, 5 full-charging, 6 limit */
/* Polling profile slots: 0 = live (volatile, lost on replug/power cycle), 1 = stored (flash, Synapse default) */
enum { RZ_POLL_LIVE = 0, RZ_POLL_STORED = 1 };
int rz_get_poll(const rz_dev *d, int slot, int *hz);
int rz_set_poll(const rz_dev *d, int slot, int hz);
int rz_poll_supported(int hz);
int rz_get_mode(const rz_dev *d, int *mode);     /* 0 normal, 3 driver (Synapse) */
int rz_set_mode(const rz_dev *d, int mode);
int rz_firmware(const rz_dev *d, int *major, int *minor);
int rz_get_effect(const rz_dev *d, int region, uint8_t *effect, uint8_t rgb[3]);
int rz_set_static(const rz_dev *d, int region, uint8_t r, uint8_t g, uint8_t b);
int rz_set_off(const rz_dev *d, int region);
int rz_get_brightness(const rz_dev *d, int region, int *b255);
int rz_set_brightness(const rz_dev *d, int region, int b255);

/* High-level: make the keyboard static white at full brightness, writing only what differs.
 * Returns 0 on success; *changed set to 1 if anything was written. */
int rz_ensure_static(const rz_dev *d, uint8_t r, uint8_t g, uint8_t b, int b255, int *changed);
/* Set polling rate in a slot only if it differs. Writing the stored slot also changes the live rate. */
int rz_ensure_poll(const rz_dev *d, int slot, int hz, int *changed);
