# Insomniac results bot

Telegram bot that verifies Insomniac result files (`*.insomniac.json`) and,
if the sender agrees, publishes them to the
[insomniac-results](https://github.com/JeyKul/insomniac-results) repository,
which builds the results website.

What it checks is described in [docs/RESULT_FORMAT.md](../docs/RESULT_FORMAT.md):
scores recomputed from the raw throughputs, the engine proof recomputed with
the Insomniac CLI, and on Android the hardware key attestation (official
release key, chain to Google's attestation root; no Play Integrity, works
with unlocked bootloaders). Duplicates (same file or same run) are refused.

## Run

```sh
cd bot
uv venv && uv pip install -r requirements.txt     # or python -m venv + pip
cp config.example.json config.json                 # adjust paths
.venv/bin/python insomniac_bot.py
```

- The bot token is read from `token_file` (default
  `~/.config/insomniac-bot/token`, mode 600). Never commit it.
- `cli` must be an Insomniac CLI with the `proof` command (this branch or newer);
  build it with `cmake -S .. -B ../build && cmake --build ../build`.
- `results_repo` is a clone of insomniac-results with push access; each
  published result is one commit, and the push rebuilds the site.
- `allow_debug: true` accepts debug-signed Android builds for testing.

Check a file without Telegram: `.venv/bin/python verify.py file.insomniac.json --cli <insomniac>`.
