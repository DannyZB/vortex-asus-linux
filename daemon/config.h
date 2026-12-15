/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * vortexd config (/etc/vortex/vortexd.conf, INI format). Any error and the whole config is rejected:
 * the built-in curves (vx_config_defaults) are used and the reason is logged.
 */
#ifndef VORTEX_CONFIG_H
#define VORTEX_CONFIG_H

#include <stddef.h>
#include "logic.h"

enum { VX_CONF_OK = 0, VX_CONF_MISSING = 1, VX_CONF_ERROR = -1 };

/* Parse text. On error *out = built-in values, err = the reason (with line number). */
int vx_config_parse(enum vx_board board, const char *text, struct vx_config *out, char *err, size_t errlen);

/* Read a file. No file → VX_CONF_MISSING and built-in values. */
int vx_config_load(enum vx_board board, const char *path, struct vx_config *out, char *err, size_t errlen);

/* Validate a complete configuration (including the built-in one). 0 = valid. */
int vx_config_validate(const struct vx_config *c, char *err, size_t errlen);

#endif
