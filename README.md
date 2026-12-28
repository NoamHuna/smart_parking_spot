# Smart Parking Spot

Know whether a parking spot is free before you get home.

A **VL53L1X distance sensor** on an **ESP32-CAM** watches the spot and holds the
live occupied/free state locally. A small **server** (a Raspberry Pi) runs a
**Telegram bot**: you tap a button, the server asks the node for its state *and*
a fresh photo, has **Claude vision** judge the photo, and reconciles the two —
only pinging you to decide when the sensor and the camera disagree.

## How it works

Two machines, one tiny HTTP contract:

```
  You (phone)
     │  Telegram
     ▼
 ┌──────────────┐   HTTP over home WiFi   ┌───────────────────┐
 │  Raspberry Pi│ ──── GET /state ──────► │   ESP32-CAM node  │
 │  Telegram bot│ ──── GET /snapshot ───► │   camera + ToF    │
 │  + Claude    │ ◄─── state + JPEG ───── │   by the spot     │
 └──────────────┘                         └───────────────────┘
```

**When you tap "Is it free?":**
1. The bot asks the node `/state` (the ToF's live reading).
2. It grabs a fresh photo from `/snapshot`.
3. Claude classifies the photo (car / no car).
4. **Agree** → the bot replies `FREE ✅` / `OCCUPIED 🚗`.
   **Disagree** → it sends you the photo with **[Free] [Occupied]** buttons and
   logs your tap (saved as training data).

The real-time detection runs **locally on the ESP32** (no network needed); the
Pi/Claude layer is only consulted on demand.

## Firmware: on-board detection

The board now decides by itself, from the camera only:

```
capture_task --queue of frames--> detect_task --mutex--> HTTP server
```

- `firmware/main/pipeline.c`: the two FreeRTOS tasks.
- `firmware/main/spot_detect.c`: the edge score and the decision.
- `firmware/main/bot.c`: answers on Telegram, straight from the board (needs
  `TELEGRAM_*` in `wifi_secrets.h`). It uses the same bot as `server/bot.py`, so
  run only one of the two.
- At night (`NIGHT_BELOW` in `spot_detect.h`) the score is divided by the brightness
  of the spot, because edges fade with the light. The switch comes from the picture
  itself, not from a clock. In a nearly black picture the answer is `UNKNOWN`.
- `GET /aim`: the picture with the spot rectangles drawn. If the board moved, turn
  it until each car fills its rectangle.
- `GET /stats`: scores, free gap in pixels, brightness, loop timing and free stack, as JSON.

The spot coordinates (`ROI` in `pipeline.c`) and the thresholds (`spot_detect.h`)
come from `/snapshot` pictures taken from the window. The coordinates fit that camera
position only. The maths can be tested on a laptop:

```bash
cd firmware
cc -Wall -Wextra -Imain test/test_spot_detect.c main/spot_detect.c -o /tmp/spot_test && /tmp/spot_test
```

The VL53L1X distance sensor described above is off by default (`USE_TOF` in
`parking_node.c`): it cannot reach the street.

## Layout

```
firmware/   ESP-IDF project for the ESP32-CAM node (camera + ToF + WiFi + HTTP)
server/     the "brain": Telegram bot + check logic + Claude vision
deploy/     Raspberry Pi systemd service (auto-start on boot)
```

## Node HTTP API (served over home WiFi)

| Endpoint        | Returns                                        |
| --------------- | ---------------------------------------------- |
| `GET /snapshot` | a fresh JPEG from the camera                   |
| `GET /state`    | `FREE` / `OCCUPIED` / `UNKNOWN` (live, ToF)     |

## Status

- [x] Node firmware: camera `/snapshot`, WiFi, HTTP server — **compiles**
- [x] Node firmware: real `/state` from the VL53L1X (ToF task + hysteresis) — **compiles**
- [x] Server: check logic (node → Claude → arbitrate) + verdict logging
- [x] Telegram bot: owner-only, persistent button, both flows — **verified end-to-end (sans node)**
- [x] Secrets externalized (`wifi_secrets.h`, `.env`); Raspberry Pi systemd service
- [ ] **Hardware bring-up** (flash node, verify WiFi, wire ToF, confirm camera+ToF coexist)
- [ ] Run the full loop against the live node

## Setup

### Firmware (ESP32-CAM)

```bash
# 1. WiFi credentials (git-ignored):
cp firmware/main/wifi_secrets.h.example firmware/main/wifi_secrets.h
#    edit wifi_secrets.h -> your 2.4GHz network

# 2. build + flash + monitor
source ~/.espressif/tools/activate_idf_v6.0.1.sh
idf.py -C firmware -p /dev/tty.usbserial-10 flash monitor
```
Wiring: ToF on **GPIO13 (SDA) / GPIO14 (SCL)** (the camera owns 21/22/23).

### Server (Mac for dev, Raspberry Pi for the real thing)

```bash
cd server
python3 -m venv venv && source venv/bin/activate
pip install -r requirements.txt

cp .env.example .env          # then edit .env with your real values:
#   ANTHROPIC_API_KEY, ESP_BASE_URL (the node's IP),
#   TELEGRAM_BOT_TOKEN (@BotFather), TELEGRAM_CHAT_ID (@userinfobot)

python bot.py                 # the Telegram bot (the real interface)
# or, for HTTP debugging without a phone:
python app.py                 # then: curl localhost:5000/check
```

## Run on a Raspberry Pi (auto-start on boot)

See `deploy/parking-bot.service`. In short:
```bash
sudo cp deploy/parking-bot.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now parking-bot
journalctl -u parking-bot -f        # watch its logs
```
(Adjust `User=` and the paths in the service file to match your Pi.)
