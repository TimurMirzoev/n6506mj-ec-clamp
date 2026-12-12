# EC firmware behaviour (N6506MJ, BIOS 313, EC 18.239)

Description of behaviour only; no firmware code is reproduced here. Addresses are EC RAM (XRAM) addresses of this
firmware build.

## PECI power-unit read
- At EC start the EC sends PECI `RdPkgConfig` index 0x1E (RAPL units) over eSPI OOB.
- Reply copied to 0x0400 (completion code at 0x0405, normally 0x40), units to 0x0420–0x0422 (`03 0e 0a`).
- Multiplier W → limit units at 0x0423 (also 0x0424/0x0425): `1 << power_unit` = 8 for this CPU.
- On an OOB timeout: 0x0428 += 1, nothing copied, multiplier forced to 1.
- The completion code is not checked: an error reply would give `1 << (reply & 0x0F)`.

## Power-limit sends
- PL1 / PL2 / a third limit (index 0x3C) are sent with PECI `WrPkgConfig`; the data of the last send is at 0x0410–0x0413
  (bit 15 = enable; units 1/8 W).
- The PL1/PL2 setters re-read the units only if 0x0423 == 0.
- The power-limit manager runs every ~2 s. It sends limits when bit 7 of 0x91A2 is set and clears the bit after a
  successful PL1 send.
- Bit 7 is set on every pass when not discharging, and on events when discharging (battery band change,
  discharge-current thresholds, battery temperature).

## Target tables (watts, before the multiplier)
Row = battery band (0: >50 % or AC, 1: 25–50 %, 2: <25 %); column = discharge-current state (1..6; 0 only at start).

| Limit | Row 0 | Row 1 | Row 2 |
|---|---|---|---|
| PL1 | 30 28 28 25 25 25 | 28 28 28 25 25 25 | 25 (all) |
| PL2 | 38 35 35 31 31 31 | 35 35 35 31 31 31 | 31 (all) |
| index 0x3C | 75 70 70 63 63 63 | 70 70 70 63 63 63 | 63 (all) |

- +28 W to PL1 and PL2 in rows 0 and 1 under a firmware condition (seen in the normal state: 58 / 66 W).
- With the dGPU powered, PL1 is capped at 31 W.
- Resulting range: PL1 25–58 W, PL2 31–66 W, index 0x3C 63–75 W. With multiplier 1: one eighth of that.

## S5
- A full platform reset through S5 (BIOS setup entry, Linux `reboot=pci`, reset register 0x0E) re-initialises this
  state; `reboot=acpi` (0x06) does not.

## Not a reliable indicator
- EC ACPI bytes 0x10/0x11 (first suspected): same values seen in the normal state.
