// SPDX-License-Identifier: GPL-2.0-only
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "hw.h"

static int read_str(const char *path, char *buf, size_t len)
{
	ssize_t n;
	int fd;

	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -errno;
	n = read(fd, buf, len - 1);
	close(fd);
	if (n < 0)
		return -EIO;
	buf[n] = '\0';
	while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == ' '))
		buf[--n] = '\0';
	return 0;
}

static bool read_long(const char *path, long *v)
{
	char buf[64], *end;

	if (!*path || read_str(path, buf, sizeof(buf)))
		return false;
	errno = 0;
	*v = strtol(buf, &end, 10);
	return !errno && end != buf && !*end;
}

static int write_str(const char *path, const char *val)
{
	size_t len = strlen(val);
	ssize_t n;
	int fd;

	fd = open(path, O_WRONLY | O_CLOEXEC);
	if (fd < 0)
		return -errno;
	n = write(fd, val, len);
	if (n < 0)
		n = -errno;
	close(fd);
	if (n < 0)
		return (int)n;
	return (size_t)n == len ? 0 : -EIO;
}

/* Scan base/<prefix>*: find the entry whose file key contains want; store the path base/<entry>. */
static bool find_entry(const char *base, const char *prefix, const char *key, const char *want,
		       char *out, size_t outlen)
{
	char path[2 * HW_PATH_MAX], buf[64];
	struct dirent *d;
	DIR *dir;
	bool found = false;

	dir = opendir(base);
	if (!dir)
		return false;
	while (!found && (d = readdir(dir))) {
		if (strncmp(d->d_name, prefix, strlen(prefix)))
			continue;
		if (snprintf(path, sizeof(path), "%s/%s/%s", base, d->d_name, key) >= (int)sizeof(path))
			continue;
		if (!read_str(path, buf, sizeof(buf)) && !strcmp(buf, want)) {
			int n = snprintf(out, outlen, "%s/%s", base, d->d_name);

			found = n > 0 && (size_t)n < outlen;
		}
	}
	closedir(dir);
	return found;
}

static void find_rtx(struct hw *h)
{
	char path[2 * HW_PATH_MAX], v[32], cls[32];
	struct dirent *d;
	DIR *dir;
	int n;

	h->rtx[0] = '\0';
	dir = opendir("/sys/bus/pci/devices");
	if (!dir)
		return;
	while ((d = readdir(dir))) {
		if (d->d_name[0] == '.')
			continue;
		snprintf(path, sizeof(path), "/sys/bus/pci/devices/%s/vendor", d->d_name);
		if (read_str(path, v, sizeof(v)) || strcmp(v, "0x10de"))
			continue;
		snprintf(path, sizeof(path), "/sys/bus/pci/devices/%s/class", d->d_name);
		if (read_str(path, cls, sizeof(cls)) || strncmp(cls, "0x03", 4))
			continue;	/* display controller only, not the HDMI audio function */
		n = snprintf(h->rtx, sizeof(h->rtx), "/sys/bus/pci/devices/%s/power/runtime_status", d->d_name);
		if (n < 0 || (size_t)n >= sizeof(h->rtx))
			h->rtx[0] = '\0';
		break;
	}
	closedir(dir);
}

int hw_discover(struct hw *h)
{
	char dir[HW_PATH_MAX], real[PATH_MAX];
	int ret = 0;

	h->control = HW_UNVERIFIED;
	h->hwmon[0] = h->cpu_temp[0] = h->gpu_temp[0] = h->ac[0] = '\0';
	/* Only an identified MJ may use the original policy without an SSD minimum. */
	h->board = VX_BOARD_UNKNOWN;
	if (!read_str("/sys/class/dmi/id/board_name", dir, sizeof(dir))) {
		if (!strcmp(dir, "N6506MJ"))
			h->board = VX_N6506MJ;
		else if (!strcmp(dir, "N6506MV"))
			h->board = VX_N6506MV;
	}
	if (!h->nvme_expected && h->board != VX_N6506MJ)
		h->nvme_expected = 1;
	if (find_entry("/sys/class/hwmon", "hwmon", "name", "vortex", dir, sizeof(dir)) &&
	    realpath(dir, real) && strlen(real) < sizeof(h->hwmon))
		memcpy(h->hwmon, real, strlen(real) + 1);
	else if (!h->dry_run)
		ret = -ENODEV;
	if (find_entry("/sys/class/thermal", "thermal_zone", "type", "x86_pkg_temp", dir, sizeof(dir)))
		snprintf(h->cpu_temp, sizeof(h->cpu_temp), "%.*s/temp", (int)sizeof(h->cpu_temp) - 6, dir);
	else
		ret = -ENODEV;
	if (find_entry("/sys/class/thermal", "thermal_zone", "type", "SE10", dir, sizeof(dir)))
		snprintf(h->gpu_temp, sizeof(h->gpu_temp), "%.*s/temp", (int)sizeof(h->gpu_temp) - 6, dir);
	find_rtx(h);
	return ret;
}

/* Valid temperature: 1..124 °C (as in the Windows program), anything else is a read error. */
static bool read_temp(const char *path, int *mc)
{
	long v;

	if (!read_long(path, &v) || v < 1000 || v > 124000)
		return false;
	*mc = (int)v;
	return true;
}

bool hw_read_cpu(struct hw *h, int *mc)
{
	return read_temp(h->cpu_temp, mc);
}

bool hw_read_gpu(struct hw *h, int *mc)
{
	return read_temp(h->gpu_temp, mc);
}

/* Re-discover the hwmon node after resets and suspend. Never mix NVMe Composite
 * with device-specific temperature sensors or network-attached controllers. */
enum vx_nvme_status hw_read_nvme(struct hw *h, int *mc)
{
	const char *root = "/sys/class/nvme";
	char base[HW_PATH_MAX], dir[HW_PATH_MAX], path[HW_PATH_MAX + 32], buf[64];
	unsigned int count = 0;
	struct dirent *d;
	bool fault = false;
	int temp, n;
	DIR *controllers = opendir(root);

	*mc = 0;
	if (!controllers)
		return h->nvme_expected ? VX_NVME_FAULT : VX_NVME_ABSENT;
	while ((d = readdir(controllers))) {
		if (strncmp(d->d_name, "nvme", 4))
			continue;
		n = snprintf(base, sizeof(base), "%s/%s", root, d->d_name);
		if (n < 0 || (size_t)n >= sizeof(base)) {
			fault = true;
			continue;
		}
		snprintf(path, sizeof(path), "%s/transport", base);
		if (read_str(path, buf, sizeof(buf))) {
			fault = true;
			continue;
		}
		if (strcmp(buf, "pcie"))
			continue;
		count++;
		if (!find_entry(base, "hwmon", "name", "nvme", dir, sizeof(dir))) {
			fault = true;
			continue;
		}
		snprintf(path, sizeof(path), "%s/temp1_label", dir);
		if (read_str(path, buf, sizeof(buf)) || strcmp(buf, "Composite")) {
			fault = true;
			continue;
		}
		snprintf(path, sizeof(path), "%s/temp1_input", dir);
		if (!read_temp(path, &temp)) {
			fault = true;
			continue;
		}
		if (temp > *mc)
			*mc = temp;
	}
	closedir(controllers);
	if (count > h->nvme_expected)
		h->nvme_expected = count;
	if (fault || count < h->nvme_expected)
		return VX_NVME_FAULT;
	return count ? VX_NVME_OK : VX_NVME_ABSENT;
}

bool hw_read_ac(struct hw *h, bool *on_ac)
{
	char dir[HW_PATH_MAX];
	long v;

	/* Mains may appear after startup or resume. Keep its path across transient errors. */
	if (!*h->ac) {
		if (!find_entry("/sys/class/power_supply", "", "type", "Mains", dir, sizeof(dir)))
			return false;
		snprintf(h->ac, sizeof(h->ac), "%.*s/online", (int)sizeof(h->ac) - 8, dir);
	}
	/* Linux power_supply ABI: offline, fixed supply, programmable supply. */
	if (!read_long(h->ac, &v) || v < 0 || v > 2)
		return false;
	*on_ac = v != 0;
	return true;
}

bool hw_gpu_active(struct hw *h)
{
	char buf[32];

	return *h->rtx && !read_str(h->rtx, buf, sizeof(buf)) && !strcmp(buf, "active");
}

bool hw_read_rpm(struct hw *h, int ch, int *rpm)
{
	char path[HW_PATH_MAX + 16];
	long v;

	snprintf(path, sizeof(path), "%s/fan%d_input", h->hwmon, ch);
	if (!*h->hwmon || !read_long(path, &v) || v < 0 || v > 20000)
		return false;
	*rpm = (int)v;
	return true;
}

static int write_attr(struct hw *h, const char *attr, const char *val)
{
	char path[HW_PATH_MAX + 32];

	if (h->dry_run)
		return 0;
	if (!*h->hwmon)
		return -ENODEV;
	snprintf(path, sizeof(path), "%s/%s", h->hwmon, attr);
	return write_str(path, val);
}

static int set_pwm(struct hw *h, int pwm)
{
	char val[8], path[HW_PATH_MAX + 32], attr[32];
	long en;
	int ch, ret;

	if (pwm < 0 || pwm > 255)
		return -EINVAL;
	snprintf(val, sizeof(val), "%d", pwm);
	for (ch = 1; ch <= 2; ch++) {
		/* PWM first. The module caches it and counts it as a heartbeat. */
		snprintf(attr, sizeof(attr), "pwm%d", ch);
		ret = write_attr(h, attr, val);
		if (ret)
			return ret;
		if (h->dry_run)
			continue;
		snprintf(path, sizeof(path), "%s/pwm%d_enable", h->hwmon, ch);
		/* A watchdog release can clear the cached enable even when the EC
		 * did not answer. Release both channels before any new takeover. */
		if (!read_long(path, &en) || en != (h->control == HW_MANUAL ? 1 : 2))
			return -EIO;
		if (en == 2) {
			snprintf(attr, sizeof(attr), "pwm%d_enable", ch);
			ret = write_attr(h, attr, "1");
			if (ret)
				return ret;
		}
	}
	return 0;
}

int hw_release(struct hw *h)
{
	char path[HW_PATH_MAX + 32], flags[64];
	int r1, r2, ret;

	h->control = HW_UNVERIFIED;
	r1 = write_attr(h, "pwm1_enable", "2");
	r2 = write_attr(h, "pwm2_enable", "2");
	if (r1 || r2)
		return r1 ? r1 : r2;
	/* The module clears its cached enables even if the EC timed out.
	 * Only the platform attribute reads both flags from the controller. */
	if (!h->dry_run) {
		snprintf(path, sizeof(path), "%s/device/ec_manual", h->hwmon);
		ret = read_str(path, flags, sizeof(flags));
		if (ret)
			return ret;
		if (strcmp(flags, "cpu=0 gpu=0"))
			return -EIO;
	}
	h->control = HW_FIRMWARE;
	return 0;
}

int hw_apply(struct hw *h, int pct)
{
	int ret;

	if (pct == VX_OUT_AUTO)
		return h->control == HW_FIRMWARE ? 0 : hw_release(h);
	if (pct < 0 || pct > 100)
		return -EINVAL;
	/* A successful release on a previous tick does not establish that
	 * the EC still responds. Verify both flags on the takeover tick,
	 * including after a transient recovery. Steady manual updates skip it. */
	if (h->control != HW_MANUAL) {
		ret = hw_release(h);
		if (ret)
			return ret;
	}
	ret = set_pwm(h, vx_pct_to_pwm(pct));
	if (ret) {
		/* A partial write may already have enabled the first fan. */
		hw_release(h);
		return ret;
	}
	h->control = HW_MANUAL;
	return 0;
}
