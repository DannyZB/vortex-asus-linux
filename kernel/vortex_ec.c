// SPDX-License-Identifier: GPL-2.0-only
/*
 * vortex_ec — fans of the ASUS Vivobook Pro 15 OLED N6506MJ or N6506MV (matching BIOS .313, EC 18.239).
 *
 * hwmon "vortex" (channels: 1 = CPU, 2 = GPU):
 *   fanN_input   RPM from the EC RAM window (F0TS/F1TS = tach period; RPM = 2155700 / period)
 *   fanN_label   "CPU" / "GPU"
 *   pwmN         0..255 (cached; sent to the EC only while pwmN_enable = 1)
 *   pwmN_enable  1 = manual (our PWM), 2 = EC auto (default)
 *   keepalive    service heartbeat (write any value); any write to pwmN / pwmN_enable is a heartbeat too
 * Platform device (/sys/devices/platform/vortex_ec/):
 *   ec_manual    (root only) read the manual-mode flag of both fans from the EC: "cpu=0 gpu=0"
 *
 * Return to EC auto (both fans, like Windows ReleaseAll: select → manual 0 → PWM 0,
 * then verify 0xDD [02 31 00] = 0; one retry on failure):
 *   no heartbeat for 10 s; CPU ≥ 98 °C; CPU temperature sensor error; write error; verify error;
 *   module unload; before suspend/hibernate (PM notifier, before tasks are frozen); reboot/power-off.
 *   Manual mode cannot be enabled during sleep or once shutdown has started (-EBUSY).
 * Every 10 s the watchdog checks the manual flag in the EC; if the EC went back to auto by itself, it records that
 * (pwmN_enable = 2) and leaves the rest to the service. If the EC is in manual mode but the RPM is far off the T4 table
 * for the set PWM (unchanged for ≥ 5 s), a warning is logged (once per mismatch).
 * In manual mode the current PWM is re-sent to the EC every 30 s (select → manual 1 → PWM, like Windows),
 * even if unchanged. If the EC was left in manual mode from a previous run, the module returns it to auto on load.
 *
 * Both on load and after resume, control requires an exact table and both manual flags.
 * A timeout leaves RPM available. Requests for firmware mode can retry that check.
 * Reading ec_manual and checking the table use the fan selector. Any leftover manual
 * override is released and both flags are checked again before manual control is allowed.
 *
 * EC commands go only through the EC's second interface, AEI 0x25C/0x25D, with the same byte sequence as the
 * vendor driver (docs/hardware.md). Allow-lists: read 0xBB [50], 0xDD [02 30|31 00], XRAM 0x80 [hi lo];
 * write 0xDD [82 32 N] (N = 0..1), [82 31 0|1], [82 35 0..255]. Never 0xA7.
 *
 * auto_unclamp (load-time parameter, default 0): works around the EC battery-clamp bug of this firmware (after some
 * cold starts on battery the EC sends all CPU power limits 8x too low, see docs/hardware.md). With 1, after probe a
 * background work item (never blocks init) does at most ONE attempt per module load:
 *   signature 0x0420-0x0423 = 00 00 00 01 ? -> reset (0x0423 := 00) + kick (0x91A2 |= 0x80) in one aei_lock hold
 *   -> wait for 0x0423 = 08 (<= 10 s) -> wait for the limit re-send (0x0410 changes, <= 3 s) -> verify: units
 *   03 0e 0a 08, PECI completion code 0x0405 = 40, sent limit within the firmware-table bounds.
 *   Any deviation: rollback 0x0423 -> 01 if still 00, status "failed".
 *   The only XRAM writes (AEI 0x81) the module can issue: 0x0423 := 00/01 and 0x91A2 := (byte read under the same
 *   lock) | 0x80. aei_lock is taken per step, so fan control keeps the ports.
 *   Result: /sys/devices/platform/vortex_ec/unclamp_status = disabled | pending | not-needed | ok | failed |
 *   unavailable (no EC port access, e.g. another driver holds 0x25C-0x25D: nothing was read or written),
 *   plus one kernel log line with the values. Works on battery and on AC.
 *
 * The module requires an exact board/BIOS pair and EC 18.239 (DMI). On MV auto_unclamp is rejected
 * before any port access. It is never auto-loaded by hardware match.
 */
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/hwmon.h>
#include <linux/dmi.h>
#include <linux/acpi.h>
#include <linux/io.h>
#include <linux/ioport.h>
#include <linux/delay.h>
#include <linux/mutex.h>
#include <linux/moduleparam.h>
#include <linux/sysfs.h>
#include <linux/slab.h>
#include <linux/workqueue.h>
#include <linux/jiffies.h>
#include <linux/thermal.h>
#include <linux/suspend.h>
#include <linux/reboot.h>
#include "vortex_control.h"

/* ---- EC RAM window (RPM) ---- */
#define VORTEX_WIN_PHYS		0xFE0D03E8UL
#define VORTEX_WIN_LEN		4
#define VORTEX_GLK_TIMEOUT_MS	100
#define VORTEX_TACH_K		2155700U	/* RPM = K / period (docs/hardware.md) */

/* ---- AEI ---- */
#define AEI_DATA		0x25C
#define AEI_CMD			0x25D
#define AEI_OBF			0x01
#define AEI_IBF			0x02
#define AEI_POLL_US		100
#define AEI_IBF_TRIES		1000	/* ≈ 100 ms */
#define AEI_FLUSH_TRIES		16	/* at most 16 reads of a stale reply, then error */
#define AEI_OBF_TRIES		50	/* ≈ 5 ms */
#define AEI_ATTEMPTS		2
#define AEI_PREFIX		0xFF

/* ---- HealthyTable ---- */
#define HT_ITEM_COUNT		0x30
#define HT_ITEM_MANUAL		0x31
#define HT_ITEM_SELECT		0x32
#define HT_ITEM_PWM		0x35

/* ---- watchdog ---- */
#define PULSE_TIMEOUT		(10 * HZ)
#define CPU_LIMIT_MC		98000
#define WATCH_PERIOD		HZ
#define VERIFY_PERIOD		(10 * HZ)
#define REAPPLY_PERIOD		(30 * HZ)
#define SETTLE_TIME		(5 * HZ)	/* after a PWM change, do not check RPM before this */
#define PWM_DEFAULT		255	/* if the service enables manual mode without setting PWM: full speed */

#define ENABLE_MANUAL		1
#define ENABLE_AUTO		2

/* hwmon channel → HealthyTable fan index (tests T1/T2: HT 1 = CPU, HT 0 = GPU). */
static const u8 ht_index[VORTEX_FANS] = { 1, 0 };
static const char * const fan_name[VORTEX_FANS] = { "CPU", "GPU" };

/*
 * Table T4 (docs/hardware.md): PWM → steady-state RPM. Linear between points.
 * PWM 1..25 was never measured, so RPM is not checked there.
 */
#define T4_POINTS	12
static const u8 t4_pwm[T4_POINTS] = { 0, 26, 38, 51, 64, 77, 89, 102, 128, 153, 191, 255 };
static const u16 t4_rpm[VORTEX_FANS][T4_POINTS] = {
	{ 0, 690, 1105, 1510, 1880, 2235, 2560, 2900, 3490, 4030, 4755, 5900 },	/* CPU */
	{ 0, 845, 1335, 1830, 2315, 2790, 3205, 3655, 4460, 5200, 6195, 7790 },	/* GPU */
};

static DEFINE_MUTEX(aei_lock);

struct vortex {
	struct device *dev;
	void __iomem *win;
	struct vortex_control control;	/* protected by ctl after registration */
	unsigned long retry_after;

	struct mutex ctl;		/* state + EC command sequences */
	bool manual[VORTEX_FANS];
	u8 pwm[VORTEX_FANS];
	bool written;			/* 0x31/0x35 was written → return to auto on exit/sleep */
	unsigned long last_pulse;
	unsigned long last_verify;
	unsigned long last_apply[VORTEX_FANS];	/* last time PWM was sent to the EC */
	unsigned long pwm_since[VORTEX_FANS];	/* since when PWM has been unchanged */
	bool rpm_warned[VORTEX_FANS];

	struct thermal_zone_device *tz;	/* x86_pkg_temp; looked up when manual mode is enabled */
	struct delayed_work watch_work;
	struct notifier_block pm_nb;
	struct notifier_block reboot_nb;
	bool registered;		/* ports owned, PM and reboot hooks installed */
};

static struct platform_device *vortex_pdev;

#define PU_MULT_ADDR	0x0423		/* RAPL power-unit multiplier in EC XRAM: 00/01 only */
#define PL_REQ_ADDR	0x91A2		/* PL re-send request flags: only bit 7 may be set */
static int __aei_read_xram(u16 addr, u8 *val);
static int __aei_write_fixed(u16 addr, u8 val, u8 read_val);

/* Read 0x0420-0x0423 (units + multiplier). Caller holds aei_lock. */
static int pu_read_state(u8 u[4])
{
	int k, ret;

	for (k = 0; k < 4; k++) {
		ret = __aei_read_xram(0x0420 + k, &u[k]);
		if (ret)
			return ret;
	}
	return 0;
}

/* ================= auto_unclamp ================= */

static bool auto_unclamp;
module_param(auto_unclamp, bool, 0444);
MODULE_PARM_DESC(auto_unclamp, "1 = after load, lift the EC battery power clamp once (reset 0x0423 + kick 0x91A2.7) (default 0)");

enum uc_state { UC_DISABLED, UC_PENDING, UC_NOT_NEEDED, UC_OK, UC_FAILED, UC_UNAVAILABLE };
static const char * const uc_names[] = { "disabled", "pending", "not-needed", "ok", "failed", "unavailable" };
static enum uc_state uc_status = UC_DISABLED;
static bool uc_stop, uc_attempted;
static void uc_work_fn(struct work_struct *w);
static DECLARE_DELAYED_WORK(uc_work, uc_work_fn);

#define UC_POLL_MS	200
#define UC_REREAD_MS	10000		/* wait for 0x0423 = 08 */
#define UC_RESEND_MS	3000		/* then wait for 0x0410 to change */
/* Bounds of the last sent limit (0x0410, 1/8 W units), firmware tables min -10 % / max +10 % (see the n6506mj-ec-clamp analysis). */
#define UC_PL_MIN	180		/* PL1/PL2 (with enable bit): 25..66 W -> 22.5..72.6 W */
#define UC_PL_MAX	581
#define UC_3C_MIN	453		/* idx 0x3C (no enable bit): 63..75 W -> 56.7..82.5 W */
#define UC_3C_MAX	660

static int uc_read(u16 addr, u8 *val)
{
	int ret;

	mutex_lock(&aei_lock);
	ret = __aei_read_xram(addr, val);
	mutex_unlock(&aei_lock);
	return ret;
}

static int uc_read4(u16 addr, u8 b[4])
{
	int k, ret = 0;

	mutex_lock(&aei_lock);
	for (k = 0; k < 4 && !ret; k++)
		ret = __aei_read_xram(addr + k, &b[k]);
	mutex_unlock(&aei_lock);
	return ret;
}

static void uc_finish(enum uc_state st)
{
	WRITE_ONCE(uc_status, st);
}

/* 0x0423 still 00 -> back to 01 (the state before our reset). */
static void uc_rollback(const char *why)
{
	u8 cur = 0xEE, after = 0xEE;
	int ret = -EIO;

	mutex_lock(&aei_lock);
	if (!__aei_read_xram(PU_MULT_ADDR, &cur) && cur == 0x00) {
		ret = __aei_write_fixed(PU_MULT_ADDR, 0x01, cur);
		__aei_read_xram(PU_MULT_ADDR, &after);
	}
	mutex_unlock(&aei_lock);
	pr_warn("vortex_ec: auto_unclamp FAILED (%s); rollback 0x0423: was %02x, write ret %d, now %02x\n",
		why, cur, ret, after);
}

static void uc_work_fn(struct work_struct *w)
{
	u8 u[4], p0[4], p[4], cc = 0xEE, mult = 0xEE, req = 0xEE, chk = 0xEE;
	unsigned int t, val, en;
	int ret;

	/* 1. signature (read-only) */
	if (uc_read4(0x0420, u)) {
		pr_warn("vortex_ec: auto_unclamp: cannot read the signature - nothing written\n");
		uc_finish(UC_FAILED);
		return;
	}
	if (u[0] || u[1] || u[2] || u[3] != 0x01) {
		pr_info("vortex_ec: auto_unclamp: not needed (0x0420-0x0423 = %02x %02x %02x %02x)\n",
			u[0], u[1], u[2], u[3]);
		uc_finish(UC_NOT_NEEDED);
		return;
	}

	/* 2. reset + kick in one aei_lock hold, re-checking everything under the lock */
	mutex_lock(&aei_lock);
	ret = pu_read_state(u);
	if (!ret)
		ret = __aei_read_xram(0x0410, &p0[0]) ?: __aei_read_xram(0x0411, &p0[1]) ?:
		      __aei_read_xram(0x0412, &p0[2]) ?: __aei_read_xram(0x0413, &p0[3]);
	if (ret || uc_attempted || u[0] || u[1] || u[2] || u[3] != 0x01) {
		mutex_unlock(&aei_lock);
		pr_warn("vortex_ec: auto_unclamp: state changed or already attempted (ret %d) - nothing written\n", ret);
		uc_finish(UC_FAILED);
		return;
	}
	uc_attempted = true;
	ret = __aei_write_fixed(PU_MULT_ADDR, 0x00, u[3]);
	if (!ret)
		ret = __aei_read_xram(PU_MULT_ADDR, &mult);
	if (!ret && mult == 0x00) {
		ret = __aei_read_xram(PL_REQ_ADDR, &req);
		if (!ret && !(req & 0x80))
			ret = __aei_write_fixed(PL_REQ_ADDR, req | 0x80, req);
	}
	mutex_unlock(&aei_lock);
	if (ret || mult != 0x00) {
		uc_rollback(ret ? "reset/kick write error" : "0x0423 read-back is not 00");
		uc_finish(UC_FAILED);
		return;
	}
	pr_info("vortex_ec: auto_unclamp: clamp signature found; reset 0x0423 01->00, kick 0x91A2 %02x->%02x\n",
		req, req | 0x80);

	/* 3. wait for the EC to re-read the units (0x0423 = 08) */
	for (t = 0; ; t += UC_POLL_MS) {
		if (READ_ONCE(uc_stop)) {
			uc_rollback("module unload");
			uc_finish(UC_FAILED);
			return;
		}
		msleep(UC_POLL_MS);
		if (uc_read(PU_MULT_ADDR, &mult))
			mult = 0xEE;
		if (mult != 0x00 || t >= UC_REREAD_MS)
			break;
	}
	if (mult == 0x00) {
		uc_rollback("EC did not re-read the units within 10 s");
		uc_finish(UC_FAILED);
		return;
	}
	if (mult != 0x08) {
		pr_warn("vortex_ec: auto_unclamp FAILED: EC set 0x0423 = %02x (01 = PECI failed again, else garbage) - B1 needed\n",
			mult);
		uc_finish(UC_FAILED);
		return;
	}

	/* 4. wait for the limit re-send (0x0410 changes), then verify units, completion code and the sent limit */
	for (t = 0; t < UC_RESEND_MS; t += UC_POLL_MS) {
		if (!uc_read4(0x0410, p) && memcmp(p, p0, 4))
			break;
		if (READ_ONCE(uc_stop))
			break;
		msleep(UC_POLL_MS);
	}
	if (uc_read4(0x0420, u) || uc_read(0x0405, &cc) || uc_read4(0x0410, p) || uc_read(0x0428, &chk)) {
		pr_warn("vortex_ec: auto_unclamp FAILED: EC read error during verification - B1 needed\n");
		uc_finish(UC_FAILED);
		return;
	}
	val = (p[1] & 0x7f) << 8 | p[0];
	en = p[1] >> 7;
	if (!memcmp(p, p0, 4) || u[0] != 0x03 || u[1] != 0x0e || u[2] != 0x0a || u[3] != 0x08 || cc != 0x40 ||
	    (en && (val < UC_PL_MIN || val > UC_PL_MAX)) || (!en && (val < UC_3C_MIN || val > UC_3C_MAX))) {
		pr_warn("vortex_ec: auto_unclamp FAILED verification - B1 needed: units %02x %02x %02x %02x, cc %02x, 0x0410 = %02x %02x (%u units, en %u, %s), 0x0428 = %02x\n",
			u[0], u[1], u[2], u[3], cc, p[0], p[1], val, en,
			memcmp(p, p0, 4) ? "re-sent" : "NOT re-sent", chk);
		uc_finish(UC_FAILED);
		return;
	}
	pr_info("vortex_ec: auto_unclamp OK: units %02x %02x %02x %02x, cc %02x, last sent %u.%03u W (%s), 0x0428 = %02x\n",
		u[0], u[1], u[2], u[3], cc, val / 8, (val % 8) * 125, en ? "PL1/PL2" : "idx 0x3C", chk);
	uc_finish(UC_OK);
}

static void vortex_unclamp_start(bool ports_ok)
{
	if (!auto_unclamp)
		return;
	if (!ports_ok) {
		pr_warn("vortex_ec: auto_unclamp: AEI ports not available - nothing done\n");
		uc_finish(UC_UNAVAILABLE);
		return;
	}
	WRITE_ONCE(uc_stop, false);
	uc_finish(UC_PENDING);
	queue_delayed_work(system_long_wq, &uc_work, 0);	/* up to ~13 s of polling: long wq */
}

static void vortex_unclamp_stop(void)
{
	WRITE_ONCE(uc_stop, true);
	cancel_delayed_work_sync(&uc_work);	/* waits for a running attempt; it rolls back and exits on uc_stop */
}

static const struct dmi_system_id vortex_dmi[] = {
	{
		.ident = "ASUS Vivobook Pro 15 N6506MJ",
		.matches = {
			DMI_EXACT_MATCH(DMI_SYS_VENDOR, "ASUSTeK COMPUTER INC."),
			DMI_EXACT_MATCH(DMI_BOARD_NAME, "N6506MJ"),
			DMI_EXACT_MATCH(DMI_BIOS_VERSION, "N6506MJ.313"),
			DMI_EXACT_MATCH(DMI_EC_FIRMWARE_RELEASE, "18.239"),
		},
	},
	{
		.ident = "ASUS Vivobook Pro 15 N6506MV",
		.matches = {
			DMI_EXACT_MATCH(DMI_SYS_VENDOR, "ASUSTeK COMPUTER INC."),
			DMI_EXACT_MATCH(DMI_BOARD_NAME, "N6506MV"),
			DMI_EXACT_MATCH(DMI_BIOS_VERSION, "N6506MV.313"),
			DMI_EXACT_MATCH(DMI_EC_FIRMWARE_RELEASE, "18.239"),
		},
	},
	{ }
};
/* No MODULE_DEVICE_TABLE on purpose: never auto-loaded by hardware match, only via /etc/modules-load.d. */

/* ================= EC RAM window ================= */

static int vortex_read_win(struct vortex *v, unsigned int off, u8 *lo, u8 *hi)
{
	u32 handle;

	if (ACPI_FAILURE(acpi_acquire_global_lock(VORTEX_GLK_TIMEOUT_MS, &handle)))
		return -EBUSY;
	*lo = readb(v->win + off);
	*hi = readb(v->win + off + 1);
	acpi_release_global_lock(handle);
	return 0;
}

/* ch: hwmon channel, 0 = CPU (F0TS), 1 = GPU (F1TS). */
static int vortex_read_rpm(struct vortex *v, int ch, long *rpm)
{
	u8 lo, hi;
	u16 val;
	int ret;

	if (ch < 0 || ch >= VORTEX_FANS)
		return -EINVAL;
	ret = vortex_read_win(v, ch * 2, &lo, &hi);
	if (ret)
		return ret;
	val = lo | (hi << 8);
	if (val == 0xFFFF)
		return -EIO;
	*rpm = val ? DIV_ROUND_CLOSEST(VORTEX_TACH_K, val) : 0;
	return 0;
}

/* ================= AEI (0x25C/0x25D), same sequence as the vendor driver ================= */

static void aei_delay(void)
{
	usleep_range(AEI_POLL_US, AEI_POLL_US + 50);
}

static int aei_wait_ibf_clear(void)
{
	int i;

	for (i = 0; i <= AEI_IBF_TRIES; i++) {
		if (!(inb(AEI_CMD) & AEI_IBF))
			return 0;
		aei_delay();
	}
	return -ETIMEDOUT;
}

static int aei_flush_obf(void)
{
	int i;

	for (i = 0; i < AEI_FLUSH_TRIES; i++) {
		if (!(inb(AEI_CMD) & AEI_OBF))
			return 0;
		(void)inb(AEI_DATA);
		aei_delay();
	}
	return (inb(AEI_CMD) & AEI_OBF) ? -ETIMEDOUT : 0;
}

static int aei_read_resp(u8 *out)
{
	int i;

	for (i = 0; i <= AEI_OBF_TRIES; i++) {
		if (inb(AEI_CMD) & AEI_OBF) {
			*out = inb(AEI_DATA);
			return 0;
		}
		aei_delay();
	}
	return -ETIMEDOUT;
}

static int aei_write_cmd(u8 val)
{
	int ret = aei_wait_ibf_clear();

	if (!ret)
		outb(val, AEI_CMD);
	return ret;
}

static int aei_write_data(u8 val)
{
	int ret = aei_wait_ibf_clear();

	if (!ret)
		outb(val, AEI_DATA);
	return ret;
}

/* One transaction. resp == NULL: no reply (write). Retried only on a reply timeout. */
static int aei_xfer(u8 cmd, const u8 *data, unsigned int len, u8 *resp)
{
	int attempt, i, ret;

	mutex_lock(&aei_lock);
	for (attempt = 0; attempt < AEI_ATTEMPTS; attempt++) {
		ret = aei_flush_obf();
		if (!ret)
			ret = aei_write_cmd(AEI_PREFIX);
		if (!ret)
			ret = aei_write_cmd(cmd);
		for (i = 0; i < len && !ret; i++)
			ret = aei_write_data(data[i]);
		if (!ret)
			ret = aei_wait_ibf_clear();
		if (ret || !resp)
			break;
		ret = aei_read_resp(resp);
		if (ret != -ETIMEDOUT)
			break;
	}
	mutex_unlock(&aei_lock);
	return ret;
}

/* EC XRAM read, 0x80 [hi lo] without the 0xFF prefix (as the BIOS does). Caller holds aei_lock. */
static int __aei_read_xram(u16 addr, u8 *val)
{
	u8 q[2] = { addr >> 8, addr & 0xFF };
	int attempt, i, ret;

	lockdep_assert_held(&aei_lock);
	for (attempt = 0; attempt < AEI_ATTEMPTS; attempt++) {
		ret = aei_flush_obf();
		if (!ret)
			ret = aei_write_cmd(0x80);
		for (i = 0; i < 2 && !ret; i++)
			ret = aei_write_data(q[i]);
		if (!ret)
			ret = aei_wait_ibf_clear();
		if (!ret)
			ret = aei_read_resp(val);
		if (ret != -ETIMEDOUT)
			break;
	}
	return ret;
}

/*
 * The only XRAM writes in this driver (AEI 0x81). Hard whitelist:
 *   0x0423 (RAPL power-unit multiplier) := 0x00 or 0x01;
 *   0x91A2 (PL re-send request flags)   := exactly read_val | 0x80, where read_val is the byte read under the
 *                                          same aei_lock hold and has bit 7 clear (bits 0-6 written back unchanged).
 * Sequence as used by the BIOS: cmd 0x81, data hi, data lo, data value; no reply. Single attempt.
 * Caller holds aei_lock and has already checked the preconditions.
 */
static int __aei_write_fixed(u16 addr, u8 val, u8 read_val)
{
	int ret;

	lockdep_assert_held(&aei_lock);
	if (!((addr == PU_MULT_ADDR && val <= 0x01) ||
	      (addr == PL_REQ_ADDR && !(read_val & 0x80) && val == (read_val | 0x80))))
		return -EINVAL;
	ret = aei_flush_obf();
	if (!ret)
		ret = aei_write_cmd(0x81);
	if (!ret)
		ret = aei_write_data(addr >> 8);
	if (!ret)
		ret = aei_write_data(addr & 0xFF);
	if (!ret)
		ret = aei_write_data(val);
	if (!ret)
		ret = aei_wait_ibf_clear();
	return ret;
}

/* ================= HealthyTable: allow-lists ================= */

/* Require the measured protocol version before every 0xDD on these two .313 builds. */
static int ht_ready(void)
{
	static const u8 q[] = { 0x50 };
	u8 ver = 0;
	int ret = aei_xfer(0xBB, q, sizeof(q), &ver);

	if (ret)
		return ret;
	return ver == 0x12 ? 0 : -EPROTO;
}

/* Read: only 0x30 (fan count) and 0x31 (manual flag of the selected fan). */
static int ht_read(u8 item, u8 *val)
{
	u8 q[3] = { 0x02, item, 0x00 };
	int ret;

	if (item != HT_ITEM_COUNT && item != HT_ITEM_MANUAL)
		return -EPERM;
	ret = ht_ready();
	return ret ? ret : aei_xfer(0xDD, q, sizeof(q), val);
}

/* Write: only 0x32 (0..1), 0x31 (0/1), 0x35 (0..255). */
static int ht_write(struct vortex *v, u8 item, u8 val)
{
	u8 q[3] = { 0x82, item, val };
	int ret;

	switch (item) {
	case HT_ITEM_SELECT:
		if (val >= VORTEX_FANS)
			return -EINVAL;
		break;
	case HT_ITEM_MANUAL:
		if (val > 1)
			return -EINVAL;
		v->written = true;	/* set before sending: even on failure we will return to auto later */
		break;
	case HT_ITEM_PWM:
		v->written = true;
		break;
	default:
		return -EPERM;
	}
	ret = ht_ready();
	return ret ? ret : aei_xfer(0xDD, q, sizeof(q), NULL);
}

/* Fan manual flag as reported by the EC (select + read 02 31). Under v->ctl. */
static int ht_get_manual(struct vortex *v, int ch, u8 *mode)
{
	int ret = ht_write(v, HT_ITEM_SELECT, ht_index[ch]);

	if (!ret)
		ret = ht_read(HT_ITEM_MANUAL, mode);
	if (!ret && *mode > 1)
		return -EPROTO;
	return ret;
}

/* Like SetAll on Windows: select → manual 1 → PWM. Under v->ctl. */
static int ht_apply(struct vortex *v, int ch)
{
	int ret = ht_write(v, HT_ITEM_SELECT, ht_index[ch]);

	if (!ret)
		ret = ht_write(v, HT_ITEM_MANUAL, 1);
	if (!ret)
		ret = ht_write(v, HT_ITEM_PWM, v->pwm[ch]);
	v->last_apply[ch] = jiffies;
	return ret;
}

/* Expected RPM for a PWM from table T4; -1 = not measured (PWM 1..25). */
static long t4_expected(int ch, u8 pwm)
{
	int i;

	if (pwm == 0)
		return 0;
	if (pwm < t4_pwm[1])
		return -1;
	for (i = 1; i < T4_POINTS - 2 && pwm > t4_pwm[i + 1]; i++)
		;
	return t4_rpm[ch][i] + (long)(t4_rpm[ch][i + 1] - t4_rpm[ch][i]) * (pwm - t4_pwm[i]) /
	       (t4_pwm[i + 1] - t4_pwm[i]);
}

/* RPM vs table T4: PWM 0 → at most 500; otherwise 60–150 % of expected. Under v->ctl. */
static void vortex_check_rpm(struct vortex *v, int ch)
{
	long exp, rpm;
	bool bad;

	if (time_before(jiffies, v->pwm_since[ch] + SETTLE_TIME))
		return;
	exp = t4_expected(ch, v->pwm[ch]);
	if (exp < 0 || vortex_read_rpm(v, ch, &rpm))
		return;
	dev_dbg(v->dev, "%s fan: PWM %u check: expected ~%ld, got %ld RPM\n",
		fan_name[ch], v->pwm[ch], exp, rpm);
	bad = exp == 0 ? rpm > 500 : (rpm * 10 < exp * 6 || rpm * 10 > exp * 15);
	if (bad && !v->rpm_warned[ch])
		dev_warn(v->dev, "%s fan: PWM %u (%u%%), expected ~%ld RPM but got %ld; the EC may have lost the setting\n",
			 fan_name[ch], v->pwm[ch], DIV_ROUND_CLOSEST(v->pwm[ch] * 100, 255), exp, rpm);
	else if (!bad && v->rpm_warned[ch])
		dev_info(v->dev, "%s fan: RPM matches PWM again (%ld RPM)\n", fan_name[ch], rpm);
	v->rpm_warned[ch] = bad;
}

/* ================= return to auto ================= */

/* Like Windows ReleaseAll, plus a check that 02 31 = 0. Under v->ctl. */
static int vortex_release_once(struct vortex *v, const char *why)
{
	int ch, ret, err = 0;
	u8 mode;

	for (ch = 0; ch < VORTEX_FANS; ch++) {
		ret = ht_write(v, HT_ITEM_SELECT, ht_index[ch]);
		if (!ret)
			ret = ht_write(v, HT_ITEM_MANUAL, 0);
		if (!ret)
			ret = ht_write(v, HT_ITEM_PWM, 0);
		if (ret)
			err = ret;
		v->manual[ch] = false;
		if (ch + 1 < VORTEX_FANS)
			msleep(20);
	}
	for (ch = 0; ch < VORTEX_FANS; ch++) {
		mode = 0xEE;
		ret = ht_get_manual(v, ch, &mode);
		dev_info(v->dev, "EC auto (%s): %s fan, manual flag = %u, ret = %d\n",
			 why, fan_name[ch], mode, ret);
		if (!err && (ret || mode != 0))
			err = ret ? ret : -EIO;
	}
	return err;
}

static int vortex_release_locked(struct vortex *v, const char *why)
{
	if (!v->written)
		return 0;
	if (vortex_release_once(v, why) && vortex_release_once(v, "retry")) {
		v->control.error = -EIO;
		v->retry_after = jiffies + 2 * HZ;
		dev_crit(v->dev, "WARNING: manual mode may still be active. See docs/recovery.md\n");
		return -EIO;
	}
	v->written = false;
	return 0;
}

/* Sleep / reboot / unload: block manual mode, stop the watchdog, return to auto. */
static void vortex_release_final(struct vortex *v, const char *why)
{
	mutex_lock(&v->ctl);
	v->control.blocked = true;
	mutex_unlock(&v->ctl);
	cancel_delayed_work_sync(&v->watch_work);
	mutex_lock(&v->ctl);
	if (!v->control.error)
		vortex_release_locked(v, why);
	else if (v->written && vortex_recheck(&v->control, v))
		dev_crit(v->dev, "%s: could not confirm firmware control\n", why);
	mutex_unlock(&v->ctl);
}

static bool vortex_any_manual(struct vortex *v)
{
	int ch;

	for (ch = 0; ch < VORTEX_FANS; ch++)
		if (v->manual[ch])
			return true;
	return false;
}

/* ================= watchdog ================= */

static void vortex_watch_fn(struct work_struct *w)
{
	struct vortex *v = container_of(to_delayed_work(w), struct vortex, watch_work);
	const char *why = NULL;
	int ch, mc = 0, ret;
	u8 mode;

	mutex_lock(&v->ctl);
	if (v->control.blocked || !vortex_any_manual(v))
		goto out;

	ret = thermal_zone_get_temp(v->tz, &mc);
	if (ret)
		why = "CPU temperature sensor error";
	else if (mc >= CPU_LIMIT_MC)
		why = "CPU ≥ 98 °C";
	else if (time_after(jiffies, v->last_pulse + PULSE_TIMEOUT))
		why = "no service heartbeat for 10 s";

	if (!why && time_after_eq(jiffies, v->last_verify + VERIFY_PERIOD)) {
		v->last_verify = jiffies;
		for (ch = 0; ch < VORTEX_FANS && !why; ch++) {
			if (!v->manual[ch])
				continue;
			mode = 0xEE;
			if (ht_get_manual(v, ch, &mode)) {
				why = "manual mode verify error";
			} else if (mode == 0) {
				v->manual[ch] = false;
				dev_warn(v->dev, "%s fan: the EC returned to auto by itself (pwm_enable = 2)\n", fan_name[ch]);
			} else {
				vortex_check_rpm(v, ch);
			}
		}
	}

	/* Every 30 s re-send the current PWM, like the Windows program. */
	for (ch = 0; ch < VORTEX_FANS && !why; ch++) {
		if (!v->manual[ch] || time_before(jiffies, v->last_apply[ch] + REAPPLY_PERIOD))
			continue;
		dev_dbg(v->dev, "%s fan: re-sending PWM %u\n", fan_name[ch], v->pwm[ch]);
		if (ht_apply(v, ch))
			why = "PWM re-send error";
	}

	if (why) {
		dev_warn(v->dev, "watchdog: %s (CPU %d °C), returning to EC auto\n", why, mc / 1000);
		vortex_release_locked(v, why);
	} else if (vortex_any_manual(v)) {
		schedule_delayed_work(&v->watch_work, WATCH_PERIOD);
	}
out:
	mutex_unlock(&v->ctl);
}

static int vortex_pm_cb(struct notifier_block *nb, unsigned long ev, void *unused)
{
	struct vortex *v = container_of(nb, struct vortex, pm_nb);

	switch (ev) {
	case PM_SUSPEND_PREPARE:
	case PM_HIBERNATION_PREPARE:
		vortex_release_final(v, "before sleep");
		break;
	case PM_POST_SUSPEND:
	case PM_POST_HIBERNATION:
	case PM_POST_RESTORE:
		mutex_lock(&v->ctl);
		vortex_resume_control(&v->control);
		v->retry_after = jiffies;
		mutex_unlock(&v->ctl);
		break;
	}
	return NOTIFY_DONE;
}

static int vortex_reboot_cb(struct notifier_block *nb, unsigned long ev, void *unused)
{
	struct vortex *v = container_of(nb, struct vortex, reboot_nb);

	vortex_release_final(v, "reboot/power-off");
	return NOTIFY_DONE;
}

/* ================= control ================= */

/*
 * CPU sensor. The x86_pkg_temp_thermal driver may load after this module (systemd-modules-load runs before udev),
 * so it is looked up on every manual-mode enable until found. Under v->ctl.
 */
static struct thermal_zone_device *vortex_get_tz(struct vortex *v)
{
	struct thermal_zone_device *tz;

	if (!v->tz) {
		tz = thermal_zone_get_zone_by_name("x86_pkg_temp");
		if (!IS_ERR(tz))
			v->tz = tz;
	}
	return v->tz;
}

static int vortex_fan_count(struct vortex *v, u8 *count)
{
	lockdep_assert_held(&v->ctl);
	return ht_read(HT_ITEM_COUNT, count);
}

static int vortex_handoff(struct vortex *v, bool manual)
{
	if (manual) {
		dev_warn(v->dev, "found a manual override, returning both fans to auto\n");
		v->written = true;
	}
	return vortex_release_locked(v, "controller check");
}

/* Limit from completion so the second channel cannot repeat a failed probe. */
static void vortex_checked(struct vortex *v, int previous, int result)
{
	v->retry_after = jiffies + 2 * HZ;
	if (!result)
		dev_info(v->dev, "controller verified, both fans in firmware mode\n");
	else if (result != previous)
		dev_warn(v->dev, "controller check failed (%d), manual control disabled\n", result);
}

/* hwmon creates attributes once. Keep the endpoints stable after a timeout. */
static int vortex_control_locked(struct vortex *v, bool request_auto)
{
	lockdep_assert_held(&v->ctl);
	return vortex_access(&v->control, v, request_auto, time_after_eq(jiffies, v->retry_after));
}

static int vortex_set_enable(struct vortex *v, int ch, long val)
{
	int mc = 0, ret;
	u8 mode;

	if (val != ENABLE_MANUAL && val != ENABLE_AUTO)
		return -EINVAL;

	mutex_lock(&v->ctl);
	ret = vortex_control_locked(v, val == ENABLE_AUTO);
	if (ret)
		goto out;
	v->last_pulse = jiffies;
	if (val == ENABLE_AUTO) {
		ret = 0;
		if (!vortex_any_manual(v) && v->written) {
			ret = vortex_release_locked(v, "service retry");
		} else if (v->manual[ch]) {
			v->manual[ch] = false;
			if (!vortex_any_manual(v))
				ret = vortex_release_locked(v, "service");
			else {
				/* this fan only: select → manual 0 → PWM 0 */
				ret = ht_write(v, HT_ITEM_SELECT, ht_index[ch]);
				if (!ret)
					ret = ht_write(v, HT_ITEM_MANUAL, 0);
				if (!ret)
					ret = ht_write(v, HT_ITEM_PWM, 0);
				if (ret)
					vortex_release_locked(v, "write error");
			}
		}
		goto out;
	}

	if (!vortex_get_tz(v) || thermal_zone_get_temp(v->tz, &mc) || mc >= CPU_LIMIT_MC) {
		ret = -EBUSY;		/* no working sensor or at the limit: auto only */
		goto out;
	}
	v->manual[ch] = true;
	v->last_verify = jiffies;
	v->pwm_since[ch] = jiffies;
	v->rpm_warned[ch] = false;
	ret = ht_apply(v, ch);
	if (!ret)
		ret = ht_get_manual(v, ch, &mode);
	if (!ret && mode != 1)
		ret = -EIO;
	if (ret) {
		dev_err(v->dev, "%s fan: write error %d, returning to auto\n", fan_name[ch], ret);
		vortex_release_locked(v, "write error");
		goto out;
	}
	if (!delayed_work_pending(&v->watch_work))
		schedule_delayed_work(&v->watch_work, WATCH_PERIOD);
out:
	mutex_unlock(&v->ctl);
	return ret;
}

static int vortex_set_pwm(struct vortex *v, int ch, long val)
{
	int ret = 0;

	if (val < 0 || val > 255)
		return -EINVAL;

	mutex_lock(&v->ctl);
	ret = vortex_control_locked(v, false);
	if (ret)
		goto out;
	v->last_pulse = jiffies;
	if (v->manual[ch] && v->pwm[ch] == val)
		goto out;		/* unchanged: do not write to the EC */
	v->pwm[ch] = val;
	v->pwm_since[ch] = jiffies;
	if (!v->manual[ch])
		goto out;
	ret = ht_apply(v, ch);
	if (ret) {
		dev_err(v->dev, "%s fan: write error %d, returning to auto\n", fan_name[ch], ret);
		vortex_release_locked(v, "write error");
	}
out:
	mutex_unlock(&v->ctl);
	return ret;
}

/* ================= hwmon ================= */

static umode_t vortex_is_visible(const void *data, enum hwmon_sensor_types type,
				 u32 attr, int channel)
{
	const struct vortex *v = data;

	if (type == hwmon_fan && (attr == hwmon_fan_input || attr == hwmon_fan_label))
		return 0444;
	if (type == hwmon_pwm && v->registered && (attr == hwmon_pwm_input || attr == hwmon_pwm_enable))
		return 0644;
	return 0;
}

static int vortex_read(struct device *dev, enum hwmon_sensor_types type,
		       u32 attr, int channel, long *val)
{
	struct vortex *v = dev_get_drvdata(dev);

	if (type == hwmon_fan && attr == hwmon_fan_input)
		return vortex_read_rpm(v, channel, val);
	if (type == hwmon_pwm) {
		int ret;

		mutex_lock(&v->ctl);
		ret = vortex_control_locked(v, false);
		if (!ret) {
			if (attr == hwmon_pwm_input)
				*val = v->pwm[channel];
			else
				*val = v->manual[channel] ? ENABLE_MANUAL : ENABLE_AUTO;
		}
		mutex_unlock(&v->ctl);
		return ret;
	}
	return -EOPNOTSUPP;
}

static int vortex_write(struct device *dev, enum hwmon_sensor_types type,
			u32 attr, int channel, long val)
{
	struct vortex *v = dev_get_drvdata(dev);

	if (type != hwmon_pwm || !v->registered)
		return -EOPNOTSUPP;
	if (attr == hwmon_pwm_input)
		return vortex_set_pwm(v, channel, val);
	if (attr == hwmon_pwm_enable)
		return vortex_set_enable(v, channel, val);
	return -EOPNOTSUPP;
}

static int vortex_read_string(struct device *dev, enum hwmon_sensor_types type,
			      u32 attr, int channel, const char **str)
{
	if (type == hwmon_fan && attr == hwmon_fan_label) {
		*str = fan_name[channel];
		return 0;
	}
	return -EOPNOTSUPP;
}

static const struct hwmon_ops vortex_hwmon_ops = {
	.is_visible = vortex_is_visible,
	.read = vortex_read,
	.write = vortex_write,
	.read_string = vortex_read_string,
};

static const struct hwmon_channel_info * const vortex_info[] = {
	HWMON_CHANNEL_INFO(fan, HWMON_F_INPUT | HWMON_F_LABEL, HWMON_F_INPUT | HWMON_F_LABEL),
	HWMON_CHANNEL_INFO(pwm, HWMON_PWM_INPUT | HWMON_PWM_ENABLE, HWMON_PWM_INPUT | HWMON_PWM_ENABLE),
	NULL
};

static const struct hwmon_chip_info vortex_chip = {
	.ops = &vortex_hwmon_ops,
	.info = vortex_info,
};

/* keepalive lives in the hwmon directory, next to pwmN */
static ssize_t keepalive_store(struct device *dev, struct device_attribute *a,
			       const char *buf, size_t count)
{
	struct vortex *v = dev_get_drvdata(dev);
	int ret;

	mutex_lock(&v->ctl);
	ret = vortex_control_locked(v, false);
	if (!ret)
		v->last_pulse = jiffies;
	mutex_unlock(&v->ctl);
	if (ret)
		return ret;
	return count;
}
static DEVICE_ATTR_WO(keepalive);

static struct attribute *vortex_hwmon_attrs[] = {
	&dev_attr_keepalive.attr,
	NULL
};

static umode_t vortex_hwmon_attr_visible(struct kobject *kobj, struct attribute *a, int n)
{
	struct vortex *v = dev_get_drvdata(kobj_to_dev(kobj));

	return v->registered ? a->mode : 0;
}

static const struct attribute_group vortex_hwmon_group = {
	.attrs = vortex_hwmon_attrs,
	.is_visible = vortex_hwmon_attr_visible,
};

static const struct attribute_group *vortex_hwmon_groups[] = {
	&vortex_hwmon_group,
	NULL
};

/* ec_manual lives on the platform device, root only: state from the EC, not the cache */
static ssize_t ec_manual_show(struct device *dev, struct device_attribute *a, char *buf)
{
	struct vortex *v = dev_get_drvdata(dev);
	u8 m[VORTEX_FANS] = { 0xEE, 0xEE };
	int r[VORTEX_FANS] = { -ENODEV, -ENODEV };
	int ch, ret;

	if (v->registered) {
		mutex_lock(&v->ctl);
		ret = vortex_control_locked(v, false);
		for (ch = 0; ch < VORTEX_FANS; ch++)
			r[ch] = ret ? ret : ht_get_manual(v, ch, &m[ch]);
		mutex_unlock(&v->ctl);
	}
	return sysfs_emit(buf, "cpu=%d gpu=%d\n", r[0] ? r[0] : m[0], r[1] ? r[1] : m[1]);
}
static DEVICE_ATTR_ADMIN_RO(ec_manual);

/* auto_unclamp result (cached, no EC access) */
static ssize_t unclamp_status_show(struct device *dev, struct device_attribute *a, char *buf)
{
	return sysfs_emit(buf, "%s\n", uc_names[READ_ONCE(uc_status)]);
}
static DEVICE_ATTR_RO(unclamp_status);

static struct attribute *vortex_attrs[] = {
	&dev_attr_ec_manual.attr,
	&dev_attr_unclamp_status.attr,
	NULL
};
ATTRIBUTE_GROUPS(vortex);

/* ================= platform driver ================= */

/* Port ownership is permanent for this device. A controller timeout is not. */
static bool vortex_init_control(struct vortex *v)
{
	struct device *dev = v->dev;
	int ret;

	if (!devm_request_region(dev, AEI_DATA, 2, "vortex_ec AEI")) {
		dev_warn(dev, "ports 0x25C-0x25D busy, RPM read-only\n");
		return false;
	}
	mutex_lock(&v->ctl);
	if (!vortex_get_tz(v))
		dev_info(dev, "waiting for x86_pkg_temp before permitting manual mode\n");
	v->control.error = -EAGAIN;
	v->retry_after = jiffies;
	ret = vortex_control_locked(v, true);
	mutex_unlock(&v->ctl);
	if (!ret || vortex_pending(ret))
		return true;
	dev_warn(dev, "HealthyTable rejected (%d), RPM read-only\n", ret);
	return false;
}

static int vortex_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device *hw;
	struct vortex *v;
	long rpm[VORTEX_FANS];
	bool ready = false;
	int ch, ret;

	v = devm_kzalloc(dev, sizeof(*v), GFP_KERNEL);
	if (!v)
		return -ENOMEM;
	v->dev = dev;
	mutex_init(&v->ctl);
	INIT_DELAYED_WORK(&v->watch_work, vortex_watch_fn);
	for (ch = 0; ch < VORTEX_FANS; ch++)
		v->pwm[ch] = PWM_DEFAULT;

	v->win = devm_ioremap(dev, VORTEX_WIN_PHYS, VORTEX_WIN_LEN);
	if (!v->win)
		return -ENOMEM;
	platform_set_drvdata(pdev, v);

	for (ch = 0; ch < VORTEX_FANS; ch++) {
		ret = vortex_read_rpm(v, ch, &rpm[ch]);
		if (ret)
			return dev_err_probe(dev, ret, "cannot read the EC window (%s)\n", fan_name[ch]);
	}

	if (vortex_init_control(v)) {
		ready = !v->control.error;
		v->pm_nb.notifier_call = vortex_pm_cb;
		v->reboot_nb.notifier_call = vortex_reboot_cb;
		ret = register_pm_notifier(&v->pm_nb);
		if (ret)
			return ret;
		ret = register_reboot_notifier(&v->reboot_nb);
		if (ret) {
			unregister_pm_notifier(&v->pm_nb);
			return ret;
		}
		v->registered = true;
	}

	hw = devm_hwmon_device_register_with_info(dev, "vortex", v, &vortex_chip, vortex_hwmon_groups);
	if (IS_ERR(hw)) {
		if (v->registered) {
			unregister_reboot_notifier(&v->reboot_nb);
			unregister_pm_notifier(&v->pm_nb);
			v->registered = false;
		}
		return PTR_ERR(hw);
	}

	vortex_unclamp_start(ready);
	dev_info(dev, "CPU fan %ld, GPU fan %ld RPM, control %s\n", rpm[0], rpm[1],
		 ready ? "available" : v->registered ? "pending firmware check" : "read-only");
	return 0;
}

static void vortex_remove(struct platform_device *pdev)
{
	struct vortex *v = platform_get_drvdata(pdev);

	vortex_unclamp_stop();
	if (!v || !v->registered)
		return;
	vortex_release_final(v, "module unload");
	unregister_reboot_notifier(&v->reboot_nb);
	unregister_pm_notifier(&v->pm_nb);
}

static struct platform_driver vortex_driver = {
	.driver = {
		.name = "vortex_ec",
		.dev_groups = vortex_groups,
	},
	.probe = vortex_probe,
	.remove = vortex_remove,
};

static int __init vortex_init(void)
{
	int ret;

	if (!dmi_check_system(vortex_dmi)) {
		pr_info("vortex_ec: unsupported board/BIOS pair, need N6506MJ or N6506MV with matching .313 / EC 18.239 (BIOS %s, EC %s) - not loading\n",
			dmi_get_system_info(DMI_BIOS_VERSION) ?: "?", dmi_get_system_info(DMI_EC_FIRMWARE_RELEASE) ?: "?");
		return -ENODEV;
	}

	/* The optional power-limit workaround is unrelated to fan control and MJ-only. */
	if (auto_unclamp && !dmi_match(DMI_BOARD_NAME, "N6506MJ")) {
		pr_err("vortex_ec: auto_unclamp unsupported on this model\n");
		return -EINVAL;
	}

	ret = platform_driver_register(&vortex_driver);
	if (ret)
		return ret;

	vortex_pdev = platform_device_register_simple("vortex_ec", PLATFORM_DEVID_NONE, NULL, 0);
	if (IS_ERR(vortex_pdev)) {
		platform_driver_unregister(&vortex_driver);
		return PTR_ERR(vortex_pdev);
	}
	if (!platform_get_drvdata(vortex_pdev)) {
		platform_device_unregister(vortex_pdev);
		platform_driver_unregister(&vortex_driver);
		return -ENODEV;
	}
	return 0;
}

static void __exit vortex_exit(void)
{
	platform_device_unregister(vortex_pdev);
	platform_driver_unregister(&vortex_driver);
}

module_init(vortex_init);
module_exit(vortex_exit);

MODULE_AUTHOR("Timur Mirzoev");
MODULE_DESCRIPTION("Vortex: fan control for ASUS Vivobook Pro 15 N6506MJ and N6506MV");
MODULE_VERSION("0.3.1.mv2");
MODULE_SOFTDEP("pre: x86_pkg_temp_thermal");	/* CPU sensor first, when loaded by modprobe */
MODULE_LICENSE("GPL");
