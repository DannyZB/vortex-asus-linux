// SPDX-License-Identifier: GPL-2.0-only
/*
 * vortex — terminal command: vortex status | vortex mode <mode> | vortex manual <percent>
 * Talks to the vortexd service over D-Bus (org.vortex.Fan1). Changing the mode requires the active session (polkit).
 */
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <systemd/sd-bus.h>

#define BUS_NAME	"org.vortex.Fan1"
#define OBJ_PATH	"/org/vortex/Fan1"
#define IFACE		"org.vortex.Fan1"

static const struct { const char *id, *name; } modes[] = {
	{ "quiet", "Silent" }, { "balance", "Balanced" }, { "games", "Gaming" },
	{ "max", "Max" }, { "manual", "Manual" }, { "auto", "Follow desktop / power source" },
	{ "boost", "Full speed for 2 minutes" },
};

static const char *mode_name(const char *id)
{
	size_t i;

	for (i = 0; i < sizeof(modes) / sizeof(modes[0]); i++)
		if (!strcmp(id, modes[i].id))
			return modes[i].name;
	return id;
}

static void usage(void)
{
	printf("vortex status              — mode, speed, temperatures, fan RPM\n"
	       "vortex mode <mode>         — auto, boost (2 min), quiet (Silent), balance (Balanced), games (Gaming), max (Max), manual (Manual)\n"
	       "vortex manual <percent>    — Request 0 or 10..100. Thermal minimums still apply.\n"
	       "vortex mode auto           — Follow the desktop profile or AC/battery defaults.\n"
	       "Overrides last until the next power source or desktop profile change or reboot.\n");
}

static int get_s(sd_bus *bus, const char *prop, char **out)
{
	return sd_bus_get_property_string(bus, BUS_NAME, OBJ_PATH, IFACE, prop, NULL, out);
}

static int get_basic(sd_bus *bus, const char *prop, char type, void *out)
{
	sd_bus_message *reply = NULL;
	char sig[2] = { type, 0 };
	int r;

	r = sd_bus_get_property(bus, BUS_NAME, OBJ_PATH, IFACE, prop, NULL, &reply, sig);
	if (r >= 0)
		r = sd_bus_message_read_basic(reply, type, out);
	sd_bus_message_unref(reply);
	return r;
}

static const char *control_text(const char *c)
{
	if (!strcmp(c, "curve")) return "CPU/GPU curve";
	if (!strcmp(c, "nvme")) return "NVMe curve";
	if (!strcmp(c, "nvme-fail")) return "NVMe unavailable, requesting full cooling";
	if (!strcmp(c, "write-fail")) return "fan command failed, actual duty unconfirmed";
	if (!strcmp(c, "manual")) return "manual";
	if (!strcmp(c, "max")) return "max";
	if (!strcmp(c, "boost")) return "temporary boost";
	if (!strcmp(c, "rpm-fail")) return "check fans / missing RPM";
	if (!strcmp(c, "gpu-fail")) return "GPU temperature unavailable";
	if (!strcmp(c, "emergency")) return "EMERGENCY (overheat)";
	if (!strcmp(c, "hold")) return "holding last % (sensor read failed)";
	if (!strcmp(c, "ec-auto")) return "handed back to the laptop (EC)";
	if (!strcmp(c, "paused")) return "paused (sleep)";
	return c;
}

static int status(sd_bus *bus)
{
	char *mode = NULL, *mac = NULL, *mbat = NULL, *ctl = NULL, *profile = NULL;
	int on_ac = 0, power_known = 1, gpu_active = 0, pct = -1, rpm_c = -1, rpm_g = -1, r;
	double tc = -1, tg = -1, tn = -1;
	int floor = -1, override = 0;
	uint32_t manual = 0, remaining = 0;

	r = get_s(bus, "Mode", &mode);
	if (r < 0)
		return r;
	get_s(bus, "ModeAC", &mac);
	get_s(bus, "ModeBattery", &mbat);
	get_s(bus, "Control", &ctl);
	get_s(bus, "PowerProfile", &profile);
	get_basic(bus, "BoostSeconds", 'u', &remaining);
	get_basic(bus, "Override", 'b', &override);
	get_basic(bus, "NvmeTemp", 'd', &tn);
	get_basic(bus, "NvmeFloor", 'i', &floor);
	get_basic(bus, "OnAC", 'b', &on_ac);
	/* Older daemons only export OnAC. */
	get_basic(bus, "PowerSourceKnown", 'b', &power_known);
	get_basic(bus, "GpuActive", 'b', &gpu_active);
	get_basic(bus, "Percent", 'i', &pct);
	get_basic(bus, "ManualPercent", 'u', &manual);
	get_basic(bus, "CpuRpm", 'i', &rpm_c);
	get_basic(bus, "GpuRpm", 'i', &rpm_g);
	get_basic(bus, "CpuTemp", 'd', &tc);
	get_basic(bus, "GpuTemp", 'd', &tg);

	printf("Mode:        %s", mode_name(mode));
	if (!strcmp(mode, "manual"))
		printf(" (%u %%)", manual);
	printf("   [%s%s]\n", !power_known ? "power source unknown" : on_ac ? "on AC" : "on battery", override ? ", override" : "");
	if (profile && *profile)
		printf("Desktop:     %s\n", profile);
	else
		printf("Power modes: AC — %s, battery — %s\n", mac ? mode_name(mac) : "?", mbat ? mode_name(mbat) : "?");
	printf("Control:     %s", ctl ? control_text(ctl) : "?");
	if (pct >= 0)
		printf(", %d %%", pct);
	if (remaining)
		printf(" (%u s left)", remaining);
	printf("\n");
	if (tc >= 0)
		printf("CPU:         %.0f °C", tc);
	else
		printf("CPU:         — °C");
	printf(", fan %d RPM\n", rpm_c);
	if (tg >= 0)
		printf("GPU:         %.0f °C (RTX active)", tg);
	else
		printf("GPU:         not used (%s)", gpu_active ? "read failed" : "RTX asleep");
	printf(", fan %d RPM\n", rpm_g);
	if (tn >= 0)
		printf("NVMe:        %.1f °C composite, requested minimum %d %% on both fans\n", tn, floor);
	else if (floor > 0)
		printf("NVMe:        sensor unavailable, requested minimum %d %%\n", floor);
	free(mode); free(mac); free(mbat); free(ctl); free(profile);
	return 0;
}

int main(int argc, char **argv)
{
	sd_bus_error e = SD_BUS_ERROR_NULL;
	sd_bus *bus = NULL;
	bool user = false;
	int r, i = 1;
	char *end;
	long pct;

	if (argc > 1 && !strcmp(argv[1], "--user")) {	/* tests: service on the session bus */
		user = true;
		i++;
	}
	if (argc <= i || !strcmp(argv[i], "-h") || !strcmp(argv[i], "--help") || !strcmp(argv[i], "help")) {
		usage();
		return argc <= i ? 1 : 0;
	}
	r = user ? sd_bus_open_user(&bus) : sd_bus_open_system(&bus);
	if (r < 0) {
		fprintf(stderr, "cannot connect to D-Bus: %s\n", strerror(-r));
		return 1;
	}

	if (!strcmp(argv[i], "status") && argc == i + 1) {
		r = status(bus);
	} else if (!strcmp(argv[i], "mode") && argc == i + 2) {
		r = sd_bus_call_method(bus, BUS_NAME, OBJ_PATH, IFACE, "SetMode", &e, NULL, "s", argv[i + 1]);
		if (r >= 0)
			printf("Mode: %s\n", mode_name(argv[i + 1]));
	} else if (!strcmp(argv[i], "manual") && argc == i + 2) {
		pct = strtol(argv[i + 1], &end, 10);
		if (*end || end == argv[i + 1] || pct < 0 || pct > 100) {
			fprintf(stderr, "percent: 0 or 10..100\n");
			sd_bus_unref(bus);
			return 2;
		}
		r = sd_bus_call_method(bus, BUS_NAME, OBJ_PATH, IFACE, "SetManualPercent", &e, NULL, "u",
				       (uint32_t)pct);
		if (r >= 0)
			printf("Mode: Manual, %ld %% requested (thermal minimums apply)\n", pct);
	} else {
		usage();
		sd_bus_unref(bus);
		return 2;
	}

	if (r < 0) {
		if (sd_bus_error_has_name(&e, SD_BUS_ERROR_SERVICE_UNKNOWN) ||
		    sd_bus_error_has_name(&e, SD_BUS_ERROR_NAME_HAS_NO_OWNER) || r == -ENXIO)
			fprintf(stderr, "the vortexd service is not running (systemctl status vortexd)\n");
		else
			fprintf(stderr, "error: %s\n", e.message ? e.message : strerror(-r));
	}
	sd_bus_error_free(&e);
	sd_bus_unref(bus);
	return r < 0 ? 1 : 0;
}
