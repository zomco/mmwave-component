<div align="center">
  <img src="./assets/mmwave_logo.svg" alt="MMWave Logo" width="200"/>
  <h1>MMWave Radar ESPHome Component</h1>
</div>

[![CI](https://github.com/zomco/mmwave-component/actions/workflows/ci.yml/badge.svg)](https://github.com/zomco/mmwave-component/actions/workflows/ci.yml)
[![Publish](https://github.com/zomco/mmwave-component/actions/workflows/publish.yml/badge.svg)](https://github.com/zomco/mmwave-component/actions/workflows/publish.yml)

[中文文档](./README_CN.md)

Firmware for the millimetre-wave radars listed at [mmwave.owkor.com](https://mmwave.owkor.com/). The page is where you pick a model, check the wiring, and flash the board.

## Use it

1. Open [mmwave.owkor.com](https://mmwave.owkor.com/) in desktop Chrome or Edge.
2. Choose the radar and the ESP32-C3 board, then check the four wires (TX and RX crossed).
3. Flash the firmware from the page.
4. Open the device console on the same page for live data, settings, and Wi-Fi.
5. Optional: add the Home Assistant card.

   [![Open your Home Assistant instance and open a repository inside HACS.](https://my.home-assistant.io/badges/hacs_repository.svg)](https://my.home-assistant.io/redirect/hacs_repository/?owner=zomco&repository=mmwave-card&category=plugin)

1D radars report distance, not a position on the floor. 2D radars report X/Y. R60ABD1 also reports breathing, heart rate, and sleep for everyday observation — not a medical device. Manual figures and known limits are on the model page, not here.

BLE Improv provisioning is not available on LD2411S. See `tests/ld2411s-esp32c3.factory.yaml`.

## License

MIT
