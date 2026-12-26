[Türkçe](README.tr.md)

# KaraKutu

A black box recorder for Windows PCs that shut down or restart on their own. It takes a reading every second and writes each row to disk immediately. On the first boot after a sudden shutdown, it generates a report of the final minutes by itself.

*Kara kutu* is Turkish for "black box".

![KaraKutu dashboard with test data](docs/ekran.png)

*The values shown are test data. The interface and reports are in Turkish.*

## Why

When the power drops or the hardware resets, Windows often logs nothing more than an unexpected shutdown (Kernel-Power 41, BugcheckCode 0). The temperatures, power draw and load at that moment are lost. KaraKutu keeps them.

## Features

- Runs as a Windows service and starts recording before anyone logs in
- Calls `FlushFileBuffers` after every row, so a sudden shutdown costs at most the last 1-2 seconds
- Tells sleep, clean shutdowns and sudden shutdowns apart
- Live charts for the last 5 minutes, 30 minutes or 3 hours
- Installs no kernel driver and makes no network connections
- Written in C with the Win32 API, as a single `.exe`

## Where the readings come from

| Reading | Source | Extra software |
|---|---|---|
| GPU temperature, power, load, clock | NVIDIA NVML | None |
| CPU load and clock, RAM usage | Windows | None |
| CPU temperature and power | MSI Afterburner or HWiNFO64 | Required |
| 12V, 5V, 3.3V, CPU voltage | HWiNFO64 | Required |

On some ASUS motherboards, CPU temperature and voltages may also be readable through the BIOS WMI interface. This path is experimental: it did not work on a PRIME B650M-R and has not been tried on any other board.

## Installation

1. Build the program (see below), or download it from [Releases](../../releases) if one is available.
2. Run `KaraKutu.exe` and approve the administrator prompt.
3. For CPU temperature, turn on **Start with Windows** in MSI Afterburner, then enable **CPU temperature** and **CPU power** on the **Monitoring** tab.

The program is unsigned, so Windows SmartScreen may show a warning. To uninstall, go to Settings > Apps > KaraKutu.

| What | Where |
|---|---|
| Program | `C:\Program Files\KaraKutu` |
| Logs (kept for 7 days) and shutdown reports | `C:\ProgramData\KaraKutu` |
| Reports you create manually | `Documents\KaraKutu` |

## Building

Requires MinGW-w64.

- Windows: `derle.bat`
- Linux: `./derle.sh`

The `test/` folder contains fake NVML, HWiNFO and Afterburner sources for trying the program without real hardware.

## Limitations

- It samples once per second and cannot see a voltage drop that lasts milliseconds. A normal 12V reading does not clear the power supply.
- GPU readings work on NVIDIA cards only.
- Values from Afterburner stay empty until a user logs in.
- The free version of HWiNFO turns off shared memory every 12 hours.
- It collects evidence. It does not fix the fault.

## References

- Super I/O register addresses: Linux kernel, `drivers/hwmon/nct6775`
- Voltage divider ratios: LibreHardwareMonitor
