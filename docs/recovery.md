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

## Automatic protections

The module requests firmware control and checks both flags on heartbeat loss, CPU thermal trip or read error, detected EC write or verification failure, sleep, unload or orderly shutdown. A failed release is retried. If the controller is unresponsive, recovery is not guaranteed. The next load checks for a previously latched manual flag. A forced shutdown may leave the EC powered from the battery.

For a driver that failed to load after an upgrade, check `dkms status -m vortex_ec`, `modinfo vortex_ec`, `journalctl -b -u dkms -u vortexd` and the exact board, BIOS and EC revisions. Use a previously verified kernel if necessary. Do not override firmware compatibility checks.

## EC reset and service

Follow [ASUS’s current EC reset instructions](https://www.asus.com/support/faq/1050239/) for your exact model. ASUS specifies shutting down, disconnecting peripherals and connecting the power adapter for the reset. Button timing depends on the design. If overheating persists, keep the system off and arrange hardware service.

After resolving a fault, restart Vortex only when the driver is loaded and the fans can move freely. Use `sudo systemctl start vortexd` and recheck `vortex status`.
