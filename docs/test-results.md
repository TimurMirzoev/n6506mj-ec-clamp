# Test results (one laptop: N6506MJ, BIOS 313, EC 18.239, HT disabled; Linux, power-saver profile, battery)

| State | All-core load | Package power | MSR 0x64F | EC 0x0420–0x0423 |
|---|---|---|---|---|
| Clamped (cold start on battery) | 415–445 MHz | 8.2–8.5 W | PL active | `00 00 00 01` |
| Clamped, performance profile | 400 MHz | 7.7–10.5 W | PL active | `00 00 00 01` |
| Clamped, on AC | 3.3 GHz | ~93 W | max turbo only | — |
| Normal (after BIOS entry / reboot=pci / fix) | ~2.1 GHz → ~2.4 GHz | ~30 W → ~38–42 W | not active | `03 0e 0a 08` |

Visible limits in the clamped state: MSR 0x610 PL1 65 W / PL2 115 W (not locked); MMIO RAPL PL1 45 W / PL2 115 W;
PL4 217 W; PSys off. Clamped EC dump: last sent PL1 = 30 units = 3.75 W (target 30 W), PL2 target 38 W → 4.75 W.

| Test | What | Result |
|---|---|---|
| Linux `reboot=acpi` | warm reboot | still clamped |
| EC reset (power button 40 s) | | still clamped |
| `reboot=pci` | full reset via S5 | normal |
| U | 0x0423 01→00, then charger | EC re-read units ~2 s after plug-in; normal on battery |
| K | 0x0423 01→00 + 0x91A2 bit 7, battery only | 0x0423 = 08 after ~1 s, completion code 0x40, limit 75 W re-sent, dGPU stayed in D3cold, normal |
| auto_unclamp (in the author's `vortex_ec`), real cold start | at module load | signature at 6.31 s, OK at 6.53 s (0.22 s), 0x0428 = 01, normal |

Off time before affected cold starts: ~15 and ~20 minutes. Not every cold start is affected.
With HT enabled: never seen in about a year of daily use (Windows 11 and Linux).
Windows 11 with HT disabled: same heavy lag observed, not measured.

`n6506_unclamp` itself: tested in the normal state only (read-only, port-conflict refusal, `auto_unclamp=1` → `not-needed`).
