# ASUS Vivobook Pro 15 OLED (N6506MJ): ~400 MHz / ~8 W "battery clamp" after a cold start — EC firmware bug and a workaround

> **Status:** root cause identified in the embedded-controller (EC) firmware; a small Linux kernel module lifts the
> clamp at boot. Tested on **one** machine. This writes to EC RAM — read the [warnings](#warnings) first.
>
> **Testing status of this module:** the `auto_unclamp` logic in `n6506_unclamp` is the same logic (ported code) that
> lifted a real clamp at boot on the test laptop inside the author's private driver (`vortex_ec`; the same two writes
> were also tested by hand, see the results table). `n6506_unclamp`
> itself has so far been tested only in the **normal (not clamped) state**: read-only mode, the port-conflict refusal,
> and `auto_unclamp=1` reporting `not-needed`. It has **not yet** run on a real clamped start.

## TL;DR

On an ASUS Vivobook Pro 15 OLED **N6506MJ** (Core Ultra 7 155H, RTX 3050) with **Hyper-Threading disabled in BIOS**,
a **cold start on battery** (after the laptop has been off for about 15 minutes or more; confirmed after ~15 and
~20 minutes) leaves the CPU stuck at **~400 MHz and ~8 W package power** under any load (measured in Linux; on Windows 11 the
same heavy lag is observed, not measured). It does **not happen on every cold start**; it is more likely after a
longer power-off. Nothing visible in the OS limits it: the usual power-limit MSRs and MMIO show high limits, PROCHOT
and thermal throttling are not active. In Linux the state survives a normal reboot (`reboot=acpi`); it goes away after
**entering BIOS setup** (or another full platform reset).

Cause: at EC start-up, the EC reads the CPU's RAPL power units over PECI. When that read times out, the EC falls back
to a power-unit multiplier of **1 instead of 8**, so every power limit it sends to the CPU afterwards is **8× too low**
(measured in the clamped state: the PL1 target of 30 W was sent as 3.75 W, PL2 38 W as 4.75 W). The firmware only retries the read when the multiplier is 0, so the bad value is
never corrected until the EC goes through S5.

## Affected configuration (as tested)

| Item | Value |
|---|---|
| Model | ASUS Vivobook Pro 15 OLED N6506MJ |
| CPU / GPU | Intel Core Ultra 7 155H, NVIDIA RTX 3050 Laptop (hybrid graphics) |
| BIOS | N6506MJ.313 (10/13/2025) |
| EC firmware | revision 18.239 (SMBIOS type 0); EC image in the BIOS 313 package is tagged `N6506M.310` |
| BIOS setting | Hyper-Threading **disabled** |
| OS | Windows 11 (symptoms) and Linux (CachyOS, kernels 7.3 and 6.18 LTS; measurements and fix) |

- **HT enabled:** about a year of daily use on Windows 11 and Linux with HT enabled — the clamp was never seen.
- **Windows 11 with HT disabled:** same symptoms observed (heavy lag after a cold start on battery), not measured.
- **Off time:** the clamp appeared after ~15 and ~20 minutes powered off. Not every cold start is affected; a
  longer power-off makes it more likely.
- Other models, other BIOS/EC versions: unknown. The EC addresses below are specific to this firmware.

## Symptoms

- Cold start on battery → under an all-core load 415–445 MHz at 8.2–8.5 W package (power-saver profile) or 400 MHz
  at 7.7–10.5 W (performance profile), fans silent. Not on every cold start.
- `MSR 0x64F` (core perf limit reasons) shows the PL1/PL2 bits active, with no thermal/PROCHOT reason.
- The visible limits are high (read in the clamped state): `MSR 0x610` PL1 65 W / PL2 115 W, not locked; MMIO RAPL
  PL1 45 W / PL2 115 W; PL4 217 W; PSys off. The low limit is not visible there.
- On AC power the slowdown is not visible; per the firmware logic the cause (multiplier 1) is not corrected by the
  charger alone.
- Normal state for comparison (same machine, battery, power-saver profile, all-core load): ~2.1 GHz at ~30 W for
  the first seconds, then ~2.4 GHz at ~38–42 W package (battery discharge ~45–52 W).

## Windows users

The fix in this repository is a **Linux** kernel module. On Windows there is no fix yet, only a way to recognise
the problem and a workaround.

**How to recognise it**
- After switching the laptop on from battery (it was off for 15+ minutes), everything is very laggy, even simple
  apps and the desktop. Not after every cold start; more likely after a longer power-off.
- Expected in HWiNFO or ThrottleStop under load (by analogy with the Linux measurements; not measured on Windows):
  CPU clock ~400–500 MHz, package power ~8 W, power-limit flags (PL1/PL2) set, temperatures low, no thermal throttling.
- Plugging in the charger hides it while connected. (Whether a normal Windows restart clears it was not checked.)

**Workaround**
- Restart into **BIOS setup** (*Settings → System → Recovery → Advanced startup → Restart now → Troubleshoot →
  Advanced options → UEFI Firmware Settings*, or hold F2 while pressing the power button), then exit setup without
  changes and boot Windows. This full reset clears the clamp until the next cold start on battery.
- Or enable Hyper-Threading in BIOS setup — with HT enabled the clamp has not been seen.

Please report it to ASUS support as well; only an EC firmware update can fix it properly.

## How to check your machine (read-only)

1. **Frequency under load** (on battery, charger unplugged): run an all-core load for a few seconds and look at the
   clock, e.g. `sudo turbostat --quiet --show Busy%,Bzy_MHz,PkgWatt --interval 2`. ~400 MHz at ~8 W = suspicious.
2. **Limit reason:** `sudo rdmsr 0x64f` (package `msr-tools`, module `msr`). Bits 10 (PL1) / 11 (PL2) set while
   package power is ~8 W points to this clamp.
3. **EC signature** (load the module from this repository with default parameters — it then only reads — and run
   `sudo tools/check.sh`, or `sudo cat /sys/devices/platform/n6506_unclamp/{signature,timeouts}`).
   EC RAM is read through the EC's index/data interface (AEI: command 0x80 on port 0x25D, address high/low, data on
   0x25C):

   | EC RAM | Clamped | Normal |
   |---|---|---|
   | `0x0420–0x0423` (RAPL units + multiplier) | `00 00 00 01` | `03 0e 0a 08` |
   | `0x0428` (PECI/eSPI-OOB timeout counter) | > 0 (e.g. 01–04) | 00 or small |

   `0x0423 = 01` with `0x0420–0x0422 = 00` is the signature. The EC ACPI bytes 0x10/0x11 are **not** a reliable
   indicator (we first suspected them; they show the same values in the normal state).

## Root cause (from analysis of the EC firmware behaviour)

1. At EC cold start the EC sends a PECI `RdPkgConfig` (index 0x1E, RAPL power units) to the CPU over eSPI OOB.
2. If that transaction times out, the counter at `0x0428` is incremented and a fallback sets the multiplier
   `0x0423` (and 0x0424/0x0425) to **1**. The correct value for this CPU is **8** (power unit = 1/8 W).
3. The power-limit setters re-read the units only when `0x0423 == 0`. With 1 there, they never re-read.
4. The EC's power-limit manager takes its targets from firmware tables (PL1 25–58 W, PL2 31–66 W depending on battery
   level and discharge state) and multiplies by `0x0423`. With 1 the CPU receives 3.1–8.25 W — below the
   package floor at minimum frequency, so the CPU sits at ~400 MHz.
5. On battery, limits are re-sent only on events (battery band change, discharge-current thresholds, battery
   temperature), and even then without a units re-read. Nothing in normal use fixes it.
6. A full platform reset through S5 (BIOS setup entry, `reboot=pci`) re-initialises this state and the read
   succeeds. A Linux `reboot=acpi` (reset register value 0x06) does not go through S5 and does not help.

Also observed: the firmware does not check the PECI completion code (normally 0x40) after a successful transaction,
so a reply with an error code would produce a wrong multiplier. The workaround below checks it.

Why HT-off and cold start matter is not proven. A plausible explanation is that the PECI read is attempted before
the CPU can answer over eSPI OOB, and the timing differs with HT disabled.

## What does not help / what helps

| Action | Result |
|---|---|
| Linux warm reboot (`reboot=acpi`, default on this machine) | no |
| Windows restart | not checked |
| EC reset (holding the power button ~40 s) | no |
| Plugging in the charger | hides the symptom only |
| Changing power profiles / EPP / thermald / DPTF | no (the limit is below all of them) |
| Entering BIOS setup, then booting | **yes** |
| Linux `reboot=pci` (full reset, goes through S5) | **yes** |
| This workaround (see below) | **yes**, without a reboot |

## Workaround

Two writes to EC RAM, both whitelisted in the module:

1. **reset:** `0x0423: 01 → 00` (only if the exact clamp signature `00 00 00 01` is present).
   With 0 the firmware's own code path re-reads the units on the next power-limit send.
2. **kick:** `0x91A2 |= 0x80`. Bit 7 is the firmware's own "re-send power limits" request flag, otherwise set by
   battery/charger events. The module writes exactly the byte it just read with bit 7 added; nothing else.

The EC then re-reads the units, sets `0x0423 = 08`, re-sends PL1/PL2 and clears the flag by itself.

Results on the test machine (tests U and K and the boot test ran with the same logic inside the author's private
driver `vortex_ec`; see the testing status at the top):

| Test | Conditions | Result |
|---|---|---|
| U | reset only, then charger plugged in | EC re-read units ~2 s after plugging in; clamp gone after unplugging (~2.4 GHz / ~40 W on battery) |
| K | reset + kick, battery only | units re-read in ~1 s, limits re-sent (75 W, PECI completion code 0x40), ~2.4 GHz / ~40 W on battery, dGPU stayed in D3cold |
| auto_unclamp at boot | real cold start on battery | signature found at 6.3 s after kernel start, clamp lifted 0.22 s later; 0x0428 = 01 |

### Safety checks in the module

- Only two addresses and values can ever be written: `0x0423` ∈ {00, 01} and `0x91A2` = (value read under the same
  lock) | 0x80. Anything else returns `-EINVAL`.
- Acts only on the exact signature `00 00 00 01`; otherwise it reports `not-needed` and writes nothing.
- One attempt per module load. EC access is serialised with a mutex.
- After the kick it waits ≤ 10 s for `0x0423 = 08`, then for the limit re-send, and verifies: units `03 0e 0a 08`,
  PECI completion code `0x40`, the sent limit within the firmware's own table range ±10 %
  (PL1/PL2 22.5–72.6 W, other limit 56.7–82.5 W).
- On any deviation: rollback `0x0423 → 01` (if still 00) and status `failed`. The optional systemd unit then does a
  `reboot=pci` at most once per 30 minutes.
- Result in `/sys/devices/platform/n6506_unclamp/unclamp_status` (`disabled | pending | not-needed | ok | failed`) and one
  kernel log line.

### Undo

- Disable or remove everything: see [Uninstall](#uninstall).
- The two writes are undone by the EC itself on the next full reset (BIOS entry / `reboot=pci` / power cycle).

## Install (Linux)

```sh
# build and install (DKMS)
sudo cp -r module /usr/src/n6506_unclamp-0.1.0
sudo dkms install n6506_unclamp/0.1.0
# read-only first: check the signature
sudo modprobe n6506_unclamp
sudo tools/check.sh
# enable the automatic fix at boot
sudo cp modprobe.d/n6506-unclamp.conf.example /etc/modprobe.d/n6506-unclamp.conf
echo n6506_unclamp | sudo tee /etc/modules-load.d/n6506-unclamp.conf
# optional stage 2: full reset (reboot=pci) if the fix fails, at most once per 30 min
sudo install -D -m 0755 systemd/unclamp-b1.sh /usr/local/lib/n6506-unclamp/unclamp-b1.sh
sudo install -m 0644 systemd/n6506-unclamp-b1.service /etc/systemd/system/
sudo systemctl enable n6506-unclamp-b1.service
```

The module is never auto-loaded by hardware match; only the `modules-load.d` entry loads it. After a cold start check
`cat /sys/devices/platform/n6506_unclamp/unclamp_status` and `journalctl -k -b | grep n6506_unclamp`.

More detail: [docs/analysis.md](docs/analysis.md), [docs/test-results.md](docs/test-results.md).

### Using Vortex fan control?

[Vortex](https://github.com/TimurMirzoev/vortex-asus-linux) (fan control for this laptop) uses the same EC ports
(0x25C-0x25D) and contains the same workaround, so do not install both:
- `n6506_unclamp` refuses to load while `vortex_ec` holds the ports.
- If `n6506_unclamp` was loaded first, `vortex_ec` still loads but only reads fan RPM: no fan control and no
  `auto_unclamp`.

What to choose:
- **Using Vortex:** do not install `n6506_unclamp`; enable `auto_unclamp=1` in `vortex_ec` instead.
- **Only want the clamp fix:** install this module, not Vortex.

### Uninstall

```sh
# optional stage 2 (if installed)
sudo systemctl disable n6506-unclamp-b1.service
sudo rm -f /etc/systemd/system/n6506-unclamp-b1.service /usr/local/lib/n6506-unclamp/unclamp-b1.sh
sudo rm -rf /var/lib/n6506-unclamp
sudo systemctl daemon-reload
# automatic fix at boot
sudo rm -f /etc/modprobe.d/n6506-unclamp.conf /etc/modules-load.d/n6506-unclamp.conf
# the module itself
sudo modprobe -r n6506_unclamp
sudo dkms remove n6506_unclamp/0.1.0 --all
sudo rm -rf /usr/src/n6506_unclamp-0.1.0
```

To only switch the automatic fix off, removing `/etc/modprobe.d/n6506-unclamp.conf` is enough (the module then
loads read-only).

## What ASUS should fix in the EC firmware

1. **Retry** the PECI RAPL-unit read after a timeout (with a delay), instead of committing a fallback.
2. **Do not commit a multiplier on failure.** Leave `0x0423 = 0` so the existing "re-read when 0" path retries on the
   next power-limit send.
3. **Check the PECI completion code** (0x40) before using the reply.
4. Optionally: sanity-check the resulting limits (a 30 W target arriving as 3.75 W is never intended).

## Warnings

- **This writes to the embedded controller.** A wrong write to EC RAM can make the machine misbehave until a full
  power cycle. The module refuses everything except the two writes described above.
- **Only for N6506MJ with BIOS 313 / EC 18.239.** The addresses are firmware-specific. On another model or firmware
  version the module must not be used. The module refuses to load unless DMI reports board N6506MJ, BIOS
  `N6506MJ.313` and EC firmware `18.239`.
- No warranty. Use at your own risk. Not affiliated with or endorsed by ASUS.
- Nothing here includes ASUS firmware, ACPI tables or decompiled code. Only behaviour and a few addresses are described.

## How this was found

The analysis (EC RAM comparison between clamped and normal states, disassembly of the EC firmware, test protocols)
was done with the help of an AI assistant (Claude, by Anthropic). All measurements and tests were run by the owner on
their own laptop, and every test write to the EC was approved by them individually. In daily use the author's driver with
`auto_unclamp=1` now writes to the EC automatically, but only when a cold start actually comes up clamped.

## License

GPL-2.0 (see `LICENSE`).
