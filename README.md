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

3. To change the camera settings, run `idf.py menuconfig` and open **Camera model**. The menu exposes the board, JPEG resolution, JPEG quantization, camera input clock (XCLK), and frame buffer count. With PSRAM enabled, the M5Camera B defaults to 1600 × 1200, JPEG quantization 10, 10 MHz XCLK, and two frame buffers. Lower JPEG quantization values retain more detail.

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

The default M5Camera B build uses ESP-IDF 4.0.4's Release (`-Os`) compiler profile, rather than Debug (`-Og`), with the original 160 MHz CPU and 10 MHz sensor input clock. Wi-Fi modem sleep stays enabled. The camera DMA filter runs on core 0 and the Wi-Fi and HTTP tasks run on core 1. The HTTP handler sends the sensor's own JPEG and writes the multipart header into reserved space before the image, so each frame needs one HTTP chunk and the JPEG itself stays in place. The driver holds one queued frame, and the live stream pauses between frames to let snapshots finish.

At the default clock, the OV2640's packed I2S FIFO mode puts two JPEG samples into each DMA word. At 1600 × 1200 this cuts DMA buffer memory from **50 KiB to 25 KiB**. The build still uses two JPEG frame buffers. The Release application image is **714,528 bytes**, 82,304 bytes smaller than the previous 796,832-byte Debug build. To troubleshoot a different sensor revision, disable **Pack two OV2640 JPEG samples per DMA word** in `idf.py menuconfig`.

### Hardware comparison

One M5Camera B was tested at 1600 × 1200, JPEG quantization 10, 160 MHz CPU, 10 MHz XCLK, two JPEG frame buffers, and Wi-Fi modem sleep enabled. Each run measured 30 seconds of live video and then requested ten full-resolution JPEGs while a live stream stayed open.

| Firmware | Live fps | Median JPEG | Median snapshot latency | Snapshots received |
| --- | ---: | ---: | ---: | ---: |
| Prior snapshot-priority build | 6.26 | 50.9 KiB | 346 ms | 10/10 |
| This fork with packed DMA | 5.99 | 69.5 KiB | 326 ms | 10/10 |
| CameraWebServer (Arduino-ESP32 3.3.3) | 3.53 | 77.4 KiB | 415 ms | 10/10 |

Association RSSI ranged from −77 to −71 dBm. JPEG sizes differed with the same quantization setting, so these runs describe observed performance on this camera and network. The DMA allocation and firmware-size reductions are independent of the scene.

A separate 60-second run of this fork delivered **340 valid frames (5.66 fps)** and **20/20 snapshots** while the stream was open. The legacy DMA option was also tested on the same camera.

### Release build and capture limit

The old Debug (`-Og`) build and the new Release (`-Os`) build both captured **32 frames in 5.12 seconds (6.25 fps)** in a sensor-only test before Wi-Fi started. In two live tests, Debug measured 6.11 fps at −79 dBm and Release measured 6.02 fps at −85 dBm. Both produced valid 1600 × 1200 JPEGs with matching quantization-table fingerprints. This did not show a live-FPS gain from `-Os`; it did produce a smaller application image. At the current 10 MHz sensor clock, capture itself is already at 6.25 fps.

Recent 25-second Release runs with a more detailed scene delivered about **5 fps** over Wi-Fi while 5/5 concurrent snapshots succeeded. The signal was −81 to −83 dBm, the median JPEG was 75–76 KiB, and the measured JPEG payload was about 3.1 Mbit/s. Other runs with smaller JPEGs delivered about 6.2 fps. That spread tracks the amount of JPEG data and the wireless link; the quantization tables and configured quality stayed the same.

I tested several alternatives at the same CPU and sensor clocks. A 16 KiB TCP send buffer matched the 10 KiB default at about 6.2 fps in the smaller-JPEG scene. A 32 KiB buffer fell to 3.14 fps and made snapshots take about 5 seconds, so the default remains 10 KiB. Disabling Wi-Fi modem sleep did not improve FPS. Three camera frame buffers and pinning HTTP to core 0 also failed to improve throughput; the firmware keeps two buffers and HTTP on core 1.

### Repeat comparison with larger frames

The order was packed DMA, prior build, prior build, packed DMA, with the clocks and image settings above. Each stream-only window lasted about 25 seconds. The firmware logged zero snapshot requests during those windows, and the JPEG quantization tables matched in both builds.

| Build | RSSI at association | Live fps | Median JPEG | JPEG payload |
| --- | ---: | ---: | ---: | ---: |
| Packed DMA | −82 dBm | 2.91 | 143.8 KiB | 3.43 Mbit/s |
| Prior build | −83 dBm | 2.73 | 139.3 KiB | 3.14 Mbit/s |
| Prior build | −82 dBm | 3.70 | 141.4 KiB | 4.29 Mbit/s |
| Packed DMA | −85 dBm | 0.43 | 135.7 KiB | 0.49 Mbit/s |

The first packed run falls inside the spread between the prior-build runs. The last packed run had the weakest signal and slow snapshots as well as slow live video. These results show the spread in delivered FPS on this link.

To isolate capture from the network, a temporary diagnostic build fetched and returned JPEG buffers directly on the ESP32 before starting Wi-Fi. The legacy DMA mode and packed mode each delivered **32 frames in about 5.12 seconds (6.25 fps)** on both passes, with no capture failures. Packed DMA used 25 KiB of DMA buffers versus 50 KiB in legacy mode.

## Reproduce the benchmark

From the repository root, run the Python benchmark against the camera over the local network. Close existing viewers and pause other snapshot polling first. Each firmware serves one live client at a time. A second live request waits for the first one to close, and separate snapshot requests can pause the stream between frames.

```sh
python tools/benchmark_camera.py CAMERA_IP --firmware m5stack --seconds 30 --snapshots 10
python tools/benchmark_camera.py CAMERA_IP --firmware camerawebserver --seconds 30 --snapshots 10
```

Run the second command with Espressif CameraWebServer installed. To match the fork's defaults, select `CAMERA_MODEL_M5STACK_V2_PSRAM`, enable PSRAM, set the post-initialization frame size to UXGA, set the sensor clock to 10 MHz, enable Wi-Fi sleep, and select a 160 MHz CPU. Keep the camera position, lighting, Wi-Fi access point, and JPEG quantization fixed across both runs. Record the firmware version and RSSI alongside the results. To test SVGA, configure both firmwares for that resolution and pass `--resolution 800x600`. Add `--json` to write machine-readable results to standard output. [CameraWebServer from Arduino-ESP32 3.3.3](https://github.com/espressif/arduino-esp32/tree/3.3.3/libraries/ESP32/examples/Camera/CameraWebServer)

## Compatibility and original examples

The OctoPrint firmware and hardware measurements in this fork target the M5Camera B. The original repository also includes ESP32-Camera, M5Camera A, M5Camera X, and M5Camera F configurations with different pin assignments. Check your board revision before building. [M5Stack camera board comparison](https://github.com/m5stack/M5-Schematic/blob/master/Units/m5camera/CameraComparison_en.md)

The original examples remain available for [Wi-Fi access point mode](wifi/wifi_ap/README.md), [UART](uart), [QR recognition](qr), [face recognition](face_recognize), [face and QR recognition](face_qr), and the [MPU6050](mpu6050). The binary files shipped with those examples are from upstream. Build the station-mode project from source for the OctoPrint firmware described here. [Original English documentation](README.upstream.md) · [Original Chinese documentation](README_zh_CN.md)
