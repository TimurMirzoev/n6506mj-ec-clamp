#!/bin/bash
# Read-only check for the N6506MJ EC battery clamp. Run as root on battery, charger unplugged.
# Needs: turbostat (linux-tools), rdmsr (msr-tools). The EC signature needs n6506_unclamp loaded (default = read-only).
[ "$EUID" -eq 0 ] || { echo "run as root: sudo $0"; exit 2; }
echo "model: $(cat /sys/class/dmi/id/board_name)  BIOS: $(cat /sys/class/dmi/id/bios_version)  EC: $(cat /sys/class/dmi/id/ec_firmware_release 2>/dev/null)"
echo "power: AC online=$(cat /sys/class/power_supply/A*/online 2>/dev/null | head -1)  (the clamp is hidden on AC)"
D=/sys/devices/platform/n6506_unclamp
if [ -d $D ]; then
    echo "EC signature 0x0420-0x0423: $(cat $D/signature)   (clamped = 00 00 00 01, normal = 03 0e 0a 08)"
    echo "EC PECI timeout counter 0x0428: $(cat $D/timeouts)   unclamp_status: $(cat $D/unclamp_status)"
else
    echo "EC signature: n6506_unclamp not loaded (sudo modprobe n6506_unclamp  - read-only by default)"
fi
modprobe msr 2>/dev/null
echo "6 s all-core load ..."
pids=(); for i in $(seq "$(nproc)"); do timeout 6 sh -c 'while :; do :; done' & pids+=($!); done
sleep 1
turbostat --quiet --Summary --show Bzy_MHz,PkgWatt --interval 4 --num_iterations 1 2>/dev/null | tail -1 | awk '{printf "under load: %s MHz, package %s W\n", $1, $2}'
v=$(rdmsr -p 0 0x64f 2>/dev/null)
wait "${pids[@]}" 2>/dev/null
if [ -n "$v" ]; then
    pl=$(( ((16#$v >> 10) & 1) | ((16#$v >> 11) & 1) ))
    echo "MSR 0x64F = 0x$v  -> PL1/PL2 limit active: $pl"
fi
echo "clamp pattern: ~400 MHz at ~8 W with PL active, signature 00 00 00 01"
