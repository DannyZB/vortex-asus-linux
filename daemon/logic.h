/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * vortexd logic without hardware: curves, hysteresis, minimum run time, smoothing,
 * emergency protection, sensor failure. Pure functions, covered by unit tests (test_logic.c).
 */
#ifndef VORTEX_LOGIC_H
#define VORTEX_LOGIC_H

#include <stdbool.h>
#include <stdint.h>

#define VX_MAX_POINTS	16
#define VX_OUT_AUTO	(-1)	/* hand the fans back to the EC */

enum vx_mode { VX_QUIET, VX_BALANCE, VX_GAMES, VX_MAX, VX_MANUAL, VX_MODE_COUNT };
#define VX_CURVES	3	/* the first three modes have a curve */

struct vx_curve {
	int n;
	int temp[VX_MAX_POINTS];	/* °C, strictly increasing */
	int pct[VX_MAX_POINTS];		/* %, non-decreasing; 0 or 10..100 */
	int off_below;			/* °C: below it 0 % (stop); 0 = the fan never stops */
	int hysteresis;			/* °C: speed drops only after the temperature has fallen this much */
	int min_run_s;			/* after a start from 0, run at least this long, s */
	int min_pct;			/* nonzero speed is never below this, % (10..20) */
};

enum vx_board { VX_BOARD_UNKNOWN, VX_N6506MJ, VX_N6506MV };

struct vx_config {
	struct vx_curve curve[VX_CURVES];
	struct vx_curve nvme;		/* minimum duty for the hottest PCIe NVMe composite */
	int nvme_enabled;		/* always enabled on MV, explicit [nvme] on MJ */
	int follow_power_profile;	/* read desktop ActiveProfile when available */
	int interval_ac_ms;		/* tick on AC */
	int interval_bat_ms;		/* tick on battery */
	int emerg_cpu;			/* °C: CPU at or above → 100 % */
	int emerg_gpu;			/* °C: GPU at or above → 100 % (only when its temperature is used) */
	int down_pct;			/* slow-down no faster than this, % per 2 s */
	int fail_limit;			/* this many failed CPU reads in a row → hand back to the EC */
	int mode_ac;			/* enum vx_mode chosen when running on AC (quiet/balance/games/max) */
	int mode_bat;			/* enum vx_mode chosen when running on battery */
};

enum vx_nvme_status { VX_NVME_ABSENT, VX_NVME_OK, VX_NVME_FAULT };

struct vx_input {
	enum vx_nvme_status nvme_status;
	int nvme_mc;
	enum vx_mode profile_mode;	/* preserve this thermal minimum in manual mode */
	bool rpm_fault;			/* commanded to run but at least one tach is missing or stalled */
	bool cpu_ok;
	int cpu_mc;			/* milli-°C */
	bool gpu_ok;			/* GPU temperature was read (the caller reads it only if the RTX is active) */
	int gpu_mc;
	bool on_ac;
	bool gpu_active;		/* runtime_status RTX = active */
	uint64_t now_ms;		/* monotonic time */
};

enum vx_reason { VX_R_NONE, VX_R_CURVE, VX_R_MANUAL, VX_R_MAX, VX_R_EMERGENCY, VX_R_HOLD, VX_R_SENSOR_FAIL,
		 VX_R_NVME, VX_R_NVME_FAIL, VX_R_RPM_FAIL, VX_R_GPU_FAIL };

struct vx_state {
	enum vx_mode mode;
	int manual_pct;
	bool ramp_up;			/* set by the caller on a power-source mode switch: rise smoothly too
					 * (2 × down_pct per 2 s) until the target is reached; emergency ignores it */

	/* internal */
	bool started;
	uint64_t last_ms;
	int out_m;			/* current output, thousandths of a % */
	bool running;
	uint64_t run_since_ms;
	bool tref_valid;
	bool rpm_pending;
	uint64_t rpm_since_ms;
	int nvme_ref_mc;
	int nvme_pct;
	int tref_mc;			/* temperature with hysteresis */
	enum vx_mode tref_mode;
	bool have_cpu;
	int cpu_last_mc;
	int fails;

	/* for D-Bus / the log */
	enum vx_reason reason;
	bool gpu_used;
	int temp_mc;			/* temperature the output was computed from */
};

void vx_config_defaults(enum vx_board board, struct vx_config *c);
void vx_state_init(struct vx_state *s);

/* Curve: linear between points; below the first point its %, above the last its %; below off_below 0. */
int vx_curve_eval(const struct vx_curve *c, int temp_mc);

/* One tick. Returns % (0..100) for both fans or VX_OUT_AUTO. */
int vx_step(struct vx_state *s, const struct vx_config *c, const struct vx_input *in);

/* PWM 0..255 = round(% * 255 / 100), as on Windows. */
int vx_pct_to_pwm(int pct);

const char *vx_mode_id(enum vx_mode m);		/* quiet, balance, games, max, manual */
const char *vx_mode_name(enum vx_mode m);	/* \"Silent\", … */
int vx_mode_from_id(const char *id);		/* -1 if there is no such mode */
const char *vx_reason_id(enum vx_reason r);
int vx_profile_mode(const char *profile);	/* desktop profile or -1 for AC/battery fallback */

/* Manual percent: 0 (stop) or 10..100; below 10 % was never measured (test T4). */
bool vx_manual_pct_valid(int pct);

#endif
