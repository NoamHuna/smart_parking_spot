"""
app.py — a thin HTTP wrapper over check_core, for debugging with curl.

The Telegram bot (bot.py) is the real interface now; this just exposes the
same check over HTTP so you can test the pipeline without a phone:

    curl localhost:5000/check
    curl localhost:5000/health
"""

import os

from dotenv import load_dotenv
from flask import Flask, jsonify

load_dotenv(os.path.join(os.path.dirname(__file__), ".env"))
import check_core          # imported after load_dotenv so it sees the env

app = Flask(__name__)


@app.route("/check")
def check():
    res = check_core.run_check()
    return jsonify(res), (200 if res.get("ok") else 502)


@app.route("/health")
def health():
    return jsonify({"ok": True, "esp": check_core.ESP_BASE_URL, "model": check_core.VISION_MODEL})


if __name__ == "__main__":
    app.run(host="0.0.0.0", port=5000)
