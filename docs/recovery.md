# If a fan seems stuck

**Stop heavy work immediately if the laptop overheats or a fan fails to spin.** Save your work and shut down if temperatures keep rising, the laptop shuts itself off, or a fan remains stalled. Do not run a stress test to reproduce a shutdown.

## Check control and measured speed

Run `vortex status`. A percentage is the service’s request. Two independent tachometer readings show whether the fans actually turn. A GPU-side fan can turn with the NVIDIA chip asleep.

On a cool, responsive machine, `vortex mode boost` requests full cooling for up to two minutes. Check both RPMs. Use `vortex mode auto` to end the override early. If a speed stays at zero or a sensor or controller fault persists, stop using the machine under load.

## Return to firmware control

```sh
sudo systemctl stop vortexd
sudo cat /sys/devices/platform/vortex_ec/ec_manual
```

Both flags should be zero. `cpu=0 gpu=0` confirms firmware control. The firmware’s own curve can react late to SSD heat. Check the actual temperatures before resuming work.

If a flag stays set or cannot be read, avoid further manual writes. Check `journalctl -kb -g vortex_ec` for release errors. If temperatures permit and no other fan controller is running, unloading with `sudo modprobe -r vortex_ec` makes a further release attempt. A failed handoff can leave the EC in manual mode. A successful unload alone cannot confirm the EC accepted the change.

If fan writes time out, check `journalctl -b -u vortexd` and `journalctl -kb -g vortex_ec`. A running daemon alone cannot confirm control. On earlier versions, a nonzero return value on a “fans handed back” line means the request failed. The driver initializes its log field to 238 before reading the EC. With a negative return code that value means unknown.

## Controller unavailable at boot

Check `journalctl -kb -g vortex_ec`. A HealthyTable timeout (error `-110`) can leave RPM readings working while speed control is unavailable. On version `0.3.1.mv1`, this can remove the PWM files for the entire boot. Restarting the daemon cannot create those files.

With `0.3.1.mv2`, a supported controller that times out keeps its control files. Reads and manual requests return an error until the driver checks the table and both flags and confirms firmware control. The daemon's next request for firmware mode after the two-second backoff retries that check. Without the daemon there is no new polling loop. A busy port, an unexpected fan count or an incompatible protocol does not permit manual control. Resume also requires a fresh check.

A `controller verified` message establishes a successful handoff at that instant. Check `vortex status` for current control and both RPMs before resuming work.

## Automatic protections

At startup, after resume and after an uncertain handoff, the daemon requests firmware mode and checks both `ec_manual` flags before applying a manual demand. On a partial write it immediately requests firmware mode for both fans. It keeps sensor reporting available between attempts and waits at least two seconds after a failure. If handoff is still unconfirmed, the next attempt only requests firmware control. On the next request for manual control, the daemon checks both flags again before applying the current cooling demand. A brief return to firmware control during a power interruption can be followed by another timeout. If the driver drops either manual enable during normal operation, the daemon requests firmware control for both fans and follows the same recovery path. Repeated controller errors no longer trigger a daemon exit every five attempts.

This behavior requires the Vortex driver with the `ec_manual` attribute. It cannot repair an unresponsive controller.

The module requests firmware control and checks both flags on heartbeat loss, CPU thermal trip or read error, detected EC write or verification failure, sleep, unload or orderly shutdown. A failed release is retried. If the controller is unresponsive, recovery is not guaranteed. The next load checks for a previously latched manual flag. A forced shutdown may leave the EC powered from the battery.

For a driver that failed to load after an upgrade, check `dkms status -m vortex_ec`, `modinfo vortex_ec`, `journalctl -b -u dkms -u vortexd` and the exact board, BIOS and EC revisions. Use a previously verified kernel if necessary. Do not override firmware compatibility checks.

## EC reset and service

Follow [ASUS’s current EC reset instructions](https://www.asus.com/support/faq/1050239/) for your exact model. ASUS specifies shutting down, disconnecting peripherals and connecting the power adapter for the reset. Button timing depends on the design. If overheating persists, keep the system off and arrange hardware service.

After resolving a fault, restart Vortex only when the driver is loaded and the fans can move freely. Use `sudo systemctl start vortexd` and recheck `vortex status`.
