# Humidity-controller

ESP32-C3 humidity and temperature controller with local OLED/encoder control
and an optional HiveMQ Cloud MQTT dashboard. Local sensing and relay control
continue if Wi-Fi, the broker, or the dashboard is unavailable.

## Local operation

After startup, press the encoder button to open **Settings**. Select
**Sensors**, then choose **Weather Monitor** or **DHT22**. The sensor page
marked with `*` is the active source for relay control. Rotate the encoder to
select humidity or temperature threshold, press to edit, rotate in 0.5
increments, and press again to keep the value. Select **Return** to go back.

Each sensor has independent targets. Remote updates apply to the currently
active sensor only, just like local settings. Targets remain in RAM and reset
to their defaults after a restart, matching the existing firmware behavior.
An active sensor error turns both actuators off.

## HiveMQ Cloud setup

1. Create a HiveMQ Cloud cluster and two separate access-management
   credentials: one for the ESP32 and one for the dashboard. Do not reuse the
   same username/password. Give the dashboard a topic permission set limited
   to this device; a dashboard password is present in that browser session.
2. Set topic permissions for device ID `01`:

   | Credential | Publish | Subscribe |
   | --- | --- | --- |
   | ESP32 device user | `humidifier/01/state`, `humidifier/01/status` | `humidifier/01/set` |
   | Browser dashboard user | `humidifier/01/set` | `humidifier/01/state`, `humidifier/01/status` |

   The ESP32 must be allowed to publish the retained `status` Last Will and
   `online` status. Both clients use QoS 1 for commands and status/state
   messages. Keep the device and dashboard credentials private.
3. In HiveMQ Cloud's cluster overview, copy the cluster URL/host (without a
   scheme, port, or path). Add the transport details below:

   - Firmware broker URI: `mqtts://<cluster-url>:8883`
   - Dashboard secure WebSocket URL: `wss://<cluster-url>:8884/mqtt`

   The ESP32 uses the MQTT TLS port `8883`; the browser uses secure WebSockets
   on port `8884` and path `/mqtt`. These are different URLs for the same
   cluster.
   The ESP32 synchronizes its clock with `pool.ntp.org` before TLS verification;
   allow outbound DNS, NTP (UDP 123), and MQTT TLS (TCP 8883). The phone needs
   outbound secure WebSockets (TCP 8884).
4. Create the local firmware configuration. `sdkconfig` is already tracked in
   this repository, so do **not** put Wi-Fi or broker secrets in it. Instead,
   from the repository root in PowerShell:

   ```powershell
   Copy-Item .\main\mqtt_config.example.h .\main\mqtt_config.h
   code .\main\mqtt_config.h
   ```

   Enter your router's 2.4 GHz Wi-Fi name/password, the firmware URI, device
   ID (`01` for this example), and the **ESP32 device** MQTT username/password.
   `main\mqtt_config.h` is ignored by git. Never commit it, `sdkconfig` changes
   containing credentials, or real credentials in the example file. The
   credentials are compiled into the firmware image, so protect the image and
   physical access to the board.
5. To use another device ID, change `HUMIDIFIER_MQTT_DEVICE_ID` in the local
   config and create matching broker permissions and dashboard topic access.
   Device IDs are limited to letters, digits, `_`, and `-` (up to 24
   characters).

The firmware publishes `humidifier/01/state` about every five seconds and
immediately after a changed remote setpoint is applied. Example:

```json
{"temp_c":28.4,"rh":57.0,"target_temp_c":30.0,"target_rh":60.0,"active_sensor":"weather_monitor","sensor_error":false}
```

`active_sensor` is `weather_monitor` or `dht22`. If that sensor is in error,
`temp_c` and `rh` are `null` and `sensor_error` is `true`. State messages are
not retained. A dashboard command to `humidifier/01/set` can contain either
or both of `target_temp_c` (0–50 °C) and `target_rh` (0–100 %RH), for example
`{"target_rh":62.0}`. Invalid JSON, unknown fields, wrong types, duplicate
JSON fields, and out-of-range values are rejected as a whole; setting only
humidity leaves the temperature target unchanged. The retained
`humidifier/01/status` message is `online` while connected and `offline` from
the broker Last Will after an unexpected disconnect.

## Build and flash (Windows PowerShell)

Install ESP-IDF **v6.1.1**, the ESP32-C3 toolchain, and the Espressif VS Code
extension. Open the extension's ESP-IDF PowerShell terminal with v6.1.1
selected (or activate your installed environment with
`. "$env:IDF_PATH\export.ps1"`). Confirm `idf.py --version` reports v6.1.1.
From the repository root:

```powershell
Set-Location 'C:\Users\ASUS\OneDrive\Desktop\humidifier_v3'
idf.py --version
idf.py reconfigure
idf.py build
idf.py -p COM15 flash monitor
```

The checked-in target is already ESP32-C3; `set-target` is not needed for this
project and can regenerate `sdkconfig`. The configured flash is 2 MB and the
partition table must use **Single factory app (large)** (`partitions_singleapp_large.csv`,
1500 KiB). If the build reports that the factory partition is 1 MiB, run
`idf.py menuconfig`, select **Partition Table → Single factory app (large)**,
save, then rebuild. Do not select the 1 MiB single-app partition for this
firmware.

The ESP-IDF Component Manager downloads the official `espressif/mqtt`
component and cJSON dependency during reconfiguration. TLS verification uses
the ESP-IDF certificate bundle. If using a different `sdkconfig`, enable
**Component config → mbedTLS → Certificate Bundle** in `idf.py menuconfig`.
Keep local `mqtt_config.h` out of commits. Inspect `git status` before staging:
this repository already tracks `sdkconfig`, and it may contain local changes.

## Dashboard and GitHub Pages

The standalone mobile dashboard is in [`docs/`](docs/). In the GitHub
repository open **Settings → Pages**, choose **Deploy from a branch**, select
branch **main** and folder **/docs**, then save. No Actions workflow or build
step is required. The expected site URL is
`https://yasiru-dilshan-amarasinghe.github.io/Humidity-controller/`.

Open the site from any network and enter the HiveMQ secure WebSocket URL, the
separate **dashboard** username/password, and device ID `01`. Press **Connect**.
The password is not saved to local storage or embedded in the site; it stays
in the browser session. Each browser connection gets a unique MQTT client ID,
so it cannot displace the ESP32 client. Use the dashboard credentials only in
the connection form, never in firmware or GitHub files.

The dashboard reports browser-to-broker connectivity separately from the
ESP32's retained online/offline status. It only treats a live, non-retained
state as fresh, and marks readings stale after 15 seconds. Save is enabled
only with a fresh state from an online controller. It publishes only changed
targets with QoS 1 and retain off. **Waiting for controller** remains visible
until a new state message confirms the requested values; a broker publish
acknowledgement is not confirmation.

## Test sequence

1. Before opening the site, use the HiveMQ Web Client for your cluster with
   the **dashboard** credentials. Subscribe to
   `humidifier/01/state` and `humidifier/01/status` with QoS 1. Confirm a fresh
   state and retained `online` status arrive. Publish
   `{"target_rh":62.0}` to `humidifier/01/set` with QoS 1 and retain disabled.
   Confirm the controller's new humidity target in the next state and on the
   OLED, and verify its temperature target did not change.
2. Open the GitHub Pages URL on your phone, turn off Wi-Fi so the phone uses
   mobile data, and connect with the secure WebSocket URL and dashboard
   credentials. Confirm the page shows a fresh reading and the active sensor.
   Change **only** the humidity target and save. Wait for **Controller
   confirmed**, verify the humidity target on both dashboard and OLED, and
   verify the temperature target is unchanged.
3. Disconnect the router's internet or stop the broker connection. Confirm
   local OLED/menu, sensor sampling, relay behavior, and PID control continue.
   Once no new state has arrived for 15 seconds the dashboard must show the
   reading as stale; the ESP32 status becomes offline once HiveMQ detects the
   lost connection and applies its Last Will. Restore connectivity and confirm
   the device reconnects and sends a fresh state.

## Verification notes

The active control sensor and each sensor's independent threshold values are
owned by the controller task. Remote commands are fully validated before they
are queued for that task. No settings are written to flash, and duplicate
setpoint delivery does not cause a second change when the target already
matches.
