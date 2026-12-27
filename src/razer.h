/* razer.h - Razer HID control (90-byte feature reports), any device.
 *
 * Devices are found automatically: every VID 1532 USB device with a 91-byte HID feature report is
 * grouped by its physical USB device, classified (mouse / keyboard / other) from its HID collections,
 * and probed at runtime for battery, polling-rate command and lighting zones.
 * razer.c: discovery and HID transport (Windows). razer_proto.c: reports and commands, portable C that
 * only talks through rz_cmd_ex (unit-tested on any host, tests/unit.c).
 * Protocol notes: docs/PROTOCOL.md.
 */
#pragma once
#include <stdint.h>
#include <wchar.h>

#define RZ_VID 0x1532
#define RZ_MAX_DEV 8
#define RZ_REPORT_LEN 91   /* report id 0 + 90-byte Razer report */

typedef enum { RZ_OTHER = 0, RZ_MOUSE = 1, RZ_KEYBOARD = 2 } rz_kind;

/* polling command family */
enum { RZ_POLL_NONE = 0, RZ_POLL_HS = 1 /* 00 40/C0, 125-8000 Hz, live + stored slot */, RZ_POLL_LEGACY = 2 /* 00 05/85, 125/500/1000 Hz */ };
/* polling slots (HS only): 0 = live (volatile), 1 = stored (flash, Synapse default) */
enum { RZ_POLL_LIVE = 0, RZ_POLL_STORED = 1 };

typedef struct {
    int probed;            /* 1 once the device answered (a wireless device may be asleep) */
    int fw_major, fw_minor;
    int has_mode;          /* answers Get Device Mode */
    int battery;           /* answers Get Battery Level (or "asleep" through a dongle) */
    int poll;              /* RZ_POLL_* */
    uint32_t regions;      /* Chroma zones (class 0x0F) from Get Chroma Region ID List, bit = zone id */
    uint32_t leds;         /* older LED zones (class 0x03) answering Get LED State, bit = LED id */
} rz_caps;

typedef struct {
    uint16_t pid;
    rz_kind kind;
    char name[64];
    wchar_t path[512];     /* control collection (91-byte feature report) */
    wchar_t parent[200];   /* USB device instance id: groups the collections of one physical device */
    rz_caps caps;
} rz_dev;

/* Device status byte (response byte 0) */
enum { RZ_ST_NEW = 0, RZ_ST_BUSY = 1, RZ_ST_OK = 2, RZ_ST_FAIL = 3, RZ_ST_TIMEOUT = 4, RZ_ST_UNSUPPORTED = 5 };
/* Return codes: 0 = success, 1..5 = device status above, <0 = transport error */
enum { RZ_OK = 0, RZ_E_OPEN = -1, RZ_E_IO = -2, RZ_E_NORESP = -3, RZ_E_ARG = -4 };

/* Chroma zone ids (class 0x0F regions and class 0x03 LED ids share the numbering) */
enum { RZ_REGION_ALL = 0, RZ_REGION_SCROLL = 1, RZ_REGION_LOGO = 4, RZ_REGION_BACKLIGHT = 5 };
enum { RZ_FX_OFF = 0, RZ_FX_STATIC = 1 };

extern int rz_verbose;

int rz_find(rz_dev *out, int max);            /* all controllable devices, mice first; caps not probed */
const char *rz_kind_name(rz_kind k);
const char *rz_strerr(int rc);

int rz_path_pid(const wchar_t *path);         /* USB PID from a "VID_1532&PID_xxxx" path (any case), -1 if not Razer */

/* One transaction: send, wait, read back. Serialized across threads and processes (razer-tray and
 * razerctl share the named mutex Global\RazerTray.HID). Device handles stay open until rz_close(). */
int rz_cmd(const rz_dev *d, uint8_t size, uint8_t cls, uint8_t id,
           const uint8_t *args, int nargs, uint8_t *resp /* 80 bytes or NULL */);
int rz_cmd_ex(const rz_dev *d, uint8_t size, uint8_t cls, uint8_t id,
              const uint8_t *args, int nargs, uint8_t *resp, int *resp_size);
void rz_close(void);                           /* close the device handles rz_cmd_ex keeps open */

/* request report: tid, size, class, id, args and checksum (byte 89 = XOR of bytes 3..88) */
void rz_report(uint8_t req[RZ_REPORT_LEN], uint8_t tid, uint8_t size, uint8_t cls, uint8_t id,
               const uint8_t *args, int nargs);
uint8_t rz_crc(const uint8_t req[RZ_REPORT_LEN]);

/* Fill d->caps. Returns RZ_OK, or RZ_ST_TIMEOUT when a wireless device is asleep (probe again later). */
int rz_probe(rz_dev *d);

int rz_battery(const rz_dev *d, int *pct);       /* 0..100 */
int rz_charging(const rz_dev *d, int *state);    /* 0 none/full, 1 charging, 4 fast, 5 full-charging, 6 limit */
int rz_firmware(const rz_dev *d, int *major, int *minor);
int rz_get_mode(const rz_dev *d, int *mode);     /* 0 normal, 3 driver (Synapse) */
int rz_set_mode(const rz_dev *d, int mode);

/* Polling rate. The slot only matters for HS devices; legacy devices have a single setting. */
int rz_get_poll(const rz_dev *d, int slot, int *hz);
int rz_set_poll(const rz_dev *d, int slot, int hz);
int rz_poll_rates(const rz_dev *d, int *rates, int max);   /* supported rates, ascending */
int rz_poll_fit(const rz_dev *d, int hz);                   /* best supported rate <= hz (or the lowest) */
int rz_poll_supported(int hz);                              /* any known rate */
/* Set only if it differs; falls back to lower rates if the device rejects one. *applied = rate now set. */
int rz_ensure_poll(const rz_dev *d, int slot, int hz, int *changed, int *applied);

/* Lighting on every zone the device reports, writing only what differs. */
int rz_ensure_static(const rz_dev *d, uint8_t r, uint8_t g, uint8_t b, int b255, int *changed);
int rz_ensure_off(const rz_dev *d, int *changed);
int rz_has_lighting(const rz_dev *d);
int rz_parse_rgb(const char *s);              /* "RRGGBB" or "#RRGGBB" -> 0xRRGGBB, -1 if it is no colour */

/* single-zone helpers (razerctl) */
int rz_get_effect(const rz_dev *d, int region, uint8_t *effect, uint8_t rgb[3]);
int rz_get_brightness(const rz_dev *d, int region, int *b255);
