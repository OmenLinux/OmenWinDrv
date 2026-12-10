# OmenWinDrv

Keyboard lighting, fan, power and GPU control for HP OMEN laptops with 4-zone RGB, on Windows.
A port of [omen-rgb-keyboard](https://github.com/OmenLinux/omen-rgb-keyboard), the Linux driver.

> [!WARNING]
> This is early software that writes to your laptop's firmware. Use it at your own risk.
> Keyboard lighting, fan speed reading and max fan work on one OMEN laptop. GPU switching has
> only run against simulated hardware, and the rest is not yet confirmed on a real machine.

## Features

- **Lighting:** per-zone colors, brightness, 12 animations, restored after sleep
- **Fans:** speed and temperature readings, max fan, custom CPU and GPU curves
- **Power:** thermal profiles that follow the Windows power mode, CPU power limits
- **Graphics:** integrated, hybrid and NVIDIA-only modes
- **Omen key:** sends F24 or starts a program of your choice
- **GUI:** works with OMEN Control, which can install the driver for you

No HP software, SDK, test signing or Secure Boot change is needed, and the programs need no
runtime.

## Install

**Quit or uninstall OMEN Gaming Hub first.** It writes to the same firmware settings and the two
will fight.

Pick one:

| From | Steps |
|---|---|
| **The GUI** | Click **Install keyboard driver** on the setup card and approve the Windows prompt. It downloads the latest release |
| **A release zip** | Unzip, then run `.\install.ps1` in an administrator PowerShell |
| **Source** | `.\build.cmd`, then `.\install.ps1` in an administrator PowerShell |

If Windows refuses to run the script, start it with
`powershell -ExecutionPolicy Bypass -File .\install.ps1`.

On its first start the driver runs both fans at full speed for about 20 seconds to learn their
maximum speed.

To check that it works:

```powershell
& "$env:ProgramFiles\OmenRgbKeyboard\omenrgb.exe" status
# rgb=1 fan=1 version=1.0.0
```

`rgb=1` and `fan=1` mean the keyboard and fan interfaces were found.

**Update:** run `install.ps1` from the new version. **Remove:** `.\uninstall.ps1`, with `-Purge`
to delete saved settings too.

## Command line

`omenrgb.exe` is in `C:\Program Files\OmenRgbKeyboard`. Names match the Linux driver's sysfs
files.

```bat
omenrgb status
omenrgb get <name>
omenrgb set <name> <value>
```

### Lighting

| Name | Value | Example |
|---|---|---|
| `all`, `zone00` to `zone03` | `RRGGBB` | `set all FF0000` |
| `brightness` | 0 to 100 | `set brightness 60` |
| `lighting` | 0 or 1 | `set lighting 0` |
| `animation_mode` | see below | `set animation_mode rainbow` |
| `animation_speed` | 1 to 10 | `set animation_speed 5` |
| `gradient_config` | zones and colors | `set gradient_config "0,1:FF0000,00FF00;2,3:0000FF,FF00FF"` |

Animation modes: `static`, `breathing`, `rainbow`, `wave`, `pulse`, `chase`, `sparkle`,
`candle`, `aurora`, `disco`, `gradient`, `spectrum`.

### Fans and power

| Name | Value | Example |
|---|---|---|
| `fan/cpu_fan_rpm`, `fan/gpu_fan_rpm`, `fan/max_rpm` | read only | `get fan/cpu_fan_rpm` |
| `fan/cpu_temp`, `fan/gpu_temp` | read only, °C | `get fan/cpu_temp` |
| `fan/max_fan` | 0 or 1 | `set fan/max_fan 1` |
| `fan/thermal_profile` | `silent`, `normal`, `performance` | `set fan/thermal_profile performance` |
| `fan/fan_curve` | `temp:percent` points, or `default` | `set fan/fan_curve 45:0 60:40 75:70 90:max` |
| `fan/gpu_fan_curve` | points, or `cpu` to follow the CPU | `set fan/gpu_fan_curve cpu` |
| `fan/fan_curve_enable` | 0 or 1 | `set fan/fan_curve_enable 0` |
| `fan/fan_temp_zone`, `fan/gpu_fan_temp_zone` | `auto`, `bios`, `acpi`, `gpu` | `set fan/fan_temp_zone gpu` |
| `fan/power_limits` | PL1 and PL2 in watts, or `default` | `set fan/power_limits 45 90` |

### Graphics

`omenrgb get gpu/status` shows the current mode and which ones your laptop offers.

| `set gpu/mode` | What it does | Restart needed |
|---|---|---|
| `integrated` | Disables the NVIDIA GPU in Windows | No |
| `hybrid` | NVIDIA enabled, graphics switch (MUX) in hybrid | Only when leaving `nvidia` |
| `nvidia` | MUX drives the screen from NVIDIA, if your laptop has one | Yes |

Before using `integrated`, close games and other GPU programs. Monitors on ports wired to the
NVIDIA GPU will go dark.

**If the screen or GPU misbehaves**, enable the NVIDIA GPU in Device Manager, or set graphics
back to hybrid in BIOS setup if yours offers it.

## GUI

The GUI is [omen-rgb-keyboard-ui](https://github.com/OmenLinux/omen-rgb-keyboard-ui) (OMEN
Control) with Windows support, which is **not yet part of the upstream project**. Keep its folder
next to this one:

```powershell
cd ..\omen-rgb-keyboard-ui
npm ci --legacy-peer-deps
npm run build:renderer
npm start                 # run from source
npm run build:win         # or make an installer that includes the driver (run build.cmd first)
```

## Settings

`C:\ProgramData\OmenRgbKeyboard\config.ini`, editable by administrators. Restart the
`OmenRgbKeyboard` service afterwards.

| Key | Default | Meaning |
|---|---|---|
| `lighting_on_boot` | 1 | Turn the backlight on at start, unless brightness is 0 |
| `follow_windows_power_mode` | 1 | Changing the Windows power mode changes the thermal profile |
| `auto_preset_curves` | 0 | Let the built-in curve of the active profile drive the fans |
| `fan_speed0_auto` | -1 | What fan speed 0 means: -1 detect, 0 stops the fans, 1 automatic |
| `brightness_lock` | 0 | Kept for compatibility; has no effect on Windows |

**Omen key:** it sends F24, which PowerToys and similar tools can bind. To start a program
instead, create a string value `OmenKeyCommand` under `HKCU\Software\OmenRgbKeyboard`, quoting
paths that contain spaces.

## Troubleshooting

The log is `C:\ProgramData\OmenRgbKeyboard\driver.log`.

| Problem | Try |
|---|---|
| Fans ramp up and down, or settings revert | Quit OMEN Gaming Hub, and update the driver |
| Antivirus blocks or deletes a program | See below |
| `HP WMI BIOS interface not found` | Your firmware may not offer it. If running by hand, use an administrator terminal |
| Need to see errors live | Stop the service, then `omenrgb run` as administrator |

### Antivirus false positives

The programs are new, unsigned, run as a system service and start with Windows, so antivirus
software, especially behaviour-based protection, may flag them by mistake.

If you trust your copy (built yourself, or checked against the release's SHA-256), add exceptions
for `omenrgb.exe` and `omen-key-agent.exe`, reinstall, and report the false positive to your
antivirus vendor. An exception stops the antivirus watching a program that has full system rights,
so do not add one for a copy from an unknown source.

## Differences from the Linux driver

| Linux | Windows |
|---|---|
| CPU temperature from the CPU's own sensor | Not available without a kernel driver. Curves use the hottest of the HP firmware, ACPI and NVIDIA sensors |
| Built-in profile curves drive the fans | **Off by default**, because of the weaker sensors. The firmware controls the fans until you save a curve |
| Fan settings refreshed every 85 s | Every 8 s: some laptops drop them after about 20 s |
| optimus-manager for GPU switching | Built in |
| Omen key is `KEY_MSDOS` | F24 or a command |
| Mute LED handled by the driver | Left to the Windows audio driver |
| hwmon fan sensors | Not exposed; use `fan/*_fan_rpm` |

## How it works

This is a Windows service, not a kernel driver. Windows already exposes HP's firmware interface
through WMI (`root\WMI`, class `hpqBIntM`) using its own `wmiacpi.sys`.

| Program | Runs as | Job |
|---|---|---|
| `omenrgb.exe` | Service (SYSTEM); also the command line | All hardware control |
| `omen-key-agent.exe` | Each user at sign-in | Turns the Omen key into a keystroke or program |

The command line and GUI talk to the service over a local named pipe. **Any user signed in at the
PC can change lighting, fans, power limits and the graphics mode.** Network logons are refused.

`omenrgb metrics` is separate: it runs as you and prints process, CPU, GPU and network figures as
JSON for the GUI.

## Development

Building needs Visual Studio with the C++ workload, CMake and Ninja. `build.cmd` builds into
`build\` and runs the tests, which use simulated hardware.

To try the driver without touching hardware:

```powershell
.\build\omenrgb.exe run --simulate --pipe test      # first terminal
.\build\omenrgb.exe status --pipe test              # second terminal
$env:OMEN_PIPE_NAME = "test"                        # points the GUI at it
```

### Versions and releases

**Every push to `main` publishes a release**: a zip and its SHA-256, tagged `v1.0.0`, `v1.0.1` and
so on. Major and minor come from the `project()` line of `CMakeLists.txt`; the last number is one
above the highest existing tag of that series. Pull requests are built and tested but not released,
and carry the commit (`1.0.12+g1a2b3c4`). The programs are not code signed.

The GUI installs the newest release, so only push to `main` what you are ready for it to install.
It checks the zip against the SHA-256 GitHub lists for it, once after downloading and again with
administrator rights just before installing, and installs nothing if it does not match.

## License

[GPL-3.0](LICENSE). Ported from omen-rgb-keyboard by alessandromrc.
