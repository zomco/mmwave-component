<div align="center">
  <img src="./assets/mmwave_logo.svg" alt="MMWave Logo" width="200"/>
  <h1>毫米波雷达 ESPHome 组件</h1>
</div>

[![CI](https://github.com/zomco/mmwave-component/actions/workflows/ci.yml/badge.svg)](https://github.com/zomco/mmwave-component/actions/workflows/ci.yml)
[![Publish](https://github.com/zomco/mmwave-component/actions/workflows/publish.yml/badge.svg)](https://github.com/zomco/mmwave-component/actions/workflows/publish.yml)

[English](./README.md)

[mmwave.owkor.com](https://mmwave.owkor.com/) 上列出的毫米波雷达固件。选型号、对线、烧录都在这个网页完成。

## 使用

1. 用电脑版 Chrome 或 Edge 打开 [mmwave.owkor.com](https://mmwave.owkor.com/)。
2. 选择雷达和 ESP32-C3 主板，核对四根线（TX 与 RX 交叉）。
3. 在网页上烧录固件。
4. 在同一页面打开设备控制台，查看实时数据、配置和 Wi-Fi。
5. 可选：安装 Home Assistant 卡片。

   [![Open your Home Assistant instance and open a repository inside HACS.](https://my.home-assistant.io/badges/hacs_repository.svg)](https://my.home-assistant.io/redirect/hacs_repository/?owner=zomco&repository=mmwave-card&category=plugin)

1D 雷达上报距离，不上报地面坐标。2D 雷达上报 X/Y。R60ABD1 还上报呼吸、心率和睡眠，只供日常观察，不是医疗设备。手册数字和已知限制写在型号页，不写在这里。

LD2411S 没有 BLE Improv。见 `tests/ld2411s-esp32c3.factory.yaml`。

## 许可证

MIT
