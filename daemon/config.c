// SPDX-License-Identifier: GPL-2.0-only
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "config.h"

#define CONF_MAX_SIZE	(64 * 1024)
#define LINE_MAX_LEN	512

__attribute__((format(printf, 4, 5)))
static int fail(char *err, size_t errlen, int line, const char *fmt, ...)
{
	char msg[256];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(msg, sizeof(msg), fmt, ap);
	va_end(ap);
	if (line > 0)
		snprintf(err, errlen, "line %d: %s", line, msg);
	else
		snprintf(err, errlen, "%s", msg);
	return VX_CONF_ERROR;
}

static char *trim(char *s)
{
	char *e;

	while (isspace((unsigned char)*s))
		s++;
	e = s + strlen(s);
	while (e > s && isspace((unsigned char)e[-1]))
		*--e = '\0';
	return s;
}

/* An integer with no trailing junk: digits (and a minus) only, within int range. */
static int parse_int(const char *s, int *v)
{
	char *end;
	long x;

	if (!*s)
		return -1;
	errno = 0;
	x = strtol(s, &end, 10);
	if (errno || *end || x < INT_MIN || x > INT_MAX)
		return -1;
	*v = (int)x;
	return 0;
}

/* points = 60:15 70:25 … (separators: space, \",\" or \";\") */
static int parse_points(char *val, struct vx_curve *c, char *err, size_t errlen, int line)
{
	char *tok, *save = NULL, *colon;
	int n = 0, t, p;

	for (tok = strtok_r(val, " \t,;", &save); tok; tok = strtok_r(NULL, " \t,;", &save)) {
		if (n >= VX_MAX_POINTS)
			return fail(err, errlen, line, "more than %d points", VX_MAX_POINTS);
		colon = strchr(tok, ':');
		if (!colon)
			return fail(err, errlen, line, "point \"%s\": expected temperature:percent", tok);
		*colon = '\0';
		if (parse_int(tok, &t) || parse_int(colon + 1, &p))
			return fail(err, errlen, line, "point \"%s:%s\": not a number", tok, colon + 1);
		c->temp[n] = t;
		c->pct[n] = p;
		n++;
	}
	if (n < 2)
		return fail(err, errlen, line, "at least 2 points are required");
	c->n = n;
	return 0;
}

static int check_curve(const struct vx_curve *c, const char *name, char *err, size_t errlen)
{
	int i;

	if (c->n < 2 || c->n > VX_MAX_POINTS)
		return fail(err, errlen, 0, "[%s]: %d points, need 2..%d", name, c->n, VX_MAX_POINTS);
	for (i = 0; i < c->n; i++) {
		if (c->temp[i] < 30 || c->temp[i] > 100)
			return fail(err, errlen, 0, "[%s]: temperature %d °C outside 30..100", name, c->temp[i]);
		if (c->pct[i] != 0 && (c->pct[i] < 10 || c->pct[i] > 100))
			return fail(err, errlen, 0, "[%s]: speed %d %% must be 0 or 10..100 (below 10 %% was never measured)",
				    name, c->pct[i]);
		if (i > 0 && c->temp[i] <= c->temp[i - 1])
			return fail(err, errlen, 0, "[%s]: temperatures must be strictly increasing (%d after %d)",
				    name, c->temp[i], c->temp[i - 1]);
		if (i > 0 && c->pct[i] < c->pct[i - 1])
			return fail(err, errlen, 0, "[%s]: speed must not decrease as temperature rises (%d %% after %d %%)",
				    name, c->pct[i], c->pct[i - 1]);
	}
	if (c->pct[c->n - 1] != 100 || c->temp[c->n - 1] > 95)
		return fail(err, errlen, 0, "[%s]: the last point must be 100 %% at no more than 95 °C", name);
	if (c->off_below != 0 && (c->off_below < 30 || c->off_below > c->temp[0]))
		return fail(err, errlen, 0, "[%s]: off_below_c = %d must be 0 or 30..%d (not above the first point)",
			    name, c->off_below, c->temp[0]);
	if (c->hysteresis < 0 || c->hysteresis > 10)
		return fail(err, errlen, 0, "[%s]: hysteresis_c = %d must be 0..10", name, c->hysteresis);
	if (c->min_run_s < 0 || c->min_run_s > 300)
		return fail(err, errlen, 0, "[%s]: min_run_s = %d must be 0..300", name, c->min_run_s);
	if (c->min_pct < 10 || c->min_pct > 20)
		return fail(err, errlen, 0, "[%s]: min_pct = %d must be 10..20", name, c->min_pct);
	return 0;
}

int vx_config_validate(const struct vx_config *c, char *err, size_t errlen)
{
	static const char *const names[VX_CURVES] = { "quiet", "balance", "games" };
	int i;

	if (c->interval_ac_ms < 1000 || c->interval_ac_ms > 5000)
		return fail(err, errlen, 0, "[general]: interval_ac_ms = %d must be 1000..5000", c->interval_ac_ms);
	if (c->interval_bat_ms < 2000 || c->interval_bat_ms > 5000)
		return fail(err, errlen, 0, "[general]: interval_battery_ms = %d must be 2000..5000", c->interval_bat_ms);
	if (c->emerg_cpu < 80 || c->emerg_cpu > 95)
		return fail(err, errlen, 0, "[general]: emergency_cpu_c = %d must be 80..95", c->emerg_cpu);
	if (c->emerg_gpu < 75 || c->emerg_gpu > 90)
		return fail(err, errlen, 0, "[general]: emergency_gpu_c = %d must be 75..90", c->emerg_gpu);
	if (c->down_pct < 1 || c->down_pct > 20)
		return fail(err, errlen, 0, "[general]: down_step_pct = %d must be 1..20", c->down_pct);
	if (c->follow_power_profile != 0 && c->follow_power_profile != 1)
		return fail(err, errlen, 0, "[general]: follow_power_profile must be 0 or 1");
	if (check_curve(&c->nvme, "nvme", err, errlen))
		return VX_CONF_ERROR;
	if (c->nvme.pct[0] < 20 || c->nvme.temp[c->nvme.n - 1] > 75)
		return fail(err, errlen, 0, "[nvme]: require at least 20 %% and full cooling by 75 °C");
	if (c->fail_limit != 3)
		return fail(err, errlen, 0, "fail_limit must be 3");
	if (c->mode_ac < VX_QUIET || c->mode_ac > VX_MAX)
		return fail(err, errlen, 0, "[general]: mode_ac must be quiet, balance, games or max");
	if (c->mode_bat < VX_QUIET || c->mode_bat > VX_MAX)
		return fail(err, errlen, 0, "[general]: mode_battery must be quiet, balance, games or max");
	for (i = 0; i < VX_CURVES; i++)
		if (check_curve(&c->curve[i], names[i], err, errlen))
			return VX_CONF_ERROR;
	return 0;
}

enum sect { S_NONE = -1, S_GENERAL = 0, S_QUIET, S_BALANCE, S_GAMES, S_NVME, S_COUNT };

static const char *const sect_names[S_COUNT] = { "general", "quiet", "balance", "games", "nvme" };
static const char *const general_keys[] = { "interval_ac_ms", "interval_battery_ms", "emergency_cpu_c",
					    "emergency_gpu_c", "down_step_pct", "follow_power_profile", "mode_ac", "mode_battery" };
static const char *const curve_keys[] = { "points", "off_below_c", "hysteresis_c", "min_run_s", "min_pct" };

static int key_index(const char *const *keys, int n, const char *k)
{
	int i;

	for (i = 0; i < n; i++)
		if (!strcmp(keys[i], k))
			return i;
	return -1;
}

/* Line-by-line parser (modifies the buffer). Comments: lines starting with \"#\" or \";\", and anything after \"#\". */
static int parse_into(char *text, struct vx_config *c, char *err, size_t errlen)
{
	unsigned int seen_sect = 0, seen_key[S_COUNT] = { 0 };
	enum sect sect = S_NONE;
	char *line, *next, *eq, *key, *val, *hash;
	int lineno = 0, ki, v, s;

	for (line = text; line; line = next) {
		next = strchr(line, '\n');
		if (next)
			*next++ = '\0';
		lineno++;
		if (strlen(line) > LINE_MAX_LEN)
			return fail(err, errlen, lineno, "line too long");
		hash = strchr(line, '#');
		if (hash)
			*hash = '\0';
		line = trim(line);
		if (!*line || *line == ';')
			continue;
		if (*line == '[') {
			char *end = strchr(line, ']');

			if (!end || end[1])
				return fail(err, errlen, lineno, "malformed section header");
			*end = '\0';
			for (s = 0; s < S_COUNT; s++)
				if (!strcmp(trim(line + 1), sect_names[s]))
					break;
			if (s == S_COUNT)
				return fail(err, errlen, lineno, "unknown section [%s]", trim(line + 1));
			if (seen_sect & (1u << s))
				return fail(err, errlen, lineno, "section [%s] is repeated", sect_names[s]);
			seen_sect |= 1u << s;
			if (s == S_NVME)
				c->nvme_enabled = 1;
			sect = s;
			continue;
		}
		eq = strchr(line, '=');
		if (!eq)
			return fail(err, errlen, lineno, "expected a line of the form key = value");
		*eq = '\0';
		key = trim(line);
		val = trim(eq + 1);
		if (sect == S_NONE)
			return fail(err, errlen, lineno, "key \"%s\" outside any section", key);
		ki = sect == S_GENERAL ? key_index(general_keys, 8, key) : key_index(curve_keys, 5, key);
		if (ki < 0 || (sect == S_NVME && ki != 0 && ki != 2))
			return fail(err, errlen, lineno, "unknown key \"%s\" in [%s]", key, sect_names[sect]);
		if (seen_key[sect] & (1u << ki))
			return fail(err, errlen, lineno, "key \"%s\" in [%s] is repeated", key, sect_names[sect]);
		seen_key[sect] |= 1u << ki;

		if (sect != S_GENERAL && ki == 0) {
			if (parse_points(val, sect == S_NVME ? &c->nvme : &c->curve[sect - 1], err, errlen, lineno))
				return VX_CONF_ERROR;
			continue;
		}
		if (sect == S_GENERAL && ki >= 6) {
			int m = vx_mode_from_id(val);

			if (m < VX_QUIET || m > VX_MAX)
				return fail(err, errlen, lineno, "%s = \"%s\": must be quiet, balance, games or max", key, val);
			*(ki == 6 ? &c->mode_ac : &c->mode_bat) = m;
			continue;
		}
		if (parse_int(val, &v))
			return fail(err, errlen, lineno, "\"%s\": \"%s\" is not an integer", key, val);
		if (sect == S_GENERAL) {
			int *dst[] = { &c->interval_ac_ms, &c->interval_bat_ms, &c->emerg_cpu, &c->emerg_gpu,
				       &c->down_pct, &c->follow_power_profile };

			*dst[ki] = v;
		} else {
			struct vx_curve *cv = sect == S_NVME ? &c->nvme : &c->curve[sect - 1];
			int *dst[] = { NULL, &cv->off_below, &cv->hysteresis, &cv->min_run_s, &cv->min_pct };

			*dst[ki] = v;
		}
	}
	return 0;
}

int vx_config_parse(enum vx_board board, const char *text, struct vx_config *out, char *err, size_t errlen)
{
	struct vx_config c;
	char *buf;
	int ret;

	vx_config_defaults(board, &c);
	buf = strdup(text);
	if (!buf) {
		vx_config_defaults(board, out);
		return fail(err, errlen, 0, "out of memory");
	}
	ret = parse_into(buf, &c, err, errlen);
	free(buf);
	if (!ret)
		ret = vx_config_validate(&c, err, errlen);
	if (ret) {
		vx_config_defaults(board, out);
		return VX_CONF_ERROR;
	}
	*out = c;
	return VX_CONF_OK;
}

int vx_config_load(enum vx_board board, const char *path, struct vx_config *out, char *err, size_t errlen)
{
	char *buf;
	ssize_t n;
	size_t len = 0;
	int fd, ret;

	vx_config_defaults(board, out);
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		if (errno == ENOENT)
			return VX_CONF_MISSING;
		return fail(err, errlen, 0, "cannot open: %s", strerror(errno));
	}
	buf = malloc(CONF_MAX_SIZE + 1);
	if (!buf) {
		close(fd);
		return fail(err, errlen, 0, "out of memory");
	}
	while ((n = read(fd, buf + len, CONF_MAX_SIZE + 1 - len)) > 0) {
		len += (size_t)n;
		if (len > CONF_MAX_SIZE)
			break;
	}
	close(fd);
	if (n < 0 || len > CONF_MAX_SIZE || memchr(buf, '\0', len)) {
		free(buf);
		return fail(err, errlen, 0, n < 0 ? "read error" : "file larger than 64 KiB or binary");
	}
	buf[len] = '\0';
	ret = vx_config_parse(board, buf, out, err, errlen);
	free(buf);
	return ret;
}
