"""Insomniac results bot: verifies result files sent in Telegram and publishes
them to the results repository (which builds the website).

    python insomniac_bot.py [--config config.json]

The bot token is read from a file (default ~/.config/insomniac-bot/token), so
it never ends up in the repository or in the config.
"""
from __future__ import annotations

import argparse
import asyncio
import json
import logging
import secrets
import subprocess
from dataclasses import asdict
from datetime import datetime, timezone
from pathlib import Path

from telegram import InlineKeyboardButton, InlineKeyboardMarkup, Update
from telegram.constants import ParseMode
from telegram.ext import (Application, CallbackQueryHandler, CommandHandler, ContextTypes, MessageHandler,
                          filters)

from verify import Report, VerifyError, verify_text

log = logging.getLogger("insomniac-bot")
HERE = Path(__file__).resolve().parent
MAX_FILE_BYTES = 2 * 1024 * 1024

DEFAULT_CONFIG = {
    "token_file": "~/.config/insomniac-bot/token",
    "cli": "insomniac",                       # Insomniac CLI (Linux build) for the engine proof
    "results_repo": "~/Projects/insomniac-results",    # local clone of the results repository
    "site_url": "https://jeykul.github.io/insomniac-results",
    "push": True,                             # git push after each published result
    "allow_debug": False,                     # accept debug-signed Android builds (testing only)
}


def load_config(path: Path) -> dict:
    cfg = dict(DEFAULT_CONFIG)
    if path.exists():
        cfg.update(json.loads(path.read_text()))
    for key in ("token_file", "cli", "results_repo"):
        cfg[key] = str(Path(cfg[key]).expanduser())
    return cfg


def escape(text: str) -> str:
    return text.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;")


# ---------------------------------------------------------------- the results repository

class ResultsRepo:
    def __init__(self, cfg: dict):
        self.root = Path(cfg["results_repo"])
        self.push = cfg["push"]
        self.site = cfg["site_url"].rstrip("/")

    @staticmethod
    def result_id(report: Report) -> str:
        return report.seed[:16]

    def _dir(self, report: Report) -> Path:
        return self.root / "results" / report.kind

    def known(self, report: Report) -> bool:
        """Same file (payload hash) or same run already published."""
        results = self.root / "results"
        if not results.exists():
            return False
        if any(results.glob(f"*/{self.result_id(report)}.insomniac.json")):
            return True
        for meta in results.glob("*/*.meta.json"):
            try:
                if json.loads(meta.read_text()).get("runId") == report.run_id:
                    return True
            except (OSError, ValueError):
                continue
        return False

    def publish(self, text: str, report: Report, submitter: str | None, telegram_id: int | None) -> str:
        rid = self.result_id(report)
        folder = self._dir(report)
        folder.mkdir(parents=True, exist_ok=True)
        # The signed file is stored byte for byte; everything the bot adds goes in the sidecar.
        (folder / f"{rid}.insomniac.json").write_text(text, encoding="utf-8")
        meta = {
            "id": rid,
            "runId": report.run_id,
            "kind": report.kind,
            "status": report.status,
            "tags": report.tags,
            "submitter": submitter,
            "telegramId": telegram_id,
            "publishedAt": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
            "attestation": report.attestation,
            "notes": report.notes,
        }
        (folder / f"{rid}.meta.json").write_text(json.dumps(meta, indent=2) + "\n", encoding="utf-8")
        name = f"{report.kind} {report.headline()} · {report.device_name()}"
        self._git("add", str(folder / f"{rid}.insomniac.json"), str(folder / f"{rid}.meta.json"))
        self._git("commit", "-m", f"Add result {rid}: {name}")
        if self.push:
            self._git("push")
        return f"{self.site}/r/{rid}.html"

    def _git(self, *args: str) -> None:
        subprocess.run(["git", "-C", str(self.root), *args], check=True, capture_output=True, timeout=120)


# ---------------------------------------------------------------- Telegram

def summary(report: Report) -> str:
    badge = "✅ Verified" if report.status == "verified" else "☑️ Checked"
    lines = [f"<b>{badge}</b> · {escape(report.headline())}", escape(report.device_name())]
    if report.device.get("os"):
        lines.append(escape(report.device["os"]))
    if report.tags:
        lines.append("Tags: " + escape(", ".join(report.tags)))
    if report.status == "checked":
        lines.append("<i>No hardware attestation: the engine proof and scores are correct, "
                     "the timings cannot be proven.</i>")
    lines.append("\nPublish this result?")
    return "\n".join(lines)


async def start(update: Update, context: ContextTypes.DEFAULT_TYPE) -> None:
    await update.message.reply_text(
        "Send me an Insomniac result file (*.insomniac.json).\n\n"
        "Android: on the results screen tap \"Share result file\" and pick this chat.\n"
        "Desktop: insomniac --result my.insomniac.json (or the file the GUI saves).\n\n"
        "I check it and ask before anything is published.")


async def on_document(update: Update, context: ContextTypes.DEFAULT_TYPE) -> None:
    cfg, repo = context.bot_data["cfg"], context.bot_data["repo"]
    doc = update.message.document
    if doc.file_size and doc.file_size > MAX_FILE_BYTES:
        await update.message.reply_text("That file is too large for a result file.")
        return
    data = await (await doc.get_file()).download_as_bytearray()
    try:
        text = bytes(data).decode("utf-8")
    except UnicodeDecodeError:
        await update.message.reply_text("That is not an Insomniac result file.")
        return
    try:
        report = await asyncio.to_thread(verify_text, text, Path(cfg["cli"]), cfg["allow_debug"])
    except VerifyError as e:
        await update.message.reply_text(f"❌ Rejected: {e}")
        return
    except RuntimeError as e:
        log.error("verification unavailable: %s", e)
        await update.message.reply_text("Verification is unavailable right now. Please try again later.")
        return
    if repo.known(report):
        await update.message.reply_text("This result has already been published.")
        return
    token = secrets.token_urlsafe(8)
    context.bot_data["pending"][token] = (text, report, update.effective_user.id)
    user = update.effective_user
    buttons = []
    if user.username:
        buttons.append([InlineKeyboardButton(f"Publish as @{user.username}", callback_data=f"{token}:name")])
    else:
        buttons.append([InlineKeyboardButton(f"Publish as {user.first_name}", callback_data=f"{token}:name")])
    buttons.append([InlineKeyboardButton("Publish anonymously", callback_data=f"{token}:anon")])
    buttons.append([InlineKeyboardButton("Don't publish", callback_data=f"{token}:no")])
    await update.message.reply_text(summary(report), parse_mode=ParseMode.HTML,
                                    reply_markup=InlineKeyboardMarkup(buttons))


async def on_choice(update: Update, context: ContextTypes.DEFAULT_TYPE) -> None:
    query = update.callback_query
    await query.answer()
    token, _, choice = (query.data or "").partition(":")
    pending = context.bot_data["pending"].pop(token, None)
    if pending is None:
        await query.edit_message_text("This request has expired. Send the file again.")
        return
    text, report, user_id = pending
    if update.effective_user.id != user_id:
        context.bot_data["pending"][token] = pending
        return
    if choice == "no":
        await query.edit_message_text("Not published. Your file was not stored.")
        return
    user = update.effective_user
    submitter = None
    if choice == "name":
        submitter = f"@{user.username}" if user.username else user.first_name
    repo: ResultsRepo = context.bot_data["repo"]
    if repo.known(report):
        await query.edit_message_text("This result has already been published.")
        return
    try:
        url = await asyncio.to_thread(repo.publish, text, report, submitter, user.id if choice == "name" else None)
    except (OSError, subprocess.SubprocessError) as e:
        log.error("publishing failed: %s", e)
        await query.edit_message_text("Publishing failed on the server. Please try again later.")
        return
    who = escape(submitter) if submitter else "anonymously"
    await query.edit_message_text(
        f"Published {who}: {escape(report.headline())}\n{url}\n(The page appears once the site has rebuilt, about a minute.)",
        parse_mode=ParseMode.HTML)


def main() -> None:
    ap = argparse.ArgumentParser(description="Insomniac results bot")
    ap.add_argument("--config", type=Path, default=HERE / "config.json")
    args = ap.parse_args()
    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(message)s")
    logging.getLogger("httpx").setLevel(logging.WARNING)  # its request lines contain the bot token
    cfg = load_config(args.config)
    token = Path(cfg["token_file"]).read_text().strip()
    app = Application.builder().token(token).build()
    app.bot_data.update(cfg=cfg, repo=ResultsRepo(cfg), pending={})
    app.add_handler(CommandHandler(["start", "help"], start))
    app.add_handler(MessageHandler(filters.Document.ALL, on_document))
    app.add_handler(CallbackQueryHandler(on_choice))
    log.info("bot running; results repo %s, CLI %s, debug builds %s", cfg["results_repo"], cfg["cli"],
             "accepted" if cfg["allow_debug"] else "rejected")
    app.run_polling(allowed_updates=Update.ALL_TYPES)


if __name__ == "__main__":
    main()
