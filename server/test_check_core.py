"""Offline tests: a fake node and a fake Claude. Run: python -m unittest"""

import os
import subprocess
import sys
import tempfile
import types
import unittest
from unittest import mock

os.environ["SNAPSHOT_DIR"] = tempfile.mkdtemp()
import check_core

HERE = os.path.dirname(os.path.abspath(__file__))


def fake_client(answer=None, error=None):
    client = mock.Mock()
    if error:
        client.messages.create.side_effect = error
    else:
        client.messages.create.return_value = types.SimpleNamespace(
            content=[types.SimpleNamespace(type="text", text=answer)])
    return client


class RunCheck(unittest.TestCase):
    def check(self, sensor, **claude):
        with mock.patch.object(check_core, "_claude", None), \
             mock.patch.object(check_core, "get_sensor_state", return_value=sensor), \
             mock.patch.object(check_core, "get_snapshot", return_value=b"jpeg"), \
             mock.patch.object(check_core.anthropic, "Anthropic",
                               return_value=fake_client(**claude)):
            return check_core.run_check()

    def test_agree(self):
        res = self.check("FREE", answer="FREE")
        self.assertTrue(res["agree"])
        self.assertEqual(res["state"], "FREE")

    def test_disagree(self):
        self.assertEqual(self.check("FREE", answer="OCCUPIED")["state"], "DISPUTED")

    def test_vision_failure_asks_the_human(self):
        with self.assertLogs(level="ERROR"):
            res = self.check("FREE", error=RuntimeError("api down"))
        self.assertTrue(res["ok"])
        self.assertEqual((res["camera"], res["state"]), ("UNKNOWN", "DISPUTED"))
        self.assertTrue(os.path.exists(res["jpeg_path"]))


class BotConfig(unittest.TestCase):
    def test_env_file_is_loaded_before_check_core(self):
        """load_dotenv has to run before check_core reads its settings."""
        code = ("import os, dotenv\n"
                "dotenv.load_dotenv = lambda *a, **k: os.environ.update("
                "ESP_BASE_URL='http://from-env', TELEGRAM_BOT_TOKEN='1:a', TELEGRAM_CHAT_ID='5')\n"
                "import bot\nprint(bot.check_core.ESP_BASE_URL)")
        env = {k: v for k, v in os.environ.items() if k != "ESP_BASE_URL"}
        out = subprocess.run([sys.executable, "-c", code], cwd=HERE, env=env,
                             capture_output=True, text=True, check=True).stdout
        self.assertEqual(out.strip(), "http://from-env")


if __name__ == "__main__":
    unittest.main()
