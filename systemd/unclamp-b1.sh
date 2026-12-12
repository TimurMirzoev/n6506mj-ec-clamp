#!/bin/bash
# Stage 2 of the battery-clamp fix (n6506-unclamp-b1.service). Reads the result of n6506_unclamp auto_unclamp and,
# only on "failed", reboots with a full platform reset (0xCF9 = 0x0E, reboot=pci) - at most once per 30 minutes.
# Writes nothing to the EC. All messages go to the journal (tag n6506-unclamp).
ST=/sys/devices/platform/n6506_unclamp/unclamp_status
STAMP=/var/lib/n6506-unclamp/b1.stamp
log() { echo "$*" | systemd-cat -t n6506-unclamp -p "${2:-info}"; echo "$*"; }

s=$(cat $ST 2>/dev/null)
for i in $(seq 1 30); do [ "$s" = pending ] || break; sleep 0.5; s=$(cat $ST 2>/dev/null); done
case "$s" in
    ok)          log "clamp lifted by n6506_unclamp auto_unclamp"; rm -f $STAMP; exit 0 ;;
    not-needed)  log "no clamp at boot"; rm -f $STAMP; exit 0 ;;
    disabled)    exit 0 ;;
    pending)     log "unclamp_status still pending after 15 s - no action" warning; exit 0 ;;
    failed)      ;;
    *)           log "unexpected unclamp_status '$s' - no action" warning; exit 0 ;;
esac
if [ -f $STAMP ] && [ $(( $(date +%s) - $(stat -c %Y $STAMP) )) -lt 1800 ]; then
    log "auto_unclamp failed, B1 already tried at $(date -r $STAMP '+%F %T') (< 30 min) - NOT rebooting again (loop guard); clamp may persist" warning
    exit 0
fi
date '+%F %T' > $STAMP
log "auto_unclamp failed - B1: full platform reset (reboot=pci) now" warning
echo cold > /sys/kernel/reboot/mode
echo pci > /sys/kernel/reboot/type
systemctl --no-block reboot
