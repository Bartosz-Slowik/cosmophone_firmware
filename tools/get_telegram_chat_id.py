#!/usr/bin/env python3
"""Find chat IDs that have recently messaged a Telegram bot."""

import getpass
import json
import os
import ssl
import sys
import time
from pathlib import Path
from urllib.error import HTTPError, URLError
from urllib.parse import urlencode
from urllib.request import Request, urlopen


WAIT_SECONDS = 120
LONG_POLL_SECONDS = 20
ENV_FILE = Path(__file__).resolve().parents[1] / ".env"


def load_configured_token():
    token = os.environ.get("TELEGRAM_BOT_TOKEN", "").strip()
    if token:
        return token

    try:
        lines = ENV_FILE.read_text(encoding="utf-8").splitlines()
    except FileNotFoundError:
        return ""
    except OSError:
        raise RuntimeError("Could not read the local .env file.") from None

    for line in lines:
        line = line.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        key, value = line.split("=", 1)
        if key.strip() != "TELEGRAM_BOT_TOKEN":
            continue
        value = value.strip()
        if len(value) >= 2 and value[0] == value[-1] and value[0] in ("'", '"'):
            value = value[1:-1]
        return value.strip()
    return ""


def api_error_message(error):
    try:
        payload = json.loads(error.read().decode("utf-8"))
        message = payload.get("description")
        if isinstance(message, str):
            return "".join(char for char in message if char.isprintable())[:240]
    except (UnicodeDecodeError, json.JSONDecodeError, AttributeError):
        pass
    return "Telegram API request failed."


def get_updates(token):
    query = urlencode(
        {
            "timeout": LONG_POLL_SECONDS,
            "limit": 100,
            "allowed_updates": json.dumps(["message", "channel_post"]),
        }
    )
    url = "https://api.telegram.org/bot{}/getUpdates?{}".format(token, query)
    request = Request(url, headers={"User-Agent": "TelegramChatIdHelper/1.0"})
    try:
        with urlopen(
            request, timeout=LONG_POLL_SECONDS + 10, context=ssl.create_default_context()
        ) as response:
            payload = json.loads(response.read().decode("utf-8"))
    except HTTPError as error:
        raise RuntimeError(api_error_message(error)) from None
    except (URLError, TimeoutError, OSError):
        raise RuntimeError(
            "Could not reach api.telegram.org; check your internet connection."
        ) from None
    except (UnicodeDecodeError, json.JSONDecodeError):
        raise RuntimeError("Telegram returned an unreadable response.") from None

    if not isinstance(payload, dict):
        raise RuntimeError("Telegram returned an unexpected response.")
    if not payload.get("ok"):
        description = payload.get("description")
        if isinstance(description, str):
            description = "".join(
                char for char in description if char.isprintable()
            )[:240]
            raise RuntimeError(description)
        raise RuntimeError("Telegram rejected the request.")

    updates = payload.get("result")
    if not isinstance(updates, list):
        raise RuntimeError("Telegram returned an unexpected update list.")
    return updates


def find_chats(updates):
    chats = {}
    for update in updates:
        if not isinstance(update, dict):
            continue
        for update_type in ("message", "channel_post"):
            message = update.get(update_type)
            if not isinstance(message, dict):
                continue
            chat = message.get("chat")
            if not isinstance(chat, dict) or "id" not in chat:
                continue

            chat_id = str(chat["id"])
            if not chat_id.lstrip("-").isdigit():
                continue
            label = chat.get("title") or chat.get("username") or chat.get("first_name")
            if isinstance(label, str):
                label = "".join(char for char in label if char.isprintable())[:80]
            else:
                label = ""

            chats[chat_id] = (chat.get("type", "unknown"), label)

    return chats


def main():
    token = load_configured_token()
    if token:
        print("Using the configured Telegram bot token (hidden).")
    else:
        print("Paste the bot token from @BotFather when prompted.")
        token = getpass.getpass("Bot token (input hidden): ").strip()
    if not token:
        print("No token entered.", file=sys.stderr)
        return 1

    print()
    print("Now open the bot in Telegram and send it /start (or a message).")
    print("Waiting up to {} seconds for an update...".format(WAIT_SECONDS))
    deadline = time.monotonic() + WAIT_SECONDS

    try:
        while time.monotonic() < deadline:
            chats = find_chats(get_updates(token))
            if chats:
                print()
                print("Chat IDs (enter the chosen ID in the device's Telegram app):")
                for chat_id, (chat_type, label) in sorted(chats.items()):
                    description = " - {}".format(label) if label else ""
                    print("{}  [{}]{}".format(chat_id, chat_type, description))
                return 0
    except RuntimeError as error:
        print("Error: {}".format(error), file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print("\nStopped.")
        return 130

    print(
        "No chat update received. Send /start to the bot and run this helper again.",
        file=sys.stderr,
    )
    return 1


if __name__ == "__main__":
    sys.exit(main())
