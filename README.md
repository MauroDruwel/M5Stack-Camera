# M5Stack Camera for OctoPrint

Firmware for the **M5Camera B with an ESP32, OV2640, and PSRAM**. Put it on the same Wi-Fi network as OctoPrint to get a live MJPEG stream and full-resolution JPEG snapshots. Snapshot requests take priority while a live viewer is connected, so watching a print does not block timelapse capture.

## Build and flash

1. Install and activate **ESP-IDF v4.0.4**, the toolchain used to build this firmware. Then clone the fork and open the station-mode project. [ESP-IDF v4.0.4 setup](https://docs.espressif.com/projects/esp-idf/en/v4.0.4/get-started/index.html)

   ```sh
   git clone https://github.com/MauroDruwel/M5Stack-Camera.git
   cd M5Stack-Camera/wifi/wifi_sta
   ```

2. Copy the Wi-Fi configuration template and enter your network name and password in the local copy. Keep the local file and any binaries built with it private.

   ```sh
   cp main/wifi_credentials.example.h main/wifi_credentials.h
   ```

   In PowerShell, use `Copy-Item main/wifi_credentials.example.h main/wifi_credentials.h`.

3. To change the camera settings, run `idf.py menuconfig` and open **Camera model**. The menu exposes the board, JPEG resolution, JPEG quantization, camera input clock (XCLK), and frame buffer count. With PSRAM enabled, the M5Camera B defaults to 1600 × 1200, JPEG quantization 10, 22 MHz XCLK, and three frame buffers. Lower JPEG quantization values retain more detail.

4. Connect the camera over USB. Check the serial port before flashing if another ESP device is connected. Replace `PORT` with the camera's port, such as `COM4` or `/dev/ttyUSB0`.

   ```sh
   idf.py build
   idf.py -p PORT flash monitor
   ```

5. Find the camera's address in the `got ip:` message. The camera uses 2.4 GHz Wi-Fi.

## Connect OctoPrint

In **Settings → Classic Webcam**, enter these URLs with the IP address from the serial monitor.

| Classic Webcam field | URL |
| --- | --- |
| Stream URL | `http://CAMERA_IP:81/` |
| Snapshot URL | `http://CAMERA_IP/jpg` |

The original `http://CAMERA_IP/` stream URL redirects to port 81. The CameraWebServer-compatible aliases are `http://CAMERA_IP:81/stream` for live view and `http://CAMERA_IP/capture` for snapshots. Open the snapshot URL to check that the camera returns a JPEG, then set up timelapse capture in OctoPrint. [OctoPrint webcam configuration](https://github.com/OctoPrint/octoprint-docker/blob/master/README.md)

## Performance

The default M5Camera B build runs the camera DMA filter on core 0 and the Wi-Fi and HTTP tasks on core 1. Three JPEG buffers let the sensor capture a frame while the streamer sends another. The stream keeps only the newest queued frame, and pauses between frames to let snapshot requests finish. The default profile uses a 240 MHz CPU, a 24 KiB TCP send buffer, and disables Wi-Fi modem sleep for lower latency while powered over USB. [Espressif Wi-Fi performance and power saving](https://docs.espressif.com/projects/esp-idf/en/v4.0.4/api-guides/wifi.html)

On one M5Camera B, both firmwares were tested at 1600 × 1200, JPEG quantization 10, a 240 MHz CPU, and with Wi-Fi sleep disabled. Each test measured live frames for 30 seconds, followed by 10 snapshot requests while the live connection stayed open.

| Firmware | XCLK | Live fps | Median JPEG | Median snapshot latency | Snapshots received |
| --- | ---: | ---: | ---: | ---: | ---: |
| This fork | 20 MHz | 12.19 | 80.9 KiB | 207 ms | 10/10 |
| CameraWebServer (Arduino-ESP32 3.3.3) | 20 MHz | 2.96 | 111.9 KiB | 398 ms | 10/10 |
| This fork (default) | 22 MHz | 13.17 | 54.3 KiB | 221 ms | 10/10 |
| CameraWebServer (Arduino-ESP32 3.3.3) | 22 MHz | 2.66 | 108.1 KiB | 371 ms | 10/10 |

Wi-Fi RSSI at association was −75 dBm for this fork and −77 dBm for CameraWebServer. This fork uses three frame buffers and CameraWebServer uses two. The two drivers produced different JPEG sizes despite the same quantization setting. On this unit, the optional 24 MHz setting delivered 6.57 fps with 164.6 KiB median JPEGs, so the default stays at 22 MHz. Results vary with the scene, lighting, and network.

## Reproduce the benchmark

From the repository root, run the Python benchmark against the camera over the local network. Close any existing viewer before running it so each firmware serves a single live connection during the test.

```sh
python tools/benchmark_camera.py CAMERA_IP --firmware m5stack --seconds 30 --snapshots 10
python tools/benchmark_camera.py CAMERA_IP --firmware camerawebserver --seconds 30 --snapshots 10
```

Run the second command with Espressif CameraWebServer installed. For the configuration above, select `CAMERA_MODEL_M5STACK_V2_PSRAM`, enable PSRAM, set the post-initialization frame size to UXGA, and use the 240 MHz CPU setting. To select a 22 MHz input clock in CameraWebServer, request `http://CAMERA_IP/xclk?xclk=22` before opening the stream. Keep the camera position, lighting, network, JPEG quality, and sensor clock fixed across both runs. Record the CPU clock, Wi-Fi power-saving mode, firmware version, and RSSI alongside the results. The benchmark measures live-stream frame rate and snapshot latency while the live stream is open. It expects 1600 × 1200 by default. To test SVGA, configure both firmwares for that resolution and pass `--resolution 800x600`. Add `--json` to write machine-readable results to standard output. [CameraWebServer from Arduino-ESP32 3.3.3](https://github.com/espressif/arduino-esp32/tree/3.3.3/libraries/ESP32/examples/Camera/CameraWebServer)

## Compatibility and original examples

The OctoPrint firmware and hardware measurements in this fork target the M5Camera B. The original repository also includes ESP32-Camera, M5Camera A, M5Camera X, and M5Camera F configurations with different pin assignments. Check your board revision before building. [M5Stack camera board comparison](https://github.com/m5stack/M5-Schematic/blob/master/Units/m5camera/CameraComparison_en.md)

The original examples remain available for [Wi-Fi access point mode](wifi/wifi_ap/README.md), [UART](uart), [QR recognition](qr), [face recognition](face_recognize), [face and QR recognition](face_qr), and the [MPU6050](mpu6050). The binary files shipped with those examples are from upstream. Build the station-mode project from source for the OctoPrint firmware described here. [Original English documentation](README.upstream.md) · [Original Chinese documentation](README_zh_CN.md)
