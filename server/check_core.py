"""
check_core — the server's brain, with no interface attached.

One job: run a full parking check and return a plain dict. Both the HTTP
wrapper (app.py) and the Telegram bot (bot.py) call run_check() — one brain,
two front doors.

Config comes from environment variables (loaded from a .env file by the callers):
  ESP_BASE_URL        the node's address, e.g. http://192.168.1.50
  ANTHROPIC_API_KEY   your Claude key (read automatically by the SDK)
  VISION_MODEL        optional; defaults to claude-opus-4-8
"""

import base64
import logging
import os
import time

import requests
import anthropic

ESP_BASE_URL = os.environ.get("ESP_BASE_URL", "http://192.168.1.50")
VISION_MODEL = os.environ.get("VISION_MODEL", "claude-opus-4-8")
SNAPSHOT_DIR = os.environ.get("SNAPSHOT_DIR", "snapshots")

os.makedirs(SNAPSHOT_DIR, exist_ok=True)

_claude = None


def _client():
    """Create the Claude client lazily, on the first vision call. This keeps
    importing check_core from requiring ANTHROPIC_API_KEY — so the node-only
    test (which never reaches Claude) works even before the key is set."""
    global _claude
    if _claude is None:
        _claude = anthropic.Anthropic()   # reads ANTHROPIC_API_KEY from the env
    return _claude


# ---------------- talk to the ESP node ----------------
def get_sensor_state() -> str:
    r = requests.get(f"{ESP_BASE_URL}/state", timeout=5)
    r.raise_for_status()
    return r.text.strip().upper()


def get_snapshot() -> bytes:
    r = requests.get(f"{ESP_BASE_URL}/snapshot", timeout=10)
    r.raise_for_status()
    return r.content


# ---------------- the vision call ----------------
def classify_image(jpeg: bytes) -> str:
    """Ask Claude: is a car in the spot? -> FREE / OCCUPIED / UNKNOWN."""
    b64 = base64.standard_b64encode(jpeg).decode("utf-8")
    resp = _client().messages.create(
        model=VISION_MODEL,
        max_tokens=50,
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


# ---------------- the whole check ----------------
def run_check() -> dict:
    """
    Do one full check. Returns a dict:
      on failure:  {"ok": False, "error": "..."}
      on success:  {"ok": True, "sensor": "FREE", "camera": "OCCUPIED",
                    "agree": bool, "state": "FREE"|"OCCUPIED"|"DISPUTED",
                    "jpeg_path": "snapshots/...jpg"}
    """
    try:
        sensor = get_sensor_state()
        jpeg = get_snapshot()
    except requests.RequestException as e:
        return {"ok": False, "error": f"could not reach the node: {e}"}

    # A failed vision call must not sink the whole check: report the camera as
    # UNKNOWN, so the verdict is DISPUTED and the human gets the photo.
    try:
        camera = classify_image(jpeg)
    except Exception:
        logging.exception("vision call failed")
        camera = "UNKNOWN"

    # keep every photo + both verdicts (future training data)
    stamp = time.strftime("%Y%m%d-%H%M%S")
    path = os.path.join(SNAPSHOT_DIR, f"{stamp}_sensor-{sensor}_cam-{camera}.jpg")
    with open(path, "wb") as f:
        f.write(jpeg)

    agree = (sensor == camera) and camera in ("FREE", "OCCUPIED")
    return {
        "ok": True,
        "sensor": sensor,
        "camera": camera,
        "agree": agree,
        "state": sensor if agree else "DISPUTED",
        "jpeg_path": path,
    }


def log_verdict(jpeg_path: str, human_verdict: str) -> None:
    """Record the human's tie-break verdict in a CSV (training labels)."""
    logfile = os.path.join(SNAPSHOT_DIR, "verdicts.csv")
    is_new = not os.path.exists(logfile)
    with open(logfile, "a") as f:
        if is_new:
            f.write("timestamp,photo,human_verdict\n")
        f.write(f"{time.strftime('%Y-%m-%d %H:%M:%S')},{jpeg_path},{human_verdict}\n")
