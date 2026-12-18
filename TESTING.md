# Testing on a Windows PC (step by step)

This is the procedure for checking the project on the laptop that has the
scope, and for collecting the information needed to improve it. It works on
Windows 7, 8, 10 and 11, 64-bit.

## What you need

| For | You need |
|---|---|
| **The diagnostic** (`hantek_diag.exe`) | Nothing extra. It runs on plain 64-bit Windows; no MATLAB. |
| SDK path (Hantek driver) | The Hantek 6022BL driver, and the **Microsoft Visual C++ 2010 Redistributable (x86)** (see Step 0). Hantek's full PC software installs both; the driver files alone do not install the runtime. |
| libusb path (WinUSB driver) | [Zadig](https://zadig.akeo.ie), only for test 2 below. |
| Using it from MATLAB | MATLAB **64-bit**, plus its add-on *MATLAB Support for MinGW-w64 C/C++ Compiler* (Home → Add-Ons). `loadlibrary` needs a compiler to read the `.h` files. |
| Not needed | Excel, Visual Studio, Python. The `.csv` files the diagnostic writes open in Excel if you want to look at them. |

**MATLAB on Windows 7:** recent MATLAB releases, including R2022a (the
version `tetbench.mlx` was saved with), do not officially support Windows 7.
I could not check the exact last version from here. Look up *System
Requirements – Previous Releases* on mathworks.com for the newest release that
lists Windows 7 SP1. The diagnostic below needs no MATLAB at all.

## Step 0: install the Visual C++ 2010 runtime (SDK path only)

Hantek's `HTMarch.dll` is a 32-bit program built with Visual C++ 2010 and
needs its runtime, `msvcr100.dll`. If it is missing, `HantekProxy.exe` cannot
start, and Windows may show *"The program can't start because MSVCR100.dll is
missing from your computer"*. This happens when only Hantek's driver (the
`.inf` / `.sys` files) is installed and not Hantek's full PC software.

- Install **Microsoft Visual C++ 2010 Redistributable Package (x86)** (file
  `vcredist_x86.exe`; the SP1 version is fine). Search for that exact name on
  microsoft.com and download it from there.
- It must be the **x86** (32-bit) package, **even on 64-bit Windows**: the
  64-bit package does not provide the file `HTMarch.dll` needs.
- If the laptop has no internet, download it on another PC and copy it over
  with a USB stick.
- If a `HantekProxy.exe` is still listed in Task Manager after an earlier
  attempt, end it.

`hantek_diag.exe` tells you whether the runtime was found ("Visual C++ 2010 x86
runtime ... present"). The libusb path (test 2) does not need it.

## Before you start

1. Copy the **whole** repository folder and keep the `libusb\` subfolder
   inside it, ideally at a short path such as `C:\Hantek-SDK`.
2. Connect known signals, probes switched to **1X**:
   - **CH1**: the scope's probe-adjust / calibration output, if it has one (a
     small metal tab with a 1 kHz square wave). Otherwise any signal whose
     frequency you know.
   - **CH2**: an AA battery, with the probe tip on **+** and the ground clip on
     **−** (about 1.5 V). If you have a multimeter, measure the battery too.

   With these the report shows whether the frequencies are right (so the
   sample-rate table is right) and whether the volts are right.
3. Windows may warn that `hantek_diag.exe` comes from an unknown publisher;
   choose *Run*.

## Results so far

Test 1 (SDK path) has run successfully on a Windows 7 SP1 64-bit laptop: the
scope, the Hantek driver and the sample-rate table for 1, 4 and 16 MSa/s are
confirmed. Still open: the volt scale (needs a known voltage on CH2, e.g. the
battery) and the whole libusb path (test 2). See README.md, "Επαληθευμένο σε
πραγματικό scope".

## Test 1: Hantek driver (SDK path)

1. Plug in the scope. In Device Manager it should appear with the Hantek
   driver.
2. Double-click **`hantek_diag.exe`** in the repository folder. It takes about
   15 seconds and waits for Enter at the end. It writes, in the same folder:
   - `hantek_report_<date>_<time>.txt`: **the file to send**
   - `hantek_cal.txt`: the scope's factory calibration (the libusb test uses it)
   - `hantek_sdk_capture.csv`: 100 000 samples at 1 MSa/s
   - `HantekProxy.log`
3. Optional, if MATLAB works on that PC: set the Current Folder to the
   repository and run `tetbench_sdk.m`. Copy the Command Window text and take a
   screenshot of the figure.

## Test 2: WinUSB driver (libusb path)

Do this after test 1, because test 1 saves the factory calibration. This
changes the scope's driver. `libusb/README.md` (section "Επιστροφή στον driver
της Hantek") explains how to change it back.

1. Start Zadig → *Options → List All Devices* → select the device with USB ID
   **04B4 602A** (or 04B5 602A) → driver **WinUSB** → *Replace Driver*.
2. Run `hantek_diag.exe` again. The first time, uploading the firmware will
   probably end with an error after about 10 s: the scope restarts as a new
   USB device (**1D50 608E**, called "fx2lafw") that has no driver yet. The
   report shows this.
3. In Zadig select **1D50 608E** ("fx2lafw") → **WinUSB** → *Install Driver*.
4. Run `hantek_diag.exe` once more. This run streams for a few seconds at 1, 4,
   8 and 16 MSa/s.
5. Optional, with MATLAB: run `libusb/tetbench_libusb.m` with `SIMULATE = 0`
   (Current Folder = `libusb`).

## What to send

- every `hantek_report_*.txt`,
- `HantekProxy.log` if the SDK test failed,
- what was connected to CH1 and CH2 (and the multimeter reading of the
  battery, if you have one),
- if you used MATLAB: the MATLAB version (type `ver`), the Command Window text
  and a screenshot of the figure.

## Other options

Run from a command prompt in the repository folder:

| Command | What it does |
|---|---|
| `hantek_diag.exe --sdk` | SDK test even if the Hantek driver was not detected |
| `hantek_diag.exe --libusb` | libusb test even if WinUSB was not detected |
| `hantek_diag.exe --simulate` | libusb test on simulated data (no scope needed) |
| `hantek_diag.exe --no-pause` | does not wait for Enter at the end |

MATLAB without a scope: `SIMULATE = 1` in `libusb/tetbench_libusb.m`.

`hantek_diag.exe` is built from `diag/hantek_diag.c` with `diag/build_diag.sh`.
