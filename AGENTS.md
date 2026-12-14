# UARTSwitchCon project instructions

Read [PiShock firmware maintenance](ESP32/MAINTAINING.md) before changing
firmware or preparing a release. Use the documented hardware checklist
for the affected paths. Record CI results and hardware results separately.
The Steam Controller-to-Switch bridge must pass the simultaneous-link
and input-delivery checks before shipping Bluetooth or networking changes.
Keep SDK comparisons and native Tailscale experiments on separate branches.
Update the source map, recovery reference or test record when the change
affects one of them.
