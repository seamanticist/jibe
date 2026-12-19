---
title: Troubleshooting
description: Common issues and how to resolve them.
nav_section: Help
nav_order: 10
slug: troubleshooting
---

Find the symptom you see, then follow the fix under it. If nothing here matches, [get a log](#reporting-a-bug) and open an issue.

## Connection and network

### A reply stops with `h2 socket hangup (server accepted request; not replayed automatically)`

The connection dropped after the provider had started answering. jibe does not retry at that point, because a replay could duplicate the reply or re-run tool calls.

The cause is almost always the network. Corporate proxies, VPNs and CDN edges often close idle HTTP/2 connections after 30-60 seconds. jibe keeps idle connections for 90 seconds, so it can reuse one the network already closed.

Check the log:

```bash
grep http.stream_hangup ~/.jibe/logs/jibe.log
```

```
W net  http.stream_hangup: host=api.anthropic.com:443 reused=1 idle_ms=61402 status=200 …
```

- **`reused=1` and `idle_ms` near a round number** (30000, 60000): a network idle timeout. Set `JIBE_POOL_IDLE_TTL` (seconds) below it:

  ```bash
  JIBE_POOL_IDLE_TTL=45 jibe      # evict before the network does
  JIBE_POOL_IDLE_TTL=0  jibe      # no pooling at all (safest, slower)
  ```

- **`idle_ms` small or random**: ordinary packet loss or a flaky link. Connection reuse is not the cause.

### I get certificate or TLS verification errors

You are probably behind a proxy that re-encrypts traffic. Install the proxy's CA into the system trust store. See [Corporate Proxies](proxies.md). As a last resort, `JIBE_INSECURE=1` skips verification. Don't use it on shared setups.

## Sign-in and models

### jibe ignores my API key or login

Run `jibe status` to see which source jibe uses. The order is `--key` > `ANTHROPIC_API_KEY` > `CLAUDE_CODE_OAUTH_TOKEN` > on-disk credentials. An env var hides the credentials file.

### I get `HTTP 429` or “quota exceeded”

jibe looks at how long the provider says to wait:

- **Short wait** (burst or per-minute limit): jibe waits and retries by itself. The status bar counts the attempts.
- **More than 15 minutes** (daily or plan quota): jibe shows the error at once, since retrying can't work before the reset.

The wait comes from the `Retry-After` header, or from the error body. Google Gemini uses the body (`"retryDelay": "6043s"`, “Please retry in 1h40m”).

To continue, wait for the reset, add billing or credit, or switch model (`^/`) or provider (`^P`). On Gemini's free tier, `limit: 0` means that model gets no free requests. See [Providers › Google Gemini](providers.md#google-gemini).

### I get `HTTP 503`, “overloaded” or “service unavailable”

That's the provider, not jibe. jibe retries temporary errors like this by itself: 6 tries with growing waits (0.5 s up to 45 s, about 90 s in total). The status bar shows each attempt, and [[Esc]] stops it.

For a provider that is often down, turn on **Settings → General → Keep retrying on errors**. Temporary errors and rate limits then retry until it works or you press [[Esc]], every minute or so after the first few tries. Errors retrying can't fix (a bad key, a used-up quota, an unknown model) still stop at once.

### I see “this model can't read images — retried without them”

The provider rejected an image: the model has no vision, the format isn't supported, there were too many images, or your organisation turned image input off. jibe removes the images and sends the turn again, so you still get an answer about the text. This covers pasted images and images from tools, such as `read` on a `.png`. Your transcript keeps the images. If you need the image read, switch to a vision model (`^/`).

## Local models

### A local model (llama.cpp / vLLM) doesn't respond

- **The address is missing `/v1`.** Most local servers only serve under `/v1`. A bare `localhost:8080` gets `/v1` added. A partial path like `localhost:8080/api` is used as written and will 404. Use the picker (`^P` → Custom host) so the toast shows the path, or check with `JIBE_LOG=wire=trace`.
- **The model id doesn't match.** `llama-server` serves exactly what its `/v1/models` lists (often the GGUF filename). If the id isn't listed, jibe says *“model X isn't served by this host — pick one (^/)”*. Open `^/` and pick a listed model.
- **The chat template rejects the request.** Some models (gemma, gpt-oss) reject jibe's system prompt or tools. jibe shows the server's message. Run `JIBE_LOG=wire=trace` to see the request and the rejection.
- **It is slow, not stuck.** A big model can read the prompt silently for minutes. The phase chip says *“processing…”*, and the idle timeout for local endpoints is 10 minutes. Press `Esc` to cancel.

See [Providers › Custom hosts](providers.md#custom-hosts).

### A run stopped because the model kept repeating a tool call

The same tool call repeated with no progress first gets a note appended to its result (try something else, or finish), and the run stops only if the repetition continues after it. Re-running a check that already passes, the usual sign of a finished task, is reported as exactly that, and if an answer follows, `jibe run` counts the task as done. A sandbox that cannot start a process is never blamed on the model; after three such failures the run stops and names the environment.

### A local model says “I can't do all of that in one reply”

Small models sometimes refuse a big task. jibe's local prompt tells them to work step by step (see [Providers › The prompt local models get](providers.md#the-prompt-local-models-get)), but a ~20B model can still give up on a long spec. Ask for one part at a time, or use a bigger model.

## Tools and commands

### A command says Permission denied, or a tool is blocked

The sandbox may be blocking it. Change the sandbox in Settings → Sandbox, or start one run with `jibe --sandbox off`. See [Sandboxing](sandboxing.md).

### Ctrl+V doesn't paste my image

Images and copied files are read from the Wayland clipboard with `wl-paste`, so `wl-clipboard` must be installed and `WAYLAND_DISPLAY` set. Over ssh there is no Wayland session on the server, so only text arrives, through your terminal's own paste.

## The app itself

### jibe seems stuck after Esc

If it happens, restart jibe and file a bug with your `git rev-parse HEAD`.

Starting a new thread (`^N`) or switching threads during a reply stops that reply and its tools. Nothing from it lands in the thread you switched to.

### I see “wait for the thread to finish loading”

You pressed Enter while a thread was loading or a checkpoint rewind was running. jibe holds the message so it doesn't go into the thread you are leaving. Your draft stays in the box. Press Enter again when loading finishes.

### jibe uses a lot of disk, or settings and history won't save

- `jibe config` lists every folder jibe uses and its size.
- `jibe config doctor` checks each one is writable and private.
- Conversations are usually the largest. Move them with `jibe config move threads /some/big/disk` (then add the `export` line it prints), or expire old ones with `JIBE_THREADS_KEEP_DAYS=90`.
- `jibe config clean` lists files older versions left behind.

See [Storage](storage.md).

### The screen looks garbled

Some terminals lag on DEC 2026 synchronized output. File a bug with your `$TERM`, the terminal emulator name, and a screenshot.

## Getting a log for a bug report

```bash
JIBE_LOG=debug jibe --log-file /tmp/jibe.log
# reproduce, then attach /tmp/jibe.log
```

- For a provider or network problem, add `JIBE_LOG=wire=trace` to capture the raw request and response bytes.
- `jibe diagnostics` writes a redacted bundle (build info, provider, log tail) you can attach.
- If jibe crashed, stderr already has a backtrace and the last ~256 events (the flight recorder).

See [Logging & diagnostics](logging.md#reporting-a-bug).

:::note
Something not covered here? [Open an issue](https://github.com/seamanticist/jibe/issues) with `$TERM`, your emulator, the version, and a screenshot or paste of the relevant part.
:::
