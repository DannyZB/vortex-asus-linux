/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef VORTEX_CONTROL_H
#define VORTEX_CONTROL_H

#ifdef __KERNEL__
#include <linux/errno.h>
#include <linux/types.h>
#else
#include <errno.h>
#include <stdbool.h>
#endif

#define VORTEX_FANS 2

/* The driver holds ctl across the entire exchange. No enabled fan or
 * cached PWM is evidence that the controller still accepts commands. */
struct vortex;
static int vortex_fan_count(struct vortex *v, unsigned char *count);
static int ht_get_manual(struct vortex *v, int ch, unsigned char *mode);
static int vortex_handoff(struct vortex *v, bool manual);
static void vortex_checked(struct vortex *v, int previous, int result);

struct vortex_control {
	int error;
	bool blocked;
};

static inline bool vortex_pending(int error)
{
	return error == -EAGAIN || error == -ETIMEDOUT || error == -EIO;
}

static inline int vortex_identify(struct vortex *v)
{
	unsigned char count, mode;
	int ch, ret;
	bool manual = false;

	ret = vortex_fan_count(v, &count);
	if (ret)
		return ret;
	if (count != VORTEX_FANS)
		return -EPROTO;
	for (ch = 0; ch < VORTEX_FANS; ch++) {
		ret = ht_get_manual(v, ch, &mode);
		if (ret)
			return ret;
		manual |= mode != 0;
	}
	return vortex_handoff(v, manual);
}

/* A failed release may still leave a manual override on either fan. Even
 * for a final release, never write through an incompatible controller. */
static inline int vortex_recheck(struct vortex_control *ctl, struct vortex *v)
{
	int previous = ctl->error;

	if (vortex_pending(previous)) {
		ctl->error = vortex_identify(v);
		vortex_checked(v, previous, ctl->error);
	}
	return ctl->error;
}

/* Only a request for firmware control can retry through hwmon. */
static inline int vortex_access(struct vortex_control *ctl, struct vortex *v,
				bool request_auto, bool due)
{
	if (ctl->blocked)
		return -EBUSY;
	return request_auto && due ? vortex_recheck(ctl, v) : ctl->error;
}

static inline void vortex_resume_control(struct vortex_control *ctl)
{
	if (!ctl->error || vortex_pending(ctl->error))
		ctl->error = -EAGAIN;
	ctl->blocked = false;
}

#endif
