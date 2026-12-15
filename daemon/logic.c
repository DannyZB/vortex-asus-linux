// SPDX-License-Identifier: GPL-2.0-only
#include <string.h>
#include "logic.h"

static const char *const mode_ids[VX_MODE_COUNT] = { "quiet", "balance", "games", "max", "manual" };
static const char *const mode_names[VX_MODE_COUNT] = { "Silent", "Balanced", "Gaming", "Max", "Manual" };

static void set_curve(struct vx_curve *c, const int (*pts)[2], int n, int off_below, int hyst,
		      int min_run_s, int min_pct)
{
	int i;

	memset(c, 0, sizeof(*c));
	c->n = n;
	for (i = 0; i < n; i++) {
		c->temp[i] = pts[i][0];
		c->pct[i] = pts[i][1];
	}
	c->off_below = off_below;
	c->hysteresis = hyst;
	c->min_run_s = min_run_s;
	c->min_pct = min_pct;
}

/*
 * Built-in (safe) curves.
 * Silent: thresholds fitted to the measured PWM -> RPM table (docs/hardware.md):
 *   stopped below 60 °C; 60 → 15 % (CPU ~1100 RPM, reliable start); 70 → 25 %; 80 → 40 %; 88 → 70 %; 90 → 100 %.
 * Balanced = the "Quiet" preset of the author's earlier Windows tool, Gaming = its "Games" preset.
 */
void vx_config_defaults(enum vx_board board, struct vx_config *c)
{
	static const int quiet[][2] = { { 60, 15 }, { 70, 25 }, { 80, 40 }, { 88, 70 }, { 90, 100 } };
	static const int balance[][2] = { { 45, 25 }, { 60, 35 }, { 72, 55 }, { 82, 80 }, { 90, 100 } };
	static const int games[][2] = { { 40, 40 }, { 55, 55 }, { 68, 72 }, { 78, 90 }, { 85, 100 } };

	static const int nvme[][2] = {
		{ 45, 25 }, { 50, 35 }, { 55, 45 }, { 60, 60 }, { 65, 72 }, { 70, 85 }, { 75, 100 }
	};

	memset(c, 0, sizeof(*c));
	set_curve(&c->nvme, nvme, 7, 0, 2, 0, 20);
	/* Preserve the original MJ fan-stop and AC/battery mode defaults on upgrade. */
	c->nvme_enabled = board != VX_N6506MJ;
	c->follow_power_profile = board != VX_N6506MJ;
	set_curve(&c->curve[VX_QUIET], quiet, 5, 60, 5, 45, 15);
	set_curve(&c->curve[VX_BALANCE], balance, 5, 0, 5, 0, 15);
	set_curve(&c->curve[VX_GAMES], games, 5, 0, 5, 0, 15);
	c->interval_ac_ms = 1000;
	c->interval_bat_ms = 2000;
	c->emerg_cpu = 95;
	c->emerg_gpu = 90;
	c->down_pct = 4;
	c->fail_limit = 3;
	c->mode_ac = VX_GAMES;
	c->mode_bat = VX_QUIET;
}

void vx_state_init(struct vx_state *s)
{
	memset(s, 0, sizeof(*s));
	s->mode = VX_BALANCE;
	s->manual_pct = 50;
}

int vx_curve_eval(const struct vx_curve *c, int temp_mc)
{
	long long t0, t1, p0, p1;
	int i;

	if (c->n < 1)
		return 100;
	if (c->off_below > 0 && temp_mc < c->off_below * 1000)
		return 0;
	if (temp_mc <= c->temp[0] * 1000)
		return c->pct[0];
	for (i = 0; i + 1 < c->n; i++) {
		if (temp_mc <= c->temp[i + 1] * 1000) {
			t0 = c->temp[i] * 1000LL;
			t1 = c->temp[i + 1] * 1000LL;
			p0 = c->pct[i];
			p1 = c->pct[i + 1];
			return (int)(p0 + ((p1 - p0) * (temp_mc - t0) + (t1 - t0) / 2) / (t1 - t0));
		}
	}
	return c->pct[c->n - 1];
}

static void set_out(struct vx_state *s, int out_m, uint64_t now)
{
	s->out_m = out_m;
	if (out_m > 0 && !s->running) {
		s->running = true;
		s->run_since_ms = now;
	} else if (out_m == 0) {
		s->running = false;
	}
}

static int hysteresis(int prev, int mc, const struct vx_curve *cv)
{
	int limit = mc + cv->hysteresis * 1000;

	return mc > prev ? mc : prev > limit ? limit : prev;
}

static enum vx_mode thermal_mode(const struct vx_state *s, const struct vx_input *in)
{
	if (s->mode != VX_MANUAL)
		return s->mode;
	return in->profile_mode < VX_MAX ? in->profile_mode : VX_GAMES;
}

/* Separate sensor, separate hysteresis. Never ramp up slowly to the SSD minimum. */
static int nvme_floor(struct vx_state *s, const struct vx_config *c, const struct vx_input *in)
{
	enum vx_mode m = thermal_mode(s, in);
	int pct;

	if (in->nvme_status == VX_NVME_FAULT)
		return 100;
	if (in->nvme_status == VX_NVME_ABSENT)
		return 0;
	s->nvme_ref_mc = hysteresis(s->nvme_ref_mc, in->nvme_mc, &c->nvme);
	pct = vx_curve_eval(&c->nvme, s->nvme_ref_mc);
	/* The desktop can add cooling but never take it away from the drive. */
	pct += m == VX_GAMES ? 10 : m == VX_BALANCE ? 5 : 0;
	return pct > 100 ? 100 : pct;
}

int vx_step(struct vx_state *s, const struct vx_config *c, const struct vx_input *in)
{
	const struct vx_curve *cv = NULL;
	uint64_t dt = 0;
	int t, target, tgt_m, out, step, floor_m;

	if (s->started && in->now_ms > s->last_ms)
		dt = in->now_ms - s->last_ms;
	if (dt > 5000)
		dt = 5000;		/* after sleep / a delay: do not drop the speed in one step */
	s->started = true;
	s->last_ms = in->now_ms;
	s->nvme_pct = nvme_floor(s, c, in);
	if (in->rpm_fault && !s->rpm_pending)
		s->rpm_since_ms = in->now_ms;
	s->rpm_pending = in->rpm_fault;

	/* --- CPU sensor --- */
	if (in->cpu_ok) {
		s->fails = 0;
		s->have_cpu = true;
		s->cpu_last_mc = in->cpu_mc;
	} else {
		s->fails++;
		if (s->fails >= c->fail_limit || !s->have_cpu) {
			s->reason = VX_R_SENSOR_FAIL;
			s->gpu_used = false;
			s->tref_valid = false;
			set_out(s, 0, in->now_ms);
			return VX_OUT_AUTO;
		}
		s->reason = VX_R_HOLD;
		if (s->nvme_pct * 1000 > s->out_m) {
			set_out(s, s->nvme_pct * 1000, in->now_ms);
			s->reason = in->nvme_status == VX_NVME_FAULT ? VX_R_NVME_FAIL : VX_R_NVME;
		}
		return (s->out_m + 500) / 1000;
	}

	/* Include the EC GPU thermometer only when the RTX is already active. */
	t = s->cpu_last_mc;
	s->gpu_used = in->gpu_active && in->gpu_ok;
	if (s->gpu_used && in->gpu_mc > t)
		t = in->gpu_mc;
	s->temp_mc = t;

	/* --- emergency: 100 % at once, no smoothing --- */
	if (s->cpu_last_mc >= c->emerg_cpu * 1000 || (s->gpu_used && in->gpu_mc >= c->emerg_gpu * 1000)) {
		s->reason = VX_R_EMERGENCY;
		set_out(s, 100000, in->now_ms);
		return 100;
	}

	if (s->rpm_pending && in->now_ms - s->rpm_since_ms >= 5000) {
		/* Keep the remaining fan at full duty if the other one stalls. */
		s->reason = VX_R_RPM_FAIL;
		set_out(s, 100000, in->now_ms);
		return 100;
	}
	if (in->gpu_active && !in->gpu_ok) {
		s->reason = VX_R_GPU_FAIL;
		set_out(s, 100000, in->now_ms);
		return 100;
	}
	if (in->nvme_status == VX_NVME_FAULT) {
		s->reason = VX_R_NVME_FAIL;
		set_out(s, 100000, in->now_ms);
		return 100;
	}

	switch (s->mode) {
	case VX_MAX:
		s->reason = VX_R_MAX;
		set_out(s, 100000, in->now_ms);
		return 100;
	case VX_MANUAL:
		/* With storage cooling enabled, manual is a minimum. Retain CPU/GPU protection. */
		if (in->nvme_status == VX_NVME_OK)
			break;
		s->reason = VX_R_MANUAL;
		set_out(s, s->manual_pct * 1000, in->now_ms);
		return s->manual_pct;
	default:
		break;
	}

	/* --- curve with hysteresis: follow rises at once, falls only after a drop of hysteresis °C --- */
	cv = &c->curve[thermal_mode(s, in)];
	if (!s->tref_valid || s->tref_mode != s->mode)
		s->tref_mc = t;
	else
		s->tref_mc = hysteresis(s->tref_mc, t, cv);
	s->tref_valid = true;
	s->tref_mode = s->mode;
	s->reason = VX_R_CURVE;

	target = vx_curve_eval(cv, s->tref_mc);
	if (target > 0 && target < cv->min_pct)
		target = cv->min_pct;
	/* after a start from zero: at least min_run_s at the minimum speed */
	if (target == 0 && s->running && in->now_ms - s->run_since_ms < (uint64_t)cv->min_run_s * 1000)
		target = cv->min_pct;

	if (s->mode == VX_MANUAL && s->manual_pct > target) {
		target = s->manual_pct;
		s->reason = VX_R_MANUAL;
	}
	if (s->nvme_pct > target) {
		target = s->nvme_pct;
		s->reason = VX_R_NVME;
	}

	/* --- smoothing: up at once (or ramped after a power switch), down no faster than down_pct per 2 s --- */
	tgt_m = target * 1000;
	out = s->out_m;
	step = (int)((int64_t)c->down_pct * 1000 * (int64_t)dt / 2000);
	if (tgt_m >= out) {
		if (s->ramp_up && tgt_m > out && t < 70000) {
			out += 2 * step;
			if (out < cv->min_pct * 1000)
				out = cv->min_pct * 1000;	/* start at the minimum, never below it */
		} else {
			out = tgt_m;
		}
		if (out >= tgt_m) {
			out = tgt_m;
			s->ramp_up = false;
		}
	} else {
		s->ramp_up = false;	/* falling already: the ramp is over */
		if (target > 0) {
			out = out - step > tgt_m ? out - step : tgt_m;
		} else {
			/* towards stop: smoothly down to the minimum, then 0 (percentages below min_pct are not used) */
			floor_m = cv->min_pct * 1000;
			out = out - step > floor_m ? out - step : 0;
		}
	}
	if (out < s->nvme_pct * 1000) {
		out = s->nvme_pct * 1000;
		s->reason = VX_R_NVME;
	}
	set_out(s, out, in->now_ms);
	return (out + 500) / 1000;
}

int vx_pct_to_pwm(int pct)
{
	if (pct <= 0)
		return 0;
	if (pct >= 100)
		return 255;
	return (pct * 255 + 50) / 100;
}

const char *vx_mode_id(enum vx_mode m)
{
	return (unsigned)m < VX_MODE_COUNT ? mode_ids[m] : "?";
}

const char *vx_mode_name(enum vx_mode m)
{
	return (unsigned)m < VX_MODE_COUNT ? mode_names[m] : "?";
}

int vx_mode_from_id(const char *id)
{
	int i;

	for (i = 0; i < VX_MODE_COUNT; i++)
		if (!strcmp(id, mode_ids[i]))
			return i;
	return -1;
}

int vx_profile_mode(const char *profile)
{
	if (!strcmp(profile, "power-saver"))
		return VX_QUIET;
	if (!strcmp(profile, "balanced"))
		return VX_BALANCE;
	if (!strcmp(profile, "performance"))
		return VX_GAMES;
	return -1;
}

const char *vx_reason_id(enum vx_reason r)
{
	switch (r) {
	case VX_R_CURVE:	return "curve";
	case VX_R_MANUAL:	return "manual";
	case VX_R_MAX:		return "max";
	case VX_R_EMERGENCY:	return "emergency";
	case VX_R_HOLD:		return "hold";
	case VX_R_SENSOR_FAIL:	return "sensor-fail";
	case VX_R_NVME:		return "nvme";
	case VX_R_NVME_FAIL:	return "nvme-fail";
	case VX_R_RPM_FAIL:	return "rpm-fail";
	case VX_R_GPU_FAIL:	return "gpu-fail";
	default:		return "none";
	}
}

bool vx_manual_pct_valid(int pct)
{
	return pct == 0 || (pct >= 10 && pct <= 100);
}
