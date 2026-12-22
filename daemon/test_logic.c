// SPDX-License-Identifier: GPL-2.0-only
/* Unit tests for vortexd logic and config, no hardware. make test (ASan + UBSan). */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "config.h"
#include "hw.h"
#include "logic.h"
#include "../kernel/vortex_control.h"

static int failures, checks;

#define CHECK(cond, ...) do { \
	checks++; \
	if (!(cond)) { \
		failures++; \
		fprintf(stderr, "FAIL %s:%d: %s — ", __FILE__, __LINE__, #cond); \
		fprintf(stderr, __VA_ARGS__); \
		fputc('\n', stderr); \
	} \
} while (0)

static struct vx_config cfg;
static struct vx_state st;
static uint64_t now;

static void reset(enum vx_mode m)
{
	vx_config_defaults(VX_N6506MV, &cfg);
	vx_state_init(&st);
	st.mode = m;
	now = 1000000;
}

/* One tick: CPU °C (≤ -100 = read error), GPU °C (< 0 = none), on AC, RTX active, time step in ms. */
static int step(double cpu, double gpu, bool ac, bool active, int dt)
{
	struct vx_input in = { 0 };

	now += (uint64_t)dt;
	in.cpu_ok = cpu > -100;
	in.cpu_mc = (int)(cpu * 1000);
	in.gpu_ok = gpu >= 0;
	in.gpu_mc = (int)(gpu * 1000);
	in.on_ac = ac;
	in.gpu_active = active;
	in.now_ms = now;
	return vx_step(&st, &cfg, &in);
}

#define CPU(t) step((t), -1, true, false, 1000)

static void test_curve(void)
{
	struct vx_curve *q, *b;

	vx_config_defaults(VX_N6506MV, &cfg);
	q = &cfg.curve[VX_QUIET];
	b = &cfg.curve[VX_BALANCE];
	CHECK(vx_curve_eval(q, 59999) == 0, "silent below 60: stop");
	CHECK(vx_curve_eval(q, 60000) == 15, "silent 60 °C = 15 %%, got %d", vx_curve_eval(q, 60000));
	CHECK(vx_curve_eval(q, 65000) == 20, "silent 65 °C = 20 %%, got %d", vx_curve_eval(q, 65000));
	CHECK(vx_curve_eval(q, 84000) == 55, "silent 84 °C = 55 %%, got %d", vx_curve_eval(q, 84000));
	CHECK(vx_curve_eval(q, 89000) == 85, "silent 89 °C = 85 %%, got %d", vx_curve_eval(q, 89000));
	CHECK(vx_curve_eval(q, 99000) == 100, "above the last point: its %%");
	CHECK(vx_curve_eval(b, 20000) == 25, "balanced below the first point: its %% (like Windows)");
	CHECK(vx_curve_eval(b, 66000) == 45, "balanced 66 °C = 45 %%, got %d", vx_curve_eval(b, 66000));
	CHECK(vx_curve_eval(&cfg.curve[VX_GAMES], 85000) == 100, "gaming 85 °C = 100 %%");
}

static void test_quiet_start_stop(void)
{
	int i, p;

	reset(VX_QUIET);
	CHECK(CPU(55) == 0, "cold: 0 %%");
	CHECK(CPU(59.9) == 0, "59.9 °C: still 0 %%");
	p = CPU(61);
	CHECK(p == 16, "61 °C: start at 16 %%, got %d", p);
	/* hysteresis: a 4 °C drop changes nothing */
	CHECK(CPU(57) == 16, "57 °C (within 5 °C): hold 16 %%");
	/* drop below 56 °C: target 0, but 45 s minimum run, so hold min_pct 15 */
	p = CPU(54);		/* 2 s after start */
	CHECK(p == 15, "54 °C 2 s after start: minimum 15 %%, got %d", p);
	for (i = 0; i < 42; i++)
		p = CPU(54);	/* 44 s after start */
	CHECK(p == 15, "54 °C, 44 s after start: still 15 %%, got %d", p);
	p = CPU(54);		/* 45 s */
	CHECK(p == 0, "54 °C, 45 s after start: stop, got %d", p);
	/* heating again: start at once */
	p = CPU(70);
	CHECK(p == 25, "70 °C: 25 %% at once, got %d", p);
}

static void test_quiet_no_flapping(void)
{
	int i, p, changes = 0, last;

	reset(VX_QUIET);
	last = CPU(61);
	/* oscillating 57..61 °C: the fan must not start/stop */
	for (i = 0; i < 200; i++) {
		p = CPU(i % 2 ? 57 : 61);
		if ((p == 0) != (last == 0))
			changes++;
		last = p;
	}
	CHECK(changes == 0, "oscillating 57–61 °C: starts/stops %d", changes);
	CHECK(last > 0, "fan is running");
}

static void test_smoothing(void)
{
	int p;

	reset(VX_BALANCE);
	CHECK(CPU(82) == 80, "balanced 82 °C = 80 %%");
	p = CPU(45);		/* sharp drop: target (50 °C with hysteresis) = 28 %, slow-down −2 % per 1 s */
	CHECK(p == 78, "−2 %% per 1 s, got %d", p);
	p = CPU(45);
	CHECK(p == 76, "another −2 %%, got %d", p);
	p = step(45, -1, false, false, 2000);	/* on battery the tick is 2 s: −4 % */
	CHECK(p == 72, "−4 %% per 2 s, got %d", p);
	p = step(45, -1, true, false, 60000);	/* long gap (sleep): step capped at 5 s: −10 % */
	CHECK(p == 62, "after a pause at most −10 %%, got %d", p);
	p = CPU(90);
	CHECK(p == 100, "up at once, got %d", p);
}

static void test_emergency_and_gpu(void)
{
	int p;

	reset(VX_QUIET);
	CHECK(CPU(50) == 0, "silent, 50 °C: stop");
	p = CPU(95);
	CHECK(p == 100 && st.reason == VX_R_EMERGENCY, "CPU 95 °C: emergency 100 %%, got %d", p);
	p = CPU(80);
	CHECK(p == 98, "after the emergency: smoothly down, got %d", p);

	reset(VX_QUIET);
	p = step(50, 90, true, true, 1000);
	CHECK(p == 100 && st.reason == VX_R_EMERGENCY, "GPU 90 °C on AC, RTX active: 100 %%, got %d", p);
	reset(VX_QUIET);
	p = step(50, 90, false, true, 1000);
	CHECK(p == 100 && st.gpu_used, "already active GPU on battery remains protected, got %d", p);
	reset(VX_QUIET);
	p = step(50, 90, true, false, 1000);
	CHECK(p == 0 && !st.gpu_used, "RTX asleep: GPU ignored, got %d", p);
	reset(VX_BALANCE);
	p = step(50, 70, true, true, 1000);
	CHECK(p == 52 && st.gpu_used, "max(CPU 50, GPU 70) = 70 °C → 52 %%, got %d", p);
	reset(VX_BALANCE);
	p = step(70, 50, true, true, 1000);
	CHECK(p == 52, "max(CPU 70, GPU 50) = 70 °C → 52 %%, got %d", p);
}

static void test_sensor_fail(void)
{
	int p;

	reset(VX_BALANCE);
	CHECK(CPU(-200) == VX_OUT_AUTO, "first read failed: EC at once");
	CHECK(CPU(72) == 55, "sensor back: 55 %%");
	p = CPU(-200);
	CHECK(p == 55 && st.reason == VX_R_HOLD, "1st error: hold 55 %%, got %d", p);
	CHECK(CPU(-200) == 55, "2nd error: hold");
	CHECK(CPU(-200) == VX_OUT_AUTO && st.reason == VX_R_SENSOR_FAIL, "3rd error: hand back to the EC");
	CHECK(CPU(-200) == VX_OUT_AUTO, "and EC from then on");
	p = CPU(72);
	CHECK(p == 55, "sensor back: 55 %% again, got %d", p);

	reset(VX_MANUAL);
	st.manual_pct = 30;
	CHECK(CPU(50) == 30, "manual 30 %%");
	CPU(-200);
	CPU(-200);
	CHECK(CPU(-200) == VX_OUT_AUTO, "in manual mode too, 3 errors: EC");
}

static void test_manual_max_switch(void)
{
	int i, p = -1;

	reset(VX_MANUAL);
	st.manual_pct = 80;
	CHECK(CPU(50) == 80, "manual 80 %%");
	st.manual_pct = 20;
	CHECK(CPU(50) == 20, "manual down: 20 %% at once");
	st.manual_pct = 0;
	CHECK(CPU(50) == 0, "manual 0: stop");
	CHECK(CPU(96) == 100, "manual 0 but CPU 96 °C: emergency 100 %%");

	reset(VX_MAX);
	CHECK(CPU(40) == 100, "max: 100 %%");
	st.mode = VX_QUIET;
	for (i = 0; i < 100 && p != 0; i++)
		p = CPU(50);
	CHECK(p == 0, "max → silent at 50 °C: smoothly down to stop");
	CHECK(i >= 40, "ramp-down from 100 %% took %d s (≥ 40 s)", i);
}

static void test_nvme(void)
{
	struct vx_input in = { .cpu_ok = true, .cpu_mc = 48000, .nvme_status = VX_NVME_OK, .nvme_mc = 45000 };
	int m, p;

	for (m = VX_QUIET; m < VX_MODE_COUNT; m++) {
		reset((enum vx_mode)m);
		st.manual_pct = 0;
		in.nvme_mc = 45000;
		in.now_ms = now;
		p = vx_step(&st, &cfg, &in);
		CHECK(p >= 25 && st.nvme_pct == (m == VX_GAMES ? 35 : m == VX_BALANCE ? 30 : 25), "cold floor in mode %d", m);
		st.ramp_up = true;
		in.nvme_mc = 70000;
		in.now_ms += 1000;
		p = vx_step(&st, &cfg, &in);
		CHECK(p >= 85 && st.nvme_pct == (m == VX_GAMES ? 95 : m == VX_BALANCE ? 90 : 85), "no delay after a power change in mode %d", m);
		in.nvme_mc = 75000;
		in.now_ms += 1000;
		CHECK(vx_step(&st, &cfg, &in) == 100, "SSD at 75 °C in mode %d", m);
	}

	reset(VX_QUIET);
	in.now_ms = now;
	in.nvme_mc = 57500;
	CHECK(vx_step(&st, &cfg, &in) == 53 && st.reason == VX_R_NVME, "SSD interpolation on battery");
	in.nvme_mc = 56000;
	in.now_ms += 2000;
	CHECK(vx_step(&st, &cfg, &in) == 53, "SSD hysteresis");
	in.nvme_mc = 45000;
	in.now_ms += 2000;
	CHECK(vx_step(&st, &cfg, &in) == 49, "slow down gradually");
	in.on_ac = true;
	in.gpu_active = in.gpu_ok = true;
	in.gpu_mc = 90000;
	in.now_ms += 1000;
	CHECK(vx_step(&st, &cfg, &in) == 100 && st.reason == VX_R_EMERGENCY, "GPU can demand more cooling");
	in.gpu_active = in.gpu_ok = false;
	reset(VX_MANUAL);
	st.manual_pct = 0;
	in.cpu_mc = 88000;
	CHECK(vx_step(&st, &cfg, &in) >= 70, "manual zero retains CPU cooling");
	in.cpu_mc = 48000;
	in.nvme_status = VX_NVME_FAULT;
	in.now_ms += 1000;
	CHECK(vx_step(&st, &cfg, &in) == 100 && st.reason == VX_R_NVME_FAIL, "sensor lost at runtime");
	in.nvme_status = VX_NVME_OK;
	in.now_ms += 1000;
	CHECK(vx_step(&st, &cfg, &in) == 98, "gradual recovery after SSD returns");

	reset(VX_BALANCE);
	CHECK(vx_step(&st, &cfg, &in) < 50, "cold start");
	in.cpu_ok = false;
	in.nvme_mc = 75000;
	in.now_ms += 1000;
	CHECK(vx_step(&st, &cfg, &in) == 100, "SSD rise during transient CPU error");
	vx_step(&st, &cfg, &in);
	CHECK(vx_step(&st, &cfg, &in) == VX_OUT_AUTO, "CPU failure releases even with hot storage");
	CHECK(vx_profile_mode("power-saver") == VX_QUIET && vx_profile_mode("balanced") == VX_BALANCE &&
	      vx_profile_mode("performance") == VX_GAMES && vx_profile_mode("unknown") == -1, "desktop profile mapping");
}

static void test_fan_health(void)
{
	struct vx_input in = { .cpu_ok = true, .cpu_mc = 55000, .nvme_status = VX_NVME_OK,
			       .nvme_mc = 60000, .profile_mode = VX_GAMES, .rpm_fault = true };
	reset(VX_MANUAL);
	st.manual_pct = 10;
	in.now_ms = now;
	CHECK(vx_step(&st, &cfg, &in) == 70, "manual request cannot defeat the desktop SSD minimum");
	in.now_ms += 4999;
	CHECK(vx_step(&st, &cfg, &in) == 70, "allow the fan to spin up");
	in.now_ms++;
	CHECK(vx_step(&st, &cfg, &in) == 100 && st.reason == VX_R_RPM_FAIL, "lost RPM requests both at maximum");
	in.rpm_fault = false;
	in.now_ms += 1000;
	CHECK(vx_step(&st, &cfg, &in) == 98 && st.reason == VX_R_NVME, "tach recovery");
	in.gpu_active = true;
	CHECK(vx_step(&st, &cfg, &in) == 100 && st.reason == VX_R_GPU_FAIL, "awake GPU without EC telemetry");
	reset(VX_GAMES);
	st.ramp_up = true;
	CHECK(CPU(80) >= 90, "never delay a hot CPU on a power change");
}

static void test_pwm(void)
{
	CHECK(vx_pct_to_pwm(60) == 153, "60 %% = PWM 153");
	CHECK(vx_pct_to_pwm(40) == 102, "40 %% = PWM 102");
	CHECK(vx_pct_to_pwm(15) == 38, "15 %% = PWM 38");
	CHECK(vx_pct_to_pwm(10) == 26, "10 %% = PWM 26");
	CHECK(vx_pct_to_pwm(0) == 0 && vx_pct_to_pwm(100) == 255, "0 and 100");
	CHECK(vx_manual_pct_valid(0) && vx_manual_pct_valid(10) && !vx_manual_pct_valid(5) &&
	      !vx_manual_pct_valid(101), "manual percent: 0 or 10..100");
	CHECK(vx_mode_from_id("games") == VX_GAMES && vx_mode_from_id("x") < 0, "mode names");
}

static const char good_conf[] =
	"# example\n"
	"[general]\n"
	"interval_ac_ms = 1000\n"
	"interval_battery_ms = 2000\n"
	"emergency_cpu_c = 93\n"
	"\n"
	"[quiet]\n"
	"points = 58:15 70:25 80:40 88:70 90:100   # trailing comment\n"
	"off_below_c = 58\n"
	"min_pct = 12\n"
	"; comment\n"
	"[games]\n"
	"points = 40:40; 60:60; 85:100\n";

static void expect_bad(const char *text, const char *what, const char *needle)
{
	struct vx_config c, def;
	char err[300] = "";
	int r;

	vx_config_defaults(VX_N6506MV, &def);
	memset(&c, 0x5a, sizeof(c));
	r = vx_config_parse(VX_N6506MV, text, &c, err, sizeof(err));
	CHECK(r == VX_CONF_ERROR, "%s: an error was expected", what);
	CHECK(!memcmp(&c, &def, sizeof(c)), "%s: on error, built-in curves", what);
	CHECK(!needle || strstr(err, needle), "%s: message \"%s\" does not contain \"%s\"", what, err, needle);
}

static void test_config(void)
{
	struct vx_config c, def;
	char err[300] = "", big[2000];
	int i, n;

	vx_config_defaults(VX_N6506MV, &def);
	CHECK(!vx_config_validate(&def, err, sizeof(err)), "built-in values are valid: %s", err);

	CHECK(vx_config_parse(VX_N6506MV, good_conf, &c, err, sizeof(err)) == VX_CONF_OK, "valid config: %s", err);
	CHECK(c.emerg_cpu == 93 && c.emerg_gpu == 90, "emergency_cpu_c 93, GPU default");
	CHECK(c.curve[VX_QUIET].n == 5 && c.curve[VX_QUIET].temp[0] == 58 && c.curve[VX_QUIET].off_below == 58 &&
	      c.curve[VX_QUIET].min_pct == 12 && c.curve[VX_QUIET].min_run_s == 45, "section [quiet]");
	CHECK(c.curve[VX_GAMES].n == 3 && c.curve[VX_GAMES].pct[1] == 60, "points separated by \";\"");
	CHECK(!memcmp(&c.curve[VX_BALANCE], &def.curve[VX_BALANCE], sizeof(struct vx_curve)), "[balance] not set: built-in");
	CHECK(vx_config_parse(VX_N6506MV, "", &c, err, sizeof(err)) == VX_CONF_OK, "empty config: built-in");

	expect_bad("[quiet]\npoints = 60:15 60:30 90:100\n", "temperatures not increasing", "strictly increasing");
	expect_bad("[quiet]\npoints = 60:30 70:20 90:100\n", "speed decreasing", "must not decrease");
	expect_bad("[quiet]\npoints = 60:5 90:100\n", "5 %", "0 or 10..100");
	expect_bad("[quiet]\npoints = 60:15 90:90\n", "no 100 % at the end", "the last point");
	expect_bad("[quiet]\npoints = 60:15 96:100\n", "100 % above 95 °C", "the last point");
	expect_bad("[quiet]\npoints = 20:15 90:100\n", "20 °C", "outside 30..100");
	expect_bad("[quiet]\npoints = 60:15\n", "single point", "at least 2");
	expect_bad("[quiet]\npoints = 60-15 90:100\n", "no colon", "temperature:percent");
	expect_bad("[quiet]\npoints = 6x:15 90:100\n", "not a number", "not a number");
	expect_bad("[quiet]\nhysteresis_c = 11\n", "hysteresis 11", "0..10");
	expect_bad("[quiet]\nmin_pct = 25\n", "min_pct 25", "10..20");
	expect_bad("[quiet]\nmin_run_s = -1\n", "min_run_s -1", "0..300");
	expect_bad("[quiet]\noff_below_c = 65\n", "off_below above the first point", "off_below_c");
	expect_bad("[general]\ninterval_ac_ms = 500\n", "tick 500 ms", "1000..5000");
	expect_bad("[general]\ninterval_battery_ms = 1000\n", "battery tick 1 s", "2000..5000");
	expect_bad("[general]\nemergency_cpu_c = 96\n", "emergency 96 °C", "80..95");
	expect_bad("[general]\nemergency_gpu_c = 95\n", "GPU emergency 95", "75..90");
	expect_bad("[general]\ndown_step_pct = 4x\n", "junk in number", "not an integer");
	expect_bad("[general]\ndown_step_pct = 99999999999\n", "overflow", "not an integer");
	expect_bad("[general]\nfoo = 1\n", "unknown key", "unknown key");
	CHECK(!vx_config_parse(VX_N6506MV, "[nvme]\npoints = 40:30 65:80 72:100\nhysteresis_c = 3\n[general]\nfollow_power_profile = 0\n",
			       &c, err, sizeof(err)) && c.nvme.hysteresis == 3 && c.nvme.pct[1] == 80 &&
	      !c.follow_power_profile, "custom SSD floor and desktop opt-out");
	expect_bad("[nvme]\npoints = 45:25 76:100\n", "too late", "by 75");
	expect_bad("[nvme]\npoints = 45:0 75:100\n", "no minimum", "at least 20");
	expect_bad("[nvme]\noff_below_c = 60\n", "no stop threshold", "unknown key");
	expect_bad("[general]\nfollow_power_profile = 2\n", "nonboolean", "0 or 1");
	expect_bad("[turbo]\n", "unknown section", "unknown section");
	expect_bad("[general]\nmode_ac = manual\n", "mode_ac manual", "must be quiet");
	expect_bad("[general]\nmode_battery = turbo\n", "mode_battery turbo", "must be quiet");
	expect_bad("[quiet]\nmin_pct = 12\nmin_pct = 13\n", "repeated key", "is repeated");
	expect_bad("[quiet]\n[quiet]\n", "repeated section", "is repeated");
	expect_bad("min_pct = 12\n", "key outside section", "outside any section");
	expect_bad("[quiet\n", "broken header", "section header");
	expect_bad("[quiet]\njunk\n", "line without =", "key = value");
	expect_bad("\n\n[quiet]\n\nmin_pct = 99\n", "line number", "min_pct");
	expect_bad("\n\n[quiet]\n\njunk\n", "line number with blanks", "line 5");

	n = snprintf(big, sizeof(big), "[quiet]\npoints =");
	for (i = 0; i < 17; i++)
		n += snprintf(big + n, sizeof(big) - (size_t)n, " %d:%d", 30 + i * 3, i == 16 ? 100 : 15);
	snprintf(big + n, sizeof(big) - (size_t)n, "\n");
	expect_bad(big, "17 points", "more than 16");

	memset(big, 'x', 600);
	memcpy(big, "[quiet]\n# ", 10);
	big[600] = '\0';
	expect_bad(big, "long line", "too long");

	CHECK(vx_config_load(VX_N6506MV, "/no/such/file", &c, err, sizeof(err)) == VX_CONF_MISSING, "no file: built-in");
	CHECK(!memcmp(&c, &def, sizeof(c)), "no file: built-in values");
}

/* Power-source switch: the new mode's speed is reached smoothly (+2 × down_pct per 2 s), emergency still at once. */
static void test_power_switch(void)
{
	struct vx_config c;
	char err[300];
	int p, i;

	reset(VX_QUIET);
	CHECK(CPU(55) == 0, "silent at 55 °C: stop");
	st.mode = VX_GAMES;		/* plugged in: Gaming, ramped */
	st.ramp_up = true;
	p = CPU(55);
	CHECK(p == 15, "ramp starts at the minimum 15 %%, got %d", p);
	p = CPU(55);
	CHECK(p == 19, "+4 %% per 1 s, got %d", p);
	for (i = 0; i < 20; i++)
		p = CPU(55);
	CHECK(p == 55 && !st.ramp_up, "ramp ends at the Gaming target 55 %%, got %d", p);

	reset(VX_QUIET);
	CPU(55);
	st.mode = VX_GAMES;
	st.ramp_up = true;
	CHECK(CPU(55) == 15, "ramp started");
	CHECK(CPU(96) == 100, "emergency during the ramp: 100 %% at once");

	st.mode = VX_QUIET;		/* unplugged: Silent, smoothly down */
	st.ramp_up = true;
	p = step(55, -1, false, false, 2000);
	CHECK(p == 96 && !st.ramp_up, "battery: −4 %% per 2 s and the ramp flag cleared, got %d", p);

	reset(VX_QUIET);
	CPU(55);
	st.mode = VX_GAMES;		/* chosen by the user: no ramp */
	CHECK(CPU(55) == 55, "user switch to Gaming: 55 %% at once");

	vx_config_defaults(VX_N6506MV, &c);
	CHECK(c.mode_ac == VX_GAMES && c.mode_bat == VX_QUIET, "defaults: AC Gaming, battery Silent");
	CHECK(vx_config_parse(VX_N6506MV, "[general]\nmode_ac = balance\nmode_battery = games\n", &c, err, sizeof(err)) == VX_CONF_OK &&
	      c.mode_ac == VX_BALANCE && c.mode_bat == VX_GAMES, "mode_ac / mode_battery parsed: %s", err);
	CHECK(vx_config_load(VX_N6506MV, "vortexd.conf", &c, err, sizeof(err)) == VX_CONF_OK, "example vortexd.conf is valid: %s", err);
	vx_config_defaults(VX_N6506MV, &cfg);
	CHECK(!memcmp(&c, &cfg, sizeof(c)), "example vortexd.conf equals the built-in values");
}

static void test_board_defaults(void)
{
	struct vx_config c;
	char err[300];

	CHECK(!vx_config_load(VX_N6506MJ, "vortexd.conf", &c, err, sizeof(err)), "MJ sample parses");
	CHECK(!c.nvme_enabled && !c.follow_power_profile, "MJ keeps manual stop and AC/battery switching");
	CHECK(c.mode_ac == VX_GAMES && c.mode_bat == VX_QUIET, "MJ legacy power source modes");
	CHECK(!vx_config_parse(VX_N6506MJ, good_conf, &c, err, sizeof(err)) &&
	      !c.nvme_enabled && !c.follow_power_profile, "MJ old config stays opt-in");
	CHECK(!vx_config_parse(VX_N6506MJ, "[general]\nfollow_power_profile = 1\n", &c, err, sizeof(err)) &&
	      !c.nvme_enabled && c.follow_power_profile, "MJ may opt into profile changes alone");
	CHECK(!vx_config_parse(VX_N6506MJ, "[nvme]\n", &c, err, sizeof(err)) &&
	      c.nvme_enabled && !c.follow_power_profile, "MJ may opt into SSD cooling alone");
	CHECK(!vx_config_parse(VX_N6506MV, good_conf, &c, err, sizeof(err)) &&
	      c.nvme_enabled && c.follow_power_profile, "MV always starts with NVMe cooling");
	CHECK(vx_config_parse(VX_N6506MV, "[nvme]\nbad=yes\n", &c, err, sizeof(err)) == VX_CONF_ERROR &&
	      c.nvme_enabled && c.follow_power_profile, "MV parse errors retain SSD protection");
	vx_config_defaults(VX_BOARD_UNKNOWN, &c);
	CHECK(c.nvme_enabled, "missing DMI cannot disable SSD protection");
}

/* A private, ordinary directory stands in for the driver's sysfs files.
 * No device discovery, real fan writes or privileges. */
static void put_attr(const char *name, const char *value)
{
	FILE *f = fopen(name, "w");

	if (!f || fputs(value, f) < 0 || fclose(f)) {
		perror(name);
		exit(EXIT_FAILURE);
	}
}

static int attr_value(const char *name)
{
	FILE *f = fopen(name, "r");
	int n = -1;

	if (!f || fscanf(f, "%d", &n) != 1 || fclose(f)) {
		perror(name);
		exit(EXIT_FAILURE);
	}
	return n;
}

static void test_power_source(void)
{
	struct hw h = { .ac = "online" };
	bool ac = true;

	CHECK(!hw_read_ac(&h, &ac) && ac, "missing supply preserves startup policy");
	put_attr("online", "0\n");
	CHECK(hw_read_ac(&h, &ac) && !ac, "battery");
	put_attr("online", "unknown\n");
	CHECK(!hw_read_ac(&h, &ac) && !ac, "bad reading must not synthesize AC");
	put_attr("online", "-110\n");
	CHECK(!hw_read_ac(&h, &ac) && !ac, "negative error retains battery");
	put_attr("online", "3\n");
	CHECK(!hw_read_ac(&h, &ac) && !ac, "invalid supply state retains battery");
	CHECK(!unlink("online") && !hw_read_ac(&h, &ac) && !ac, "lost node retains battery");
	put_attr("online", "2\n");
	CHECK(hw_read_ac(&h, &ac) && ac, "programmable supply");
	put_attr("online", "0\n");
	CHECK(hw_read_ac(&h, &ac) && !ac, "valid disconnect after a programmable supply");
	put_attr("online", "1\n");
	CHECK(hw_read_ac(&h, &ac) && ac, "fixed supply");
	CHECK(!unlink("online") && !hw_read_ac(&h, &ac) && ac, "lost node retains AC");
}

static void test_controller_handoff(void)
{
	struct hw h = { .hwmon = "." };
	char dir[] = "vortex-hwmon-XXXXXX";
	int i;

	if (!mkdtemp(dir) || chdir(dir) || mkdir("device", 0700)) {
		perror("hwmon fixture");
		exit(EXIT_FAILURE);
	}
	test_power_source();
	put_attr("pwm1", "0");
	put_attr("pwm2", "0");
	put_attr("pwm1_enable", "2");
	put_attr("pwm2_enable", "2");
	CHECK(hw_apply(&h, 80) == -ENOENT && h.control == HW_UNVERIFIED, "missing flags before first manual write");
	put_attr("device/ec_manual", "cpu=0 gpu=-110\n");
	for (i = 0; i < 6; i++)
		CHECK(hw_apply(&h, 80) == -EIO && h.control == HW_UNVERIFIED, "controller timed out on try %d", i);
	CHECK(attr_value("pwm1") == 0 && attr_value("pwm2") == 0, "no duty write while ownership is unknown");
	put_attr("device/ec_manual", "cpu=0 gpu=0\n");
	CHECK(!hw_apply(&h, 80) && h.control == HW_MANUAL, "verified controller permits demand");
	CHECK(attr_value("pwm1") == 204 && attr_value("pwm2") == 204 &&
	      attr_value("pwm1_enable") == 1 && attr_value("pwm2_enable") == 1, "both fans enabled");

	/* Second fan fails after the first write. The local enable files
	 * accept auto, but one real flag still says manual. */
	CHECK(unlink("pwm2") == 0, "simulate partial write");
	put_attr("device/ec_manual", "cpu=1 gpu=0\n");
	CHECK(hw_apply(&h, 100) == -ENOENT && h.control == HW_UNVERIFIED, "partial application lost control");
	CHECK(attr_value("pwm1") == 255 && attr_value("pwm1_enable") == 2 && attr_value("pwm2_enable") == 2,
	      "release requested for both channels");
	put_attr("pwm2", "0");
	put_attr("device/ec_manual", "cpu=0 gpu=1\n");
	CHECK(hw_apply(&h, 60) == -EIO && attr_value("pwm1") == 255 && attr_value("pwm2") == 0,
	      "no re-enable on one manual flag");
	put_attr("device/ec_manual", "cpu=0\n");
	CHECK(hw_apply(&h, VX_OUT_AUTO) == -EIO && h.control == HW_UNVERIFIED, "truncated readback");
	put_attr("device/ec_manual", "cpu=0 gpu=0\n");
	CHECK(!hw_apply(&h, VX_OUT_AUTO) && h.control == HW_FIRMWARE, "firmware control verified");
	/* One good handoff during a USB-C dropout, then the EC times out
	 * again before the next tick. No new PWM or manual enable is safe. */
	put_attr("device/ec_manual", "cpu=-110 gpu=-110\n");
	CHECK(hw_apply(&h, 60) == -EIO && h.control == HW_UNVERIFIED, "expired handoff must be verified again");
	CHECK(attr_value("pwm1") == 255 && attr_value("pwm2") == 0 &&
	      attr_value("pwm1_enable") == 2 && attr_value("pwm2_enable") == 2, "no takeover on stale handoff");
	put_attr("device/ec_manual", "cpu=0 gpu=0\n");
	CHECK(!hw_apply(&h, VX_OUT_AUTO) && h.control == HW_FIRMWARE, "release-only retry");
	CHECK(!hw_apply(&h, 60) && attr_value("pwm1") == 153 && attr_value("pwm2") == 153, "fresh duty after recovery");

	/* The kernel watchdog may drop manual mode between daemon ticks. */
	put_attr("pwm2_enable", "2");
	put_attr("device/ec_manual", "cpu=0 gpu=-110\n");
	CHECK(hw_apply(&h, 60) == -EIO && h.control == HW_UNVERIFIED, "detect lost second channel");
	CHECK(attr_value("pwm1_enable") == 2 && attr_value("pwm2_enable") == 2, "request both channels back in auto");
	put_attr("device/ec_manual", "cpu=0 gpu=0\n");
	CHECK(!hw_apply(&h, VX_OUT_AUTO) && !hw_apply(&h, 80) && h.control == HW_MANUAL,
	      "both channels recover after watchdog release");
	CHECK(!hw_apply(&h, VX_OUT_AUTO) && h.control == HW_FIRMWARE, "CPU sensor loss returns to auto");
	CHECK(unlink("pwm1_enable") == 0, "simulate missing first channel");
	put_attr("pwm2_enable", "1");
	CHECK(hw_release(&h) == -ENOENT && h.control == HW_UNVERIFIED && attr_value("pwm2_enable") == 2,
	      "still release second fan if the first fails");
	CHECK(!unlink("pwm1") && !unlink("pwm2") && !unlink("pwm2_enable") && !unlink("device/ec_manual") &&
	      !rmdir("device") && !chdir("..") && !rmdir(dir), "clean up hwmon fixture");
}

/* Exercise the driver's own handshake without opening a device. */
struct vortex {
	unsigned char count, mode[VORTEX_FANS];
	int table_error, flag_error[VORTEX_FANS], restore_error;
	int probes, reads[VORTEX_FANS], handoffs, restores, checks;
};

static void vortex_checked(struct vortex *v, int previous, int result)
{
	(void)previous;
	(void)result;
	v->checks++;
}

static int vortex_fan_count(struct vortex *v, unsigned char *count)
{
	v->probes++;
	*count = v->count;
	return v->table_error;
}

static int ht_get_manual(struct vortex *v, int ch, unsigned char *mode)
{
	v->reads[ch]++;
	*mode = v->mode[ch];
	return v->flag_error[ch];
}

static int vortex_handoff(struct vortex *v, bool manual)
{
	v->handoffs++;
	if (!manual)
		return 0;
	v->restores++;
	if (v->restore_error)
		return v->restore_error;
	v->mode[0] = v->mode[1] = 0;
	return 0;
}

static void test_driver_discovery(void)
{
	struct vortex v = { .count = VORTEX_FANS, .table_error = -ETIMEDOUT };
	struct vortex_control gate = { .error = -EAGAIN };

	CHECK(vortex_access(&gate, &v, true, true) == -ETIMEDOUT && v.probes == 1 &&
	      v.reads[0] == 0 && v.handoffs == 0, "boot timeout cannot select or enable either fan");
	v.table_error = 0;
	CHECK(vortex_access(&gate, &v, false, true) == -ETIMEDOUT &&
	      vortex_access(&gate, &v, true, false) == -ETIMEDOUT && v.probes == 1,
	      "manual, keepalive, reads and the second release during backoff cannot retry");
	v.mode[0] = 1;
	v.flag_error[1] = -ETIMEDOUT;
	CHECK(vortex_access(&gate, &v, true, true) == -ETIMEDOUT && v.handoffs == 0,
	      "one readable flag is insufficient");
	v.flag_error[1] = 0;
	v.restore_error = -EIO;
	CHECK(vortex_access(&gate, &v, true, true) == -EIO && v.restores == 1 &&
	      vortex_access(&gate, &v, false, true) == -EIO, "failed return to firmware stays pending");
	v.restore_error = 0;
	CHECK(!vortex_access(&gate, &v, true, true) && v.restores == 2 && v.mode[0] == 0 &&
	      v.reads[0] == 3 && v.reads[1] == 3, "recovery checks both channels and clears stale manual state");
	CHECK(!vortex_access(&gate, &v, false, true) && !vortex_access(&gate, &v, true, true) &&
	      v.probes == 4 && v.checks == 4, "verified control does not poll the table on every heartbeat");

	gate.blocked = true;
	CHECK(vortex_access(&gate, &v, true, true) == -EBUSY &&
	      vortex_access(&gate, &v, false, true) == -EBUSY && v.probes == 4, "sleep blocks EC access");
	vortex_resume_control(&gate);
	CHECK(vortex_access(&gate, &v, false, true) == -EAGAIN && v.probes == 4,
	      "resume invalidates the pre-sleep handshake");
	CHECK(!vortex_access(&gate, &v, true, true) && v.probes == 5 && v.restores == 2,
	      "clean resume checks flags without an unnecessary release write");
	vortex_resume_control(&gate);
	v.count = 1;
	CHECK(vortex_access(&gate, &v, true, true) == -EPROTO && v.handoffs == 3,
	      "unexpected fan count denies control before selecting a fan");
	v.count = VORTEX_FANS;
	vortex_resume_control(&gate);
	CHECK(vortex_access(&gate, &v, true, true) == -EPROTO && v.probes == 6,
	      "protocol failure stays closed across resume");
	gate.error = -EAGAIN;
	v.flag_error[0] = -EPROTO;
	CHECK(vortex_access(&gate, &v, true, true) == -EPROTO && v.reads[1] == 4 &&
	      v.handoffs == 3, "invalid first flag prevents a handoff");
	gate.blocked = true;
	v.flag_error[0] = 0;
	CHECK(vortex_recheck(&gate, &v) == -EPROTO && v.probes == 7 && v.checks == 7,
	      "final release never retries an incompatible controller");
	gate.error = -EIO;
	v.mode[1] = 1;
	CHECK(!vortex_recheck(&gate, &v) && !v.mode[1] && v.restores == 3 && gate.blocked &&
	      vortex_access(&gate, &v, false, true) == -EBUSY,
	      "a final retry can release an override without re-opening access during sleep");
}

int main(void)
{
	test_driver_discovery();
	test_controller_handoff();
	test_board_defaults();
	test_curve();
	test_quiet_start_stop();
	test_quiet_no_flapping();
	test_smoothing();
	test_emergency_and_gpu();
	test_sensor_fail();
	test_manual_max_switch();
	test_pwm();
	test_nvme();
	test_fan_health();
	test_config();
	test_power_switch();
	printf("%s: %d checks, %d failed\n", failures ? "FAIL" : "OK", checks, failures);
	return failures ? 1 : 0;
}
