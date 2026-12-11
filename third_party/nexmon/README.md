# nexmon listening firmware for the CardputerZero's built-in Wi-Fi (CYW43439)

These three files are Flint's prebuilt nexmon build. They are unchanged, and the package build checks them against these checksums:

| file | sha256 |
|---|---|
| cyfmac43439-sdio.49-nexmon.bin | 172701f3902511e279ef7fc9ea99c6276418543af0dd7b4c365c9cb20d45f414 |
| cyfmac43439-sdio.49-nexmon.clm_blob | e712b3d218e8b1e2747b092e03b8b0afcb8c8c8e355d2a4a0d47b493800f3f89 |
| nexutil | b131777afe1607aff2eabed6d123b80f85247c18e7dd18eab8a2ebc45a067fde |

- Source: https://github.com/flintdevices/nexmon (branch `flint-cpz`), release `cpz-7.95.49-cba75c9a`. It is a fork of https://github.com/seemoo-lab/nexmon, GPL-3.0.
- Firmware: Cypress/Infineon CYW43439 7.95.49 with nexmon's monitor-mode patch.
- Its firmware ID, as the driver reports it: `01-c51d9400` (the original 7.95.75 is `01-bb9b5b66`).
- What it can do on the CardputerZero (tested 2026-12-09):
  - listen only, with no frame sending;
  - no radiotap, so no signal strength;
  - no channel control: any chanspec command hangs the chip;
  - stopping is a driver reload. `nexutil -m0` followed by NetworkManager hangs the chip.
