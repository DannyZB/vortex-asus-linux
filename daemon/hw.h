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

struct hw {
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
bool hw_on_ac(struct hw *h);		/* true on read error (AC: GPU is used, faster tick) */
bool hw_gpu_active(struct hw *h);	/* reads runtime_status only — does not wake the RTX */
bool hw_read_rpm(struct hw *h, int ch, int *rpm);	/* ch: 1 = CPU, 2 = GPU */

/* Manual mode with PWM for both fans (the pwm write itself is the heartbeat). 0 on success, else -errno. */
int hw_set_pwm(struct hw *h, int pwm);
/* Hand both fans back to the EC (pwmN_enable = 2). */
int hw_release(struct hw *h);

#endif
