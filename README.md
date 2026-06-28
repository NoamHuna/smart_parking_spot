# Smart Parking Spot

Know whether a parking spot is free before you get home. A **VL53L1X distance
sensor** on an **ESP32-CAM** holds the live occupied/free state locally; a
**Flask server** on a Mac can ask the node for its state *and* a fresh photo,
classify the photo with Claude vision, and reconcile the two — escalating to a
human (you) only when the sensor and the camera disagree.

## Layout

```
firmware/   ESP-IDF project for the ESP32-CAM node (camera + ToF + WiFi + HTTP)
server/     Flask "brain": queries the node, runs vision, arbitrates
```

## Node HTTP API (served over home WiFi)

| Endpoint        | Returns                                   |
| --------------- | ----------------------------------------- |
| `GET /snapshot` | a fresh JPEG from the camera              |
| `GET /state`    | `FREE` / `OCCUPIED` (ToF; currently stub) |

## Status

- [x] Node: WiFi + HTTP, real `/snapshot`, stubbed `/state`
- [x] Server: `/check` orchestration + vision + arbitration (curl-triggered)
- [ ] Wire the ToF sensor → real `/state`
- [ ] Telegram bot → push the photo on disagreement

## Build & run

**Firmware** (fill WiFi creds in `firmware/main/parking_node.c` first):
```bash
source ~/.espressif/tools/activate_idf_v6.0.1.sh
cd firmware
idf.py -p /dev/tty.usbserial-10 flash monitor
```

**Server:**
```bash
cd server
python3 -m venv venv && source venv/bin/activate
pip install -r requirements.txt
export ANTHROPIC_API_KEY=sk-ant-...
export ESP_BASE_URL=http://<node-ip>
python app.py
# then:  curl localhost:5000/check
```
