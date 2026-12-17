// SPDX-License-Identifier: GPL-2.0-only
/*
 * vortexd — Vortex fan service (ASUS Vivobook Pro 15 N6506MJ and N6506MV).
 *
 * Every 1 s on AC / 2 s on battery: temperatures → logic (logic.c) → PWM for both fans via the vortex_ec hwmon.
 * Every pwm write is a heartbeat for the module watchdog (no heartbeat for 10 s → the module hands the fans back to the EC).
 * D-Bus (system bus): org.vortex.Fan1 /org/vortex/Fan1 — anyone may read the properties;
 * SetMode / SetManualPercent — only root or a user of the active local session (polkit org.vortex.fan.control).
 * Sleep: logind PrepareForSleep(true) — pause (the module itself releases the fans before sleep), (false) — reapply the mode.
 * SIGTERM/SIGINT — hand the fans back to the EC and exit. SIGHUP — reload the config.
 */
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <systemd/sd-bus.h>
#include <systemd/sd-daemon.h>
#include <systemd/sd-event.h>
#include "config.h"
#include "hw.h"
#include "logic.h"

#define BUS_NAME	"org.vortex.Fan1"
#define OBJ_PATH	"/org/vortex/Fan1"
#define IFACE		"org.vortex.Fan1"
#define POLKIT_ACTION	"org.vortex.fan.control"
#define CONF_PATH	"/etc/vortex/vortexd.conf"
#define STATE_PATH	"/var/lib/vortex/state"
#define HW_RETRY_MS	2000
#define BOOST_MS	120000
#define PPD_IFACE	"org.freedesktop.UPower.PowerProfiles"
#define PPD_PATH	"/org/freedesktop/UPower/PowerProfiles"

struct daemon {
	sd_event *ev;
	sd_bus *bus;
	sd_bus_slot *profile_query;
	char profile[16];
	bool override;
	uint64_t boost_until_ms;
	sd_event_source *timer;
	struct hw hw;
	struct vx_config cfg;
	struct vx_state st;
	const char *conf_path;
	const char *state_path;
	bool user_bus;			/* tests: session bus, no polkit */

	bool on_ac;			/* last valid source, AC policy before the first reading */
	bool power_known;		/* valid on the latest tick */
	bool power_seen;		/* any valid reading since startup */
	bool paused;			/* between PrepareForSleep(true) and (false) */
	int pct;			/* last successful manual output or VX_OUT_AUTO */
	enum vx_reason reason;
	uint64_t retry_ms;		/* monotonic deadline after an I/O failure */

	bool cpu_ok, gpu_ok, gpu_active;
	int cpu_mc, gpu_mc, nvme_mc;
	enum vx_nvme_status nvme_status;
	int rpm_cpu, rpm_gpu;
	int shown_cpu, shown_gpu;	/* whole °C last signalled for the panel (-1 = none) */
};

__attribute__((format(printf, 2, 3)))
static void vlog(int prio, const char *fmt, ...)
{
	va_list ap;

	fprintf(stderr, "<%d>", prio);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
}
#define LOG_ERR		3
#define LOG_WARN	4
#define LOG_INFO	6
#define LOG_DBG		7

static uint64_t now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

/* ================= state (modes) ================= */

static void state_load(struct daemon *d)
{
	char line[128], key[64], val[64];
	FILE *f;
	int v;

	d->st.manual_pct = 50;	/* only the manual percent is remembered; the mode follows the power source */
	f = fopen(d->state_path, "re");
	if (!f)
		return;
	while (fgets(line, sizeof(line), f)) {
		if (sscanf(line, "%63[^=]=%63s", key, val) != 2)
			continue;
		if (!strcmp(key, "manual_pct") && sscanf(val, "%d", &v) == 1 && vx_manual_pct_valid(v))
			d->st.manual_pct = v;
	}
	fclose(f);
}

static void state_save(struct daemon *d)
{
	char tmp[512];
	FILE *f;
	int fd;

	if (snprintf(tmp, sizeof(tmp), "%s.tmp", d->state_path) >= (int)sizeof(tmp))
		return;
	fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0 || !(f = fdopen(fd, "w"))) {
		vlog(LOG_WARN, "cannot save state %s: %s", tmp, strerror(errno));
		if (fd >= 0)
			close(fd);
		return;
	}
	fprintf(f, "manual_pct=%d\n", d->st.manual_pct);
	if (fflush(f) || fsync(fileno(f))) {
		fclose(f);
		unlink(tmp);
		return;
	}
	fclose(f);
	if (rename(tmp, d->state_path))
		vlog(LOG_WARN, "cannot save state: %s", strerror(errno));
}

/* ================= config ================= */

static void config_load(struct daemon *d)
{
	char err[300] = "";
	int r = vx_config_load(d->hw.board, d->conf_path, &d->cfg, err, sizeof(err));

	if (r == VX_CONF_OK)
		vlog(LOG_INFO, "config %s applied", d->conf_path);
	else if (r == VX_CONF_MISSING)
		vlog(LOG_INFO, "no config %s, using built-in curves", d->conf_path);
	else
		vlog(LOG_ERR, "ERROR in config %s: %s; config not applied, using built-in curves",
		     d->conf_path, err);
}

/* ================= D-Bus: changes ================= */

static void emit(struct daemon *d, const char *prop)
{
	sd_bus_emit_properties_changed(d->bus, OBJ_PATH, IFACE, prop, NULL);
}

static const char *control_id(struct daemon *d)
{
	if (d->paused)
		return "paused";
	if (d->retry_ms || d->hw.control == HW_UNVERIFIED)
		return "write-fail";
	if (d->pct < 0)
		return "ec-auto";
	if (d->boost_until_ms && d->reason == VX_R_MAX)
		return "boost";
	return vx_reason_id(d->reason);
}

/* ================= tick ================= */

/* Mode for a power source (config: mode_ac / mode_battery; default Gaming / Silent). */
static enum vx_mode power_mode(const struct daemon *d, bool ac)
{
	int mode = vx_profile_mode(d->profile);

	if (d->cfg.follow_power_profile && mode >= 0)
		return (enum vx_mode)mode;
	return (enum vx_mode)(ac ? d->cfg.mode_ac : d->cfg.mode_bat);
}

static void follow_profile(struct daemon *d)
{
	d->override = false;
	d->boost_until_ms = 0;
	d->st.mode = power_mode(d, d->on_ac);
	d->st.ramp_up = false;
	emit(d, "Mode");
}

/* A round trip to the desktop must never block the fan heartbeat. */
static int on_profile(sd_bus_message *m, void *ud, sd_bus_error *error)
{
	struct daemon *d = ud;
	const char *value = NULL;

	(void)error;
	d->profile_query = sd_bus_slot_unref(d->profile_query);
	if (!d->cfg.follow_power_profile || !m || sd_bus_message_is_method_error(m, NULL) ||
	    sd_bus_message_read(m, "v", "s", &value) <= 0 || !value || vx_profile_mode(value) < 0)
		value = "";
	if (strcmp(value, d->profile)) {
		snprintf(d->profile, sizeof(d->profile), "%s", value);
		follow_profile(d);
		if (d->timer && !d->paused) {
			sd_event_source_set_time_relative(d->timer, 0);
			sd_event_source_set_enabled(d->timer, SD_EVENT_ONESHOT);
		}
		vlog(LOG_INFO, "desktop profile %s, fan mode %s", *value ? value : "unavailable", vx_mode_id(d->st.mode));
		emit(d, "PowerProfile");
	}
	return 0;
}

static int refresh_profile(sd_bus_message *m, void *ud, sd_bus_error *error)
{
	struct daemon *d = ud;
	int r;

	(void)m; (void)error;
	d->profile_query = sd_bus_slot_unref(d->profile_query);
	if (!d->cfg.follow_power_profile) {
		if (*d->profile)
			on_profile(NULL, d, NULL);
		return 0;
	}
	r = sd_bus_call_method_async(d->bus, &d->profile_query, PPD_IFACE, PPD_PATH,
				     "org.freedesktop.DBus.Properties", "Get", on_profile, d,
				     "ss", PPD_IFACE, "ActiveProfile");
	if (r < 0)
		vlog(LOG_WARN, "cannot query desktop profile: %s", strerror(-r));
	return 0;
}

static void update_power(struct daemon *d)
{
	bool was_ac = d->on_ac;
	bool was_known = d->power_known;

	d->power_known = hw_read_ac(&d->hw, &d->on_ac);
	if (!d->power_known && was_known)
		vlog(LOG_WARN, "power source unreadable, retaining the last confirmed source");
	if (d->power_known && !was_known)
		vlog(LOG_INFO, "power source detected: %s", d->on_ac ? "AC" : "battery");

	if (was_ac != d->on_ac) {
		/* The first reading establishes a baseline. Only a real transition
		 * can cancel a selection made while the source was unknown. */
		if (d->power_seen || !d->override) {
			follow_profile(d);
			d->st.ramp_up = true;
		}
		vlog(LOG_INFO, "power: %s → mode \"%s\"", d->on_ac ? "on AC" : "on battery", vx_mode_name(d->st.mode));
		emit(d, "OnAC");
	}
	if (d->power_known)
		d->power_seen = true;
	if (was_known != d->power_known)
		emit(d, "PowerSourceKnown");
}

static void tick(struct daemon *d)
{
	struct vx_input in = { 0 };
	enum vx_reason old_reason = d->reason;
	const char *old_control = control_id(d);
	int pct, ret;

	if (d->paused)
		return;

	in.now_ms = now_ms();
	if (d->boost_until_ms && in.now_ms >= d->boost_until_ms)
		follow_profile(d);
	update_power(d);

	in.on_ac = d->on_ac;
	in.cpu_ok = hw_read_cpu(&d->hw, &in.cpu_mc);
	in.nvme_status = d->cfg.nvme_enabled ? hw_read_nvme(&d->hw, &in.nvme_mc) : VX_NVME_ABSENT;
	/* Check PCI runtime state only. The temperature comes from the EC. */
	in.gpu_active = hw_gpu_active(&d->hw);
	in.gpu_ok = in.gpu_active && hw_read_gpu(&d->hw, &in.gpu_mc);
	in.profile_mode = power_mode(d, d->on_ac);
	in.rpm_fault = !d->hw.dry_run && d->pct >= 20 && (d->rpm_cpu < 400 || d->rpm_gpu < 400);

	pct = vx_step(&d->st, &d->cfg, &in);
	d->nvme_status = in.nvme_status;
	d->nvme_mc = in.nvme_mc;
	d->cpu_ok = in.cpu_ok;
	d->cpu_mc = in.cpu_mc;
	d->gpu_active = in.gpu_active;
	d->gpu_ok = in.gpu_ok;
	d->gpu_mc = in.gpu_mc;
	d->reason = d->st.reason;

	/* A failed transaction can itself take several seconds. Back off from
	 * completion and return to the event loop between recovery attempts.
	 * Never restart into another manual request after a failed release. */
	if (in.now_ms >= d->retry_ms) {
		enum hw_control previous = d->hw.control;

		if (d->retry_ms && previous == HW_UNVERIFIED)
			pct = VX_OUT_AUTO; /* release only, recompute demand next tick */
		ret = hw_apply(&d->hw, pct);
		if (ret) {
			d->pct = VX_OUT_AUTO;
			if (ret == -ENOENT || ret == -ENODEV)
				hw_discover(&d->hw);
			if (!d->retry_ms || d->hw.control != previous) {
				bool verified = d->hw.control == HW_FIRMWARE;

				vlog(LOG_ERR, "fan control: %s, firmware handoff %s", strerror(-ret),
				     verified ? "verified" : "unconfirmed");
				sd_notify(0, verified ? "STATUS=Fan write failed, firmware control verified" :
					  "STATUS=Fan control failed, firmware handoff unconfirmed");
			}
			d->retry_ms = now_ms() + HW_RETRY_MS;
		} else {
			if (d->retry_ms || previous != d->hw.control)
				sd_notify(0, pct == VX_OUT_AUTO ? "STATUS=Firmware control verified" : "STATUS=Fan control running");
			d->retry_ms = 0;
			d->pct = pct;
		}
	}

	/* Panel temperatures: signal CpuTemp / GpuTemp only when the whole-degree value changes. */
	{
		int c = in.cpu_ok ? (in.cpu_mc + 500) / 1000 : -1;
		int g = in.gpu_ok ? (in.gpu_mc + 500) / 1000 : -1;

		if (c != d->shown_cpu) {
			d->shown_cpu = c;
			emit(d, "CpuTemp");
		}
		if (g != d->shown_gpu) {
			d->shown_gpu = g;
			emit(d, "GpuTemp");
		}
	}

	if (!hw_read_rpm(&d->hw, 1, &d->rpm_cpu))
		d->rpm_cpu = -1;
	if (!hw_read_rpm(&d->hw, 2, &d->rpm_gpu))
		d->rpm_gpu = -1;

	if (d->reason != old_reason || strcmp(old_control, control_id(d))) {
		if (d->retry_ms)
			vlog(LOG_ERR, "control: write-fail, no confirmed fan duty");
		else if (d->pct == VX_OUT_AUTO)
			vlog(d->reason == VX_R_SENSOR_FAIL ? LOG_ERR : LOG_INFO, "control: ec-auto%s",
			     d->reason == VX_R_SENSOR_FAIL ? ", CPU sensor unavailable" : "");
		else if (d->reason == VX_R_RPM_FAIL)
			vlog(LOG_ERR, "fan stalled or tachometer unavailable (%d, %d RPM), requesting full cooling",
			     d->rpm_cpu, d->rpm_gpu);
		else if (d->reason == VX_R_GPU_FAIL)
			vlog(LOG_ERR, "active GPU temperature unavailable, requesting full cooling");
		else if (d->reason == VX_R_NVME_FAIL)
			vlog(LOG_ERR, "NVMe composite unavailable, requesting full cooling");
		else if (d->reason == VX_R_EMERGENCY && d->pct == 100)
			vlog(LOG_WARN, "EMERGENCY 100 %%: CPU %d °C, GPU %d °C", in.cpu_mc / 1000,
			     d->st.gpu_used ? in.gpu_mc / 1000 : -1);
		else
			vlog(LOG_INFO, "control: %s, %d %%", control_id(d), d->pct);
		emit(d, "Control");
	}
}

static int on_timer(sd_event_source *s, uint64_t usec, void *ud)
{
	struct daemon *d = ud;

	(void)usec;
	tick(d);
	sd_event_source_set_time_relative(s, (uint64_t)(d->on_ac || !d->power_known ? d->cfg.interval_ac_ms : d->cfg.interval_bat_ms) * 1000);
	sd_event_source_set_enabled(s, SD_EVENT_ONESHOT);
	return 0;
}

/* ================= D-Bus: access control ================= */

static int check_auth(struct daemon *d, sd_bus_message *m, sd_bus_error *error)
{
	sd_bus_error e = SD_BUS_ERROR_NULL;
	sd_bus_message *reply = NULL;
	sd_bus_creds *creds = NULL;
	const char *sender;
	int r, authorized = 0, challenge = 0;
	uid_t uid;

	if (d->user_bus)
		return 0;
	r = sd_bus_query_sender_creds(m, SD_BUS_CREDS_EUID, &creds);
	if (r >= 0 && sd_bus_creds_get_euid(creds, &uid) >= 0 && uid == 0) {
		sd_bus_creds_unref(creds);
		return 0;
	}
	sd_bus_creds_unref(creds);

	sender = sd_bus_message_get_sender(m);
	if (!sender)
		return sd_bus_error_set(error, SD_BUS_ERROR_ACCESS_DENIED, "no sender");
	/* Subject: the caller's bus name; no interactive password prompt (flags = 0). */
	r = sd_bus_call_method(d->bus, "org.freedesktop.PolicyKit1", "/org/freedesktop/PolicyKit1/Authority",
			       "org.freedesktop.PolicyKit1.Authority", "CheckAuthorization", &e, &reply,
			       "(sa{sv})sa{ss}us", "system-bus-name", 1, "name", "s", sender,
			       POLKIT_ACTION, 0, 0u, "");
	if (r < 0) {
		vlog(LOG_WARN, "polkit: %s", e.message ? e.message : strerror(-r));
		sd_bus_error_free(&e);
		return sd_bus_error_set(error, SD_BUS_ERROR_ACCESS_DENIED, "polkit unavailable");
	}
	r = sd_bus_message_enter_container(reply, 'r', "bba{ss}");
	if (r >= 0)
		r = sd_bus_message_read(reply, "bb", &authorized, &challenge);
	sd_bus_message_unref(reply);
	if (r < 0 || !authorized)
		return sd_bus_error_set(error, SD_BUS_ERROR_ACCESS_DENIED,
					"Changing the fan mode requires an active local session on this laptop");
	return 0;
}

static void set_mode(struct daemon *d, enum vx_mode m)
{
	d->st.mode = m;
	d->st.ramp_up = false;	/* a user choice takes effect at once */
	vlog(LOG_INFO, "user: mode %s%s", vx_mode_id(m), d->boost_until_ms ? " (2 minute boost)" : "");
	emit(d, "Mode");
	tick(d);
}

static int m_set_mode(sd_bus_message *m, void *ud, sd_bus_error *error)
{
	struct daemon *d = ud;
	const char *id;
	int r, mode;

	r = sd_bus_message_read(m, "s", &id);
	if (r < 0)
		return r;
	if (!strcmp(id, "auto"))
		mode = (int)power_mode(d, d->on_ac);
	else if (!strcmp(id, "boost"))
		mode = VX_MAX;
	else
		mode = vx_mode_from_id(id);
	if (mode < 0)
		return sd_bus_error_setf(error, SD_BUS_ERROR_INVALID_ARGS,
					 "no mode \"%s\" (auto, boost, quiet, balance, games, max, manual)", id);
	r = check_auth(d, m, error);
	if (r < 0)
		return r;
	d->override = strcmp(id, "auto") != 0;
	d->boost_until_ms = !strcmp(id, "boost") ? now_ms() + BOOST_MS : 0;
	set_mode(d, mode);
	return sd_bus_reply_method_return(m, NULL);
}

static int m_set_manual(sd_bus_message *m, void *ud, sd_bus_error *error)
{
	struct daemon *d = ud;
	uint32_t pct;
	int r;

	r = sd_bus_message_read(m, "u", &pct);
	if (r < 0)
		return r;
	if (pct > 100 || !vx_manual_pct_valid((int)pct))
		return sd_bus_error_setf(error, SD_BUS_ERROR_INVALID_ARGS,
					 "percent %u: must be 0 (stop) or 10..100", pct);
	r = check_auth(d, m, error);
	if (r < 0)
		return r;
	d->override = true;
	d->boost_until_ms = 0;
	d->st.manual_pct = (int)pct;
	state_save(d);
	emit(d, "ManualPercent");
	set_mode(d, VX_MANUAL);
	return sd_bus_reply_method_return(m, NULL);
}

/* ================= D-Bus: properties ================= */

static int p_get(sd_bus *bus, const char *path, const char *iface, const char *prop,
		 sd_bus_message *reply, void *ud, sd_bus_error *error)
{
	struct daemon *d = ud;

	(void)bus; (void)path; (void)iface; (void)error;
	if (!strcmp(prop, "Mode"))
		return sd_bus_message_append(reply, "s", vx_mode_id(d->st.mode));
	if (!strcmp(prop, "ModeName"))
		return sd_bus_message_append(reply, "s", vx_mode_name(d->st.mode));
	if (!strcmp(prop, "ModeAC"))
		return sd_bus_message_append(reply, "s", vx_mode_id(power_mode(d, true)));
	if (!strcmp(prop, "ModeBattery"))
		return sd_bus_message_append(reply, "s", vx_mode_id(power_mode(d, false)));
	if (!strcmp(prop, "PowerProfile"))
		return sd_bus_message_append(reply, "s", d->profile);
	if (!strcmp(prop, "BoostSeconds")) {
		uint64_t now = now_ms();
		uint32_t left = d->boost_until_ms > now ? (uint32_t)((d->boost_until_ms - now + 999) / 1000) : 0;

		return sd_bus_message_append(reply, "u", left);
	}
	if (!strcmp(prop, "Override"))
		return sd_bus_message_append(reply, "b", d->override);
	if (!strcmp(prop, "NvmeTemp"))
		return sd_bus_message_append(reply, "d", d->nvme_status == VX_NVME_OK ? d->nvme_mc / 1000.0 : -1.0);
	if (!strcmp(prop, "NvmeFloor"))
		return sd_bus_message_append(reply, "i", d->st.nvme_pct);
	if (!strcmp(prop, "ManualPercent"))
		return sd_bus_message_append(reply, "u", (uint32_t)d->st.manual_pct);
	if (!strcmp(prop, "OnAC"))
		return sd_bus_message_append(reply, "b", d->on_ac);
	if (!strcmp(prop, "PowerSourceKnown"))
		return sd_bus_message_append(reply, "b", d->power_known);
	if (!strcmp(prop, "Control"))
		return sd_bus_message_append(reply, "s", control_id(d));
	if (!strcmp(prop, "Percent"))
		return sd_bus_message_append(reply, "i", (int32_t)d->pct);
	if (!strcmp(prop, "CpuTemp"))
		return sd_bus_message_append(reply, "d", d->cpu_ok ? d->cpu_mc / 1000.0 : -1.0);
	if (!strcmp(prop, "GpuTemp"))
		return sd_bus_message_append(reply, "d", d->gpu_ok ? d->gpu_mc / 1000.0 : -1.0);
	if (!strcmp(prop, "GpuActive"))
		return sd_bus_message_append(reply, "b", d->gpu_active);
	if (!strcmp(prop, "CpuRpm"))
		return sd_bus_message_append(reply, "i", (int32_t)d->rpm_cpu);
	if (!strcmp(prop, "GpuRpm"))
		return sd_bus_message_append(reply, "i", (int32_t)d->rpm_gpu);
	return -ENOENT;
}

#define PROP(name, sig, flags) SD_BUS_PROPERTY(name, sig, p_get, 0, flags)
#define NOSIG 0	/* no PropertiesChanged: the widget polls while its card is open */
/* CpuTemp / GpuTemp: PropertiesChanged when the whole-degree value changes (panel temperatures, no polling) */
#define SIG SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE

static const sd_bus_vtable vtable[] = {
	SD_BUS_VTABLE_START(0),
	PROP("Mode", "s", SIG),
	PROP("ModeName", "s", NOSIG),
	PROP("ModeAC", "s", NOSIG),
	PROP("ModeBattery", "s", NOSIG),
	PROP("PowerProfile", "s", SIG),
	PROP("BoostSeconds", "u", NOSIG),
	PROP("Override", "b", NOSIG),
	PROP("NvmeTemp", "d", NOSIG),
	PROP("NvmeFloor", "i", NOSIG),
	PROP("ManualPercent", "u", SIG),
	PROP("OnAC", "b", SIG),
	PROP("PowerSourceKnown", "b", SIG),
	PROP("Control", "s", SIG),
	PROP("Percent", "i", NOSIG),
	PROP("CpuTemp", "d", SIG),
	PROP("GpuTemp", "d", SIG),
	PROP("GpuActive", "b", NOSIG),
	PROP("CpuRpm", "i", NOSIG),
	PROP("GpuRpm", "i", NOSIG),
	SD_BUS_METHOD("SetMode", "s", "", m_set_mode, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("SetManualPercent", "u", "", m_set_manual, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_VTABLE_END
};

/* ================= sleep, signals ================= */

static int on_sleep(sd_bus_message *m, void *ud, sd_bus_error *error)
{
	struct daemon *d = ud;
	int start = 0;

	(void)error;
	if (sd_bus_message_read(m, "b", &start) < 0)
		return 0;
	if (start) {
		if (d->boost_until_ms)
			follow_profile(d);
		d->st.rpm_pending = false;
		d->pct = -1;
		d->paused = true;	/* the module itself hands the fans back to the EC before sleep */
		vlog(LOG_INFO, "sleep: paused");
		emit(d, "Control");
	} else {
		d->paused = false;
		hw_discover(&d->hw);
		refresh_profile(NULL, d, NULL);
		d->st.started = false;	/* first tick after sleep: no huge dt */
		/* Sample power once in tick(), comparing against the last confirmed source. */
		vlog(LOG_INFO, "resume: checking sensors");
		tick(d);
	}
	return 0;
}

static int on_term(sd_event_source *s, const struct signalfd_siginfo *si, void *ud)
{
	struct daemon *d = ud;

	(void)s; (void)si;
	sd_event_exit(d->ev, 0);
	return 0;
}

static int on_hup(sd_event_source *s, const struct signalfd_siginfo *si, void *ud)
{
	struct daemon *d = ud;

	(void)s; (void)si;
	config_load(d);
	d->st.tref_valid = false;
	d->st.nvme_ref_mc = 0;
	if (!d->override)
		d->st.mode = power_mode(d, d->on_ac);
	refresh_profile(NULL, d, NULL);
	return 0;
}

/* ================= main ================= */

static void usage(void)
{
	fprintf(stderr, "vortexd [--config FILE] [--state FILE] [--user-bus] [--dry-run]\n");
}

int main(int argc, char **argv)
{
	static const struct option opts[] = {
		{ "config", required_argument, NULL, 'c' },
		{ "state", required_argument, NULL, 's' },
		{ "user-bus", no_argument, NULL, 'u' },
		{ "dry-run", no_argument, NULL, 'n' },
		{ "help", no_argument, NULL, 'h' },
		{ NULL, 0, NULL, 0 }
	};
	struct daemon d = { 0 };
	sigset_t ss;
	int r, opt, exit_code = 0;

	d.conf_path = CONF_PATH;
	d.state_path = STATE_PATH;
	while ((opt = getopt_long(argc, argv, "c:s:unh", opts, NULL)) != -1) {
		switch (opt) {
		case 'c': d.conf_path = optarg; break;
		case 's': d.state_path = optarg; break;
		case 'u': d.user_bus = true; break;
		case 'n': d.hw.dry_run = true; break;
		default: usage(); return opt == 'h' ? 0 : 2;
		}
	}

	if (d.user_bus && !d.hw.dry_run) {
		vlog(LOG_ERR, "session bus requires --dry-run");
		return 2;
	}
	vx_state_init(&d.st);
	d.shown_cpu = d.shown_gpu = -2;	/* force the first signal */
	if (hw_discover(&d.hw)) {
		vlog(LOG_ERR, "no vortex hwmon or CPU sensor (is the vortex_ec module loaded?)");
		return 1;
	}
	vlog(LOG_INFO, "hwmon %s, CPU %s, GPU %s, RTX %s%s", d.hw.hwmon, d.hw.cpu_temp,
	     *d.hw.gpu_temp ? d.hw.gpu_temp : "—", *d.hw.rtx ? d.hw.rtx : "—", d.hw.dry_run ? " (dry-run)" : "");
	config_load(&d);
	state_load(&d);
	d.on_ac = true;
	d.power_known = hw_read_ac(&d.hw, &d.on_ac);
	d.power_seen = d.power_known;
	if (!d.power_known)
		vlog(LOG_WARN, "power source unavailable at startup, using AC policy until detected");
	d.st.mode = power_mode(&d, d.on_ac);
	d.pct = -1;

	sigemptyset(&ss);
	sigaddset(&ss, SIGTERM);
	sigaddset(&ss, SIGINT);
	sigaddset(&ss, SIGHUP);
	sigprocmask(SIG_BLOCK, &ss, NULL);

	r = sd_event_default(&d.ev);
	if (r < 0)
		goto fail;
	r = d.user_bus ? sd_bus_open_user(&d.bus) : sd_bus_open_system(&d.bus);
	if (r < 0)
		goto fail;
	r = sd_bus_add_object_vtable(d.bus, NULL, OBJ_PATH, IFACE, vtable, &d);
	if (r < 0)
		goto fail;
	r = sd_bus_match_signal(d.bus, NULL, "org.freedesktop.login1", "/org/freedesktop/login1",
				"org.freedesktop.login1.Manager", "PrepareForSleep", on_sleep, &d);
	if (r < 0 && !d.user_bus)
		goto fail;
	r = sd_bus_match_signal(d.bus, NULL, PPD_IFACE, PPD_PATH, "org.freedesktop.DBus.Properties",
				"PropertiesChanged", refresh_profile, &d);
	if (r < 0)
		goto fail;
	r = sd_bus_add_match(d.bus, NULL, "type='signal',sender='org.freedesktop.DBus',"
			     "interface='org.freedesktop.DBus',member='NameOwnerChanged',arg0='" PPD_IFACE "'",
			     refresh_profile, &d);
	if (r < 0)
		goto fail;
	refresh_profile(NULL, &d, NULL);
	r = sd_bus_request_name(d.bus, BUS_NAME, 0);
	if (r < 0)
		goto fail;
	r = sd_bus_attach_event(d.bus, d.ev, SD_EVENT_PRIORITY_NORMAL);
	if (r < 0)
		goto fail;
	sd_event_add_signal(d.ev, NULL, SIGTERM, on_term, &d);
	sd_event_add_signal(d.ev, NULL, SIGINT, on_term, &d);
	sd_event_add_signal(d.ev, NULL, SIGHUP, on_hup, &d);
	r = sd_event_add_time_relative(d.ev, &d.timer, CLOCK_MONOTONIC, 0, 100 * 1000, on_timer, &d);
	if (r < 0)
		goto fail;
	sd_event_set_watchdog(d.ev, true);	/* systemd watchdog ping (WatchdogSec) from the event loop */

	vlog(LOG_INFO, "started: %s, mode \"%s\"", !d.power_known ? "power unknown" : d.on_ac ? "on AC" : "on battery", vx_mode_name(d.st.mode));
	sd_notify(0, "READY=1\nSTATUS=Checking fan control");

	r = sd_event_loop(d.ev);
	exit_code = r < 0 ? 1 : r;
	sd_notify(0, "STOPPING=1");
	r = hw_release(&d.hw);
	if (r) {
		vlog(LOG_ERR, "stopping: firmware handoff unconfirmed (%s)", strerror(-r));
		sd_notify(0, "STATUS=Stopped with firmware handoff unconfirmed");
		exit_code = EXIT_FAILURE;
	} else if (!d.hw.dry_run) {
		vlog(LOG_INFO, "stopping: firmware control verified for both fans");
	}
	sd_bus_slot_unref(d.profile_query);
	sd_bus_flush_close_unref(d.bus);
	sd_event_unref(d.ev);
	return exit_code;

fail:
	vlog(LOG_ERR, "startup: %s", strerror(-r));
	if (hw_release(&d.hw))
		vlog(LOG_ERR, "startup failed with firmware handoff unconfirmed");
	sd_bus_slot_unref(d.profile_query);
	sd_bus_flush_close_unref(d.bus);
	sd_event_unref(d.ev);
	return 1;
}
