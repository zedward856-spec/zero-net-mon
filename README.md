# Zero Net Mon

A network monitor for the **M5Stack CardputerZero**, organised by port. The home screen has one tile per port (Ethernet, Wi-Fi 2.4G, USB-A, USB-C), and each opens the tools that port can use.

Install it from the CardputerZero app store, or build it yourself (below).

## What it does

| Tool | What it shows |
|---|---|
| **NETSCN** | Your address, gateway and its maker, DNS, latency to the gateway and the internet, Wi-Fi channel, signal and encryption, captive-portal check |
| **SUBSCN** | Every device on your subnet on a radar, with names (DNS, mDNS, NetBIOS), makers and a guess at what each one is |
| **PRTSCN** | Open TCP ports on one device: **P** about 70 common ports, **D** deep (1–1024 plus well-known higher ones), **A** all 65,535 |
| **PRTANL** | Each open port explained in plain words, with a risk rating |
| **AIRSCN** | Nearby Wi-Fi networks: channel, signal, authentication, cipher, warnings for open or WEP networks |
| **MONSCN** | Wi-Fi monitor mode: frames, networks, evil-twin and deauth warnings, `.pcap` recording (**R**) |
| **BTSCN** | Nearby Bluetooth devices |
| **LIVE** | Traffic graph and this device's own connections |
| **USBSCN** | What's plugged into a USB port: type, driver, speed, power |
| **PCLINK / KEYB** | With a PC on the device port, the CardputerZero types into it as a USB keyboard |

Scans only touch private networks you're on, using plain TCP connections. Public addresses are refused.

### Monitor mode

- **USB Wi-Fi adapter** that supports monitor mode: hops every channel, with signal strength.
- **Built-in Wi-Fi (CYW43439):** Zero Net Mon installs [nexmon](https://github.com/seemoo-lab/nexmon) listening firmware on request (MONSCN → **OK**), backs up the original firmware first and starts it straight away. **N** puts the original back.
  - Connected to Wi-Fi: every frame of your own network.
  - Other networks (**L** to pick one, **0–9** to set a channel): about 1 frame in 10, because the chip dozes.
  - The firmware is only installed over the exact original it was made from (firmware ID `01-bb9b5b66`).
  - Receive only: nothing is ever sent.
- Needs admin rights through `sudo`. On systems that run apps in a sandbox that blocks `sudo` (for example Gh0st OS), monitor mode can't work, and the app says so.

## Keys

- Arrows: **F X Z C**, no Fn needed (or Fn + `; , . /`).
- **OK** open, **ESC** back. **M** turns sound effects on or off. Hold **ESC** to quit.

## Building

The app is C++ with LVGL. The `.deb` for the CardputerZero (arm64) is cross-compiled with Zig:

```sh
tools/build-deb.sh          # -> ~/.cache/cpzdeb/out/zero-net-mon_<version>_arm64.deb
```

`build-deb.sh` explains what it needs (Zig, LVGL source, a Debian trixie arm64 sysroot that it fetches with checksums). A desktop build with SDL runs on a PC with made-up demo data:

```sh
cmake --preset linux-x86-64 && cmake --build build/linux-x86-64
```

## Licences

- Zero Net Mon: MIT ([LICENSE](LICENSE)).
- nexmon listening firmware and `nexutil` in `third_party/nexmon/`: GPL-3.0, Flint's prebuilt build of [flintdevices/nexmon](https://github.com/flintdevices/nexmon) (branch `flint-cpz`), unchanged. See [third_party/nexmon/README.md](third_party/nexmon/README.md).
- Fonts in `assets/fonts/`: see [assets/fonts/LICENSE.txt](assets/fonts/LICENSE.txt).
