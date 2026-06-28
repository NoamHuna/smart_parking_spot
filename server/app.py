"""
Parking server — the "brain" that mediates between you, the ESP32-CAM node, and
the vision API. Increment 1: the arbitration loop, triggered by curl on localhost.

Flow when you hit  GET /check :
  1. ask the ESP node  GET /state     -> sensor says FREE / OCCUPIED
  2. ask the ESP node  GET /snapshot  -> a fresh JPEG
  3. send the JPEG to Claude          -> camera says FREE / OCCUPIED
  4. arbitrate:
       agree    -> high-confidence answer
       disagree -> flag for a human (next increment: send the photo via Telegram)

Run:
  cd ~/esp32/parking_server
  python3 -m venv venv && source venv/bin/activate
  pip install -r requirements.txt
  export ANTHROPIC_API_KEY=sk-ant-...
  export ESP_BASE_URL=http://192.168.x.x      # the IP your ESP printed
  python app.py
Then, from another terminal:
  curl localhost:5000/check
"""

import base64
import os
import time

import requests
from flask import Flask, jsonify
import anthropic

# ---------------- config ----------------
ESP_BASE_URL = os.environ.get("ESP_BASE_URL", "http://192.168.1.50")
VISION_MODEL = "claude-opus-4-8"          # swap to "claude-haiku-4-5" for a cheaper/faster yes-no
SNAPSHOT_DIR = "snapshots"                # we keep every photo we judge (future training labels)

app = Flask(__name__)
claude = anthropic.Anthropic()            # reads ANTHROPIC_API_KEY from the environment

os.makedirs(SNAPSHOT_DIR, exist_ok=True)


# ---------------- talk to the ESP node ----------------
def get_sensor_state() -> str:
    """GET /state on the ESP -> 'FREE' or 'OCCUPIED'."""
    r = requests.get(f"{ESP_BASE_URL}/state", timeout=5)
    r.raise_for_status()
    return r.text.strip().upper()


def get_snapshot() -> bytes:
    """GET /snapshot on the ESP -> raw JPEG bytes."""
    r = requests.get(f"{ESP_BASE_URL}/snapshot", timeout=10)
    r.raise_for_status()
    return r.content


# ---------------- the vision call ----------------
def classify_image(jpeg: bytes) -> str:
    """Ask Claude whether a car occupies the spot. Returns FREE / OCCUPIED / UNKNOWN."""
    b64 = base64.standard_b64encode(jpeg).decode("utf-8")
    resp = claude.messages.create(
        model=VISION_MODEL,
        max_tokens=50,                    # a one-word answer is all we need
        messages=[{
            "role": "user",
            "content": [
                {"type": "image",
                 "source": {"type": "base64", "media_type": "image/jpeg", "data": b64}},
                {"type": "text",
                 "text": "This is a photo of a single parking spot. Is a vehicle "
                         "parked in it? Answer with exactly one word: OCCUPIED or FREE."},
            ],
        }],
    )
    text = "".join(b.text for b in resp.content if b.type == "text").strip().upper()
    if "OCCUPIED" in text:
        return "OCCUPIED"
    if "FREE" in text:
        return "FREE"
    return "UNKNOWN"


# ---------------- arbitration ----------------
@app.route("/check")
def check():
    try:
        sensor = get_sensor_state()
        jpeg = get_snapshot()
    except requests.RequestException as e:
        return jsonify({"error": f"could not reach ESP node: {e}"}), 502

    camera = classify_image(jpeg)

    # Keep the photo + both verdicts — this log is your future training data.
    stamp = time.strftime("%Y%m%d-%H%M%S")
    path = os.path.join(SNAPSHOT_DIR, f"{stamp}_sensor-{sensor}_cam-{camera}.jpg")
    with open(path, "wb") as f:
        f.write(jpeg)

    agree = (sensor == camera) and camera in ("FREE", "OCCUPIED")
    if agree:
        result = {"result": sensor, "confidence": "high", "agree": True}
    else:
        # disagreement -> a human should look. (Next increment: push photo to Telegram.)
        result = {"result": "DISPUTED", "agree": False,
                  "sensor": sensor, "camera": camera, "needs_human": True}

    result["snapshot"] = path
    return jsonify(result)


@app.route("/health")
def health():
    return jsonify({"ok": True, "esp": ESP_BASE_URL, "model": VISION_MODEL})


if __name__ == "__main__":
    app.run(host="0.0.0.0", port=5000)
