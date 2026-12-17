/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Hardware via sysfs (files only, no ioctl): the \"vortex\" hwmon (vortex_ec module), sensors, power supply, RTX.
 * The service writes only to pwmN / pwmN_enable / keepalive of the vortex_ec module.
 */
#ifndef VORTEX_HW_H
#define VORTEX_HW_H

#include <stdbool.h>
#include "logic.h"

#define HW_PATH_MAX 256

enum hw_control { HW_UNVERIFIED, HW_FIRMWARE, HW_MANUAL };

struct hw {
	enum hw_control control;
	enum vx_board board;
	char hwmon[HW_PATH_MAX];	/* vortex hwmon directory */
	char cpu_temp[HW_PATH_MAX];	/* thermal_zone x86_pkg_temp/temp */
	char gpu_temp[HW_PATH_MAX];	/* thermal_zone SE10 (TGPU, EC TH0R)/temp — does not wake the RTX */
	char ac[HW_PATH_MAX];		/* power_supply Mains/online */
	char rtx[HW_PATH_MAX];		/* PCI NVIDIA VGA power/runtime_status */
	unsigned int nvme_expected;	/* never silently lose a previously monitored drive */
	bool dry_run;			/* write nothing (tests) */
};

/* Find the paths. 0 = everything required was found (vortex hwmon and CPU sensor are mandatory). */
int hw_discover(struct hw *h);

bool hw_read_cpu(struct hw *h, int *mc);
bool hw_read_gpu(struct hw *h, int *mc);
enum vx_nvme_status hw_read_nvme(struct hw *h, int *mc);
/* Return false on a missing or invalid Mains/online value and leave *on_ac unchanged. */
bool hw_read_ac(struct hw *h, bool *on_ac);
bool hw_gpu_active(struct hw *h);	/* reads runtime_status only — does not wake the RTX */
bool hw_read_rpm(struct hw *h, int ch, int *rpm);	/* ch: 1 = CPU, 2 = GPU */

/* Apply the current thermal demand (0..100 or VX_OUT_AUTO). Never enter
 * manual mode with an unverified handoff. Errors leave control explicit. */
int hw_apply(struct hw *h, int pct);
/* Request firmware control of both fans and verify both controller flags. */
int hw_release(struct hw *h);

#endif
