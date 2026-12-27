"""
bot.py — the Telegram interface for the parking system.

Two flows:
  1. You tap "Is it free?" -> run a check ->
        agree    : reply FREE / OCCUPIED
        disagree : send the photo + [Free] [Occupied] buttons so you decide
  2. You tap Free/Occupied -> the verdict is logged (training data)

Only your chat ID may use the bot. Secrets come from a .env file:
  TELEGRAM_BOT_TOKEN   from @BotFather
  TELEGRAM_CHAT_ID     your numeric id (from @userinfobot)
"""

import asyncio
import logging
import os

from dotenv import load_dotenv
from telegram import (Update, ReplyKeyboardMarkup, KeyboardButton,
                      InlineKeyboardButton, InlineKeyboardMarkup)
from telegram.ext import (Application, CommandHandler, MessageHandler,
                          CallbackQueryHandler, TypeHandler, filters, ContextTypes)

load_dotenv(os.path.join(os.path.dirname(__file__), ".env"))
import check_core          # imported after load_dotenv so it sees the env

logging.basicConfig(level=logging.INFO)
# httpx logs each request URL at INFO — and the URL contains the bot token.
# Quiet it so the token never lands in logs.
logging.getLogger("httpx").setLevel(logging.WARNING)

TOKEN = os.environ["TELEGRAM_BOT_TOKEN"]
ALLOWED_ID = int(os.environ["TELEGRAM_CHAT_ID"])

BUTTON_TEXT = "Is it free? 🅿️"
KEYBOARD = ReplyKeyboardMarkup([[KeyboardButton(BUTTON_TEXT)]], resize_keyboard=True)


def _allowed(update: Update) -> bool:
    """Whitelist: only our own chat ID gets served."""
    uid = update.effective_user.id if update.effective_user else None
    if uid != ALLOWED_ID:
        logging.warning("IGNORING message from user id %s (allowed id = %s)", uid, ALLOWED_ID)
        return False
    return True


async def _log_all(update: Update, context: ContextTypes.DEFAULT_TYPE):
    """Diagnostic: log every incoming update before any handler runs."""
    uid = update.effective_user.id if update and update.effective_user else None
    text = update.message.text if update and update.message else None
    cb = update.callback_query.data if update and update.callback_query else None
    logging.debug("UPDATE from user=%s text=%r callback=%r", uid, text, cb)


async def start(update: Update, context: ContextTypes.DEFAULT_TYPE):
    if not _allowed(update):
        return
    await update.message.reply_text(
        "Parking bot ready. Tap the button to check the spot.",
        reply_markup=KEYBOARD,
    )


async def do_check(update: Update, context: ContextTypes.DEFAULT_TYPE):
    if not _allowed(update):
        return
    await update.message.reply_text("Checking… 🔎")

    # run_check does blocking network/vision work -> run it off the event loop
    res = await asyncio.to_thread(check_core.run_check)

    if not res["ok"]:
        logging.warning("check failed: %s", res["error"])          # detail stays in the log
        await update.message.reply_text(
            "⚠️ Can't reach the parking sensor right now — it may be offline.")
        return

    logging.info("check by owner -> %s (sensor=%s camera=%s)",
                 res["state"], res["sensor"], res["camera"])

    if res["agree"]:
        msg = "✅ The spot is FREE" if res["state"] == "FREE" else "🚗 The spot is OCCUPIED"
        await update.message.reply_text(msg, reply_markup=KEYBOARD)
        return

    # disagreement -> ask the human, remember which photo we're asking about
    context.user_data["pending_photo"] = res["jpeg_path"]
    buttons = InlineKeyboardMarkup([[
        InlineKeyboardButton("Free ✅", callback_data="verdict:FREE"),
        InlineKeyboardButton("Occupied 🚗", callback_data="verdict:OCCUPIED"),
    ]])
    caption = (f"🤔 Not sure — sensor says {res['sensor']}, camera says {res['camera']}.\n"
               f"You decide:")
    with open(res["jpeg_path"], "rb") as photo:
        await update.message.reply_photo(photo=photo, caption=caption, reply_markup=buttons)


async def on_verdict(update: Update, context: ContextTypes.DEFAULT_TYPE):
    q = update.callback_query
    if not q or q.from_user.id != ALLOWED_ID:
        return
    await q.answer()
    verdict = q.data.split(":", 1)[1]                     # "FREE" / "OCCUPIED"
    path = context.user_data.pop("pending_photo", "unknown")
    check_core.log_verdict(path, verdict)
    await q.edit_message_caption(caption=f"Logged your call: {verdict} 👍")


def main():
    app = Application.builder().token(TOKEN).build()
    app.add_handler(TypeHandler(Update, _log_all), group=-1)   # diagnostic: log every update
    app.add_handler(CommandHandler("start", start))
    app.add_handler(CommandHandler("free", do_check))
    app.add_handler(MessageHandler(filters.Text([BUTTON_TEXT]), do_check))   # exact-match, not regex
    app.add_handler(CallbackQueryHandler(on_verdict, pattern=r"^verdict:"))
    logging.info("bot starting (long-polling)…")
    app.run_polling()


if __name__ == "__main__":
    main()
