---
title: Environment variables
description: Every environment variable jibe reads — what it does, what it defaults to, and when you'd actually reach for it.
nav_section: Advanced
nav_order: 56
slug: environment
---

This page lists every environment variable jibe reads. Most people never
set any of them: jibe runs fine with none.

Use them for one-off overrides, debugging and scripted runs. For lasting
preferences, use [settings](configuration.md) ([[Ctrl+S]]) instead.

## Commonly used

| Variable | What it does |
|----------|--------------|
| `JIBE_HOME` | Moves all jibe state. Default `~/.jibe`. |
| `JIBE_LOG` | Sets how much goes to the log, e.g. `debug` or `warn,wire=trace`. |
| `ANTHROPIC_API_KEY`, `OPENAI_API_KEY`, ... | Provider API keys. See [Providers & models](#providers--models). |
| `JIBE_POOL_IDLE_TTL` | Lower it if answers fail with `h2 socket hangup`. |

The full list follows, grouped by what each variable affects.

:::tip Debugging something right now?
Start with [`JIBE_LOG`](#diagnostics). In a debug build everything is
already logged to `~/.jibe/logs/jibe.log` with no variable set at all.
:::

## Diagnostics

One log, one switch. See **[Logging & diagnostics](logging.md)** for the
channel list and line format.

| Variable | Effect |
|----------|--------|
| `JIBE_LOG` | The diagnostic filter. `trace` · `debug` · `info` · `warn` · `error` · `off`, plus `channel=level` overrides (`warn,wire=trace`) and `rotate=off` to keep the whole log in one file. **Release builds default to `warn`** (~2 lines per healthy session) so `jibe diagnostics` works with no setup; debug builds default to everything. |
| `JIBE_LOG_BODIES` | Include payloads (wire bodies, tool args) in the log. Off by default — these carry user data. |
| `JIBE_TRACE_TOOLS` | Older spelling of `--events jsonl`; `=1` selects the same stream. Prefer the flag — it shows up in `--help`. |
| `JIBE_NO_STDERR_REDIRECT` | Keep subsystem stderr (MCP servers, sandbox) on the terminal instead of capturing it. Debug-only — it will scribble over the TUI. |
| `JIBE_STARTUP_TRACE` | A file path. Each startup stage appends `+12.3 ms  name` to it, timed from launch, so you can see where launch time goes. Unset: no cost. |
| `MIMALLOC_PURGE_DELAY` | mimalloc's own knob. jibe sets it to `0` (give freed memory back to the OS at once) unless you set it. |

## Providers & models

| Variable | Effect |
|----------|--------|
| `ANTHROPIC_API_KEY` · `OPENAI_API_KEY` · `GROQ_API_KEY` · `OPENROUTER_API_KEY` · `TOGETHER_API_KEY` · `CEREBRAS_API_KEY` · `DEEPSEEK_API_KEY` · `XAI_API_KEY` · `MISTRAL_API_KEY` · `GEMINI_API_KEY` / `GOOGLE_API_KEY` · `FIREWORKS_API_KEY` · `OPENCODE_API_KEY` | Per-provider API keys. Each provider also falls back to `OPENAI_API_KEY` where its wire is OpenAI-compatible. Keys saved via `jibe login` take precedence. |
| `CLAUDE_CODE_OAUTH_TOKEN` | Use an existing Claude Code OAuth token instead of signing in. |
| `JIBE_API_HOST` / `JIBE_OAUTH_HOST` | Point the Anthropic wire at a different API / OAuth host (gateways, enterprise proxies). |
| `JIBE_OLLAMA_NUM_CTX` · `JIBE_OLLAMA_NUM_PREDICT` · `JIBE_OLLAMA_TEMPERATURE` | Override Ollama's context window, output cap, and sampling temperature. Otherwise jibe picks per model. |
| `JIBE_MAX_OUTPUT_TOKENS` | Cap `max_tokens` on every request (mirrors Claude Code's knob). Useful against a provider that rejects large output budgets. |
| `JIBE_MAX_SKILLS` | Override the tier-1 skill catalog cap (default 64, clamped to 8–4096). Beats `Settings → Skills`, where `0` means unlimited. Lower it for small-context models, raise it for large skill libraries. |
| `JIBE_FORCE_EFFORT` | Force a reasoning-effort tier for every turn, overriding what the model's capabilities imply. For A/B-ing effort, not everyday use. |
| `JIBE_NO_PREWARM` | Skip the TLS/connection prewarm at startup. |
| `JIBE_POOL_IDLE_TTL` | How many seconds an idle HTTP/2 connection may be reused. Default 90, or 450 behind a SOCKS proxy; `0` turns pooling off. **If answers fail with `h2 socket hangup (server accepted request; not replayed automatically)`, lower it.** That error means a proxy, VPN or CDN closed the connection first. Set this below your network's idle timeout and jibe re-dials quietly instead. `grep http.stream_hangup` in the log shows the idle age of each hangup. |
| `JIBE_FORCE_REMOTE` | No effect since 0.9.42: there is no separate remote cadence any more. Still accepted. |

## Smart Mode

Off by default and a byte-for-byte no-op when off — see
**[Smart Mode](smart-mode.md)**.

| Variable | Effect |
|----------|--------|
| `JIBE_SMART_MODE` | Session pin for the master switch: `1` on, `0` off, for this process only. Never persisted (safe for CI). |
| `JIBE_SMART_NO_INTERNAL` | Keep engine-internal calls (compaction summary, thread title) on the main model instead of the Utility slot. |
| `JIBE_SMART_NO_SUBAGENTS` · `JIBE_SMART_NO_ORCHESTRATE` | Disable subagent delegation / orchestration independently. For bisecting a routing problem. |
| `JIBE_SMART_COMPLEX_THRESHOLD` · `JIBE_SMART_DEEP_MARGIN` · `JIBE_SMART_BIAS_CLAMP` | Router tuning: complexity cut-off, deep-work margin, and the clamp on learned bias. Defaults are measured; change them only with a measurement. |
| `JIBE_SMART_ROUTE_MAIN` | On by default. `0` stops routing the main turn by complexity: every turn runs on the Strategic model and only its *effort* changes. |
| `JIBE_SMART_MAIN_FLOOR` | The cheapest role the main turn may be routed to: `utility` (default — the full ladder), `implementation` (never cheaper than the mid model), or `strategic` (never route down; equivalent to `JIBE_SMART_ROUTE_MAIN=0`). Raise it if simple turns are being answered too thinly. |

## Context window

jibe finds a model's context window in three places, most specific first:
**your override**, what the provider **advertised**, and what the **model id**
implies. If none of them knows, it uses 200k.

Most setups need nothing here, because the `/v1/models` listing is read for `model_info.max_input_tokens` (LiteLLM),
`context_length` and `top_provider.context_length` (OpenRouter),
`max_model_len` (vLLM), and `n_ctx` (llama.cpp). Where a row advertises both
a catalog window and the serving endpoint's, the **serving** one wins, since it
is the one that rejects an over-long prompt.

Some gateways report no window at all (OpenAI's own `/v1/models` has only
`{id, object, created, owned_by}`). Then the picker shows `auto` and the turn
uses the default. For that case:

> | Variable | Effect |
> |---|---|
> | `JIBE_MAX_CONTEXT_TOKENS` | The window to assume when nothing else knows one. Spelled to mirror Claude Code's `CLAUDE_CODE_MAX_CONTEXT_TOKENS`, so it is guessable if you have hit this before. |

It is checked **last**, after the catalog, the probe and the model id. It is
global, so it only applies when nothing better is known. In practice you need
it only for a private gateway serving a model id no catalog lists.

## Tools & MCP

| Variable | Effect |
|----------|--------|
| `JIBE_MCP_CONFIG` | Path to the MCP server config. Otherwise `~/.jibe` then `./.jibe`. |
| `JIBE_MCP_ALLOW_PROJECT` | Allow a project-local `.jibe/mcp.json` to add servers. Off by default — a repo you clone should not silently gain tool servers. |
| `JIBE_MCP_TIMEOUT_MS` · `JIBE_MCP_CONNECT_TIMEOUT_MS` | Per-call and initial-connect timeouts for MCP servers. |
| `JIBE_MCP_TOOL_BUDGET` | Most tools (built-in plus plugin) one request loads. Past it, plugin tools load on demand through `tool_search`; none are hidden. Default is the provider's limit: 128 on OpenAI-style providers, none on Anthropic. `0` removes the cap; bad values keep the default. |
| `JIBE_WIRE_TOOL_PROFILE` | `none`, `draft`, `refine`, `build`, `core` or `full`: how the built-in tools ride every request (TUI, `jibe run`, subagents), for this session. Never saved; the Wire tools rows are locked while it is set. `auto` or unset pins nothing. `JIBE_TOOL_PROFILE` is the old name and still works, and `lean` reads as `core`. See [Wire tools](tools.md#wire-tools-loaded-on-demand-or-off). |
| `JIBE_PREFILL_PROFILE` | `none`, `chat`, `draft`, `refine`, `build`, `local` or `full` (`jibe`, the old name, still works): what each TUI turn sends before your prompt, for this run only. Never saved; Settings → Prefill is locked while it is set. Any other value pins nothing: the saved profile applies, and the Prefill pane names the bad value. |
| `JIBE_MCP_CLIENT_ID` | OAuth client id for MCP servers that require one. |
| `JIBE_SUBAGENT_MAX_SECONDS` | Time limit in seconds for one `task` subagent run. Default 900 (15 min); values outside 1–86399 keep the default. It catches a backend that keeps a stream open without finishing. When time runs out, the subagent reports what it has, marked incomplete. For `jibe run`, `--timeout` overrides it. |
| `JIBE_NO_HOOKS` | Disable all lifecycle hooks for this run. |
| `JIBE_HOOK_EVENT` · `JIBE_HOOK_TOOL` · `JIBE_HOOK_PAYLOAD_FILE` · `JIBE_PROJECT_DIR` · `CLAUDE_PROJECT_DIR` | **Set by jibe for your hook**, not by you: the event name, the tool name, a file holding the JSON payload (also sent on stdin), and the project folder. See **[Hooks](hooks.md)**. |

## Security & storage

| Variable | Effect |
|----------|--------|
| `JIBE_HOME` | Root for all jibe state (credentials, threads, settings, logs). Default `~/.jibe`. Point it at a scratch dir to sandbox a session. |
| `JIBE_THREADS_DIR` | Conversation history. Default `<root>/threads`. Kept 0700. |
| `JIBE_CREDENTIALS_DIR` | Sign-ins and API keys. Default `<root>/credentials`. Kept 0700. |
| `JIBE_STATE_DIR` | Approval hashes for project MCP servers, hooks and skills. Default `<root>/state`. |
| `JIBE_CACHE_DIR` | Refetchable data such as the model catalog. Default `<root>/cache`. Safe to delete. |
| `JIBE_LOGS_DIR` | Diagnostic logs. Default `<root>/logs`. |
| `JIBE_PROJECT_DIR` | The per-project root. Default `<project>/.jibe`. Each project gets its own subfolder under it. |
| `JIBE_THREADS_KEEP_DAYS` | Delete threads idle this many days, once a day. Unset keeps everything. |
| `JIBE_ENCRYPT_PASSPHRASE` / `JIBE_PASSPHRASE` | Passphrase for the encrypted credential store — for headless machines where no prompt is possible. |
| `JIBE_KDF` | Key-derivation parameters for the credential store. Change only if you know why. |
| `JIBE_TLS_PINS` | Pin TLS certificates for provider hosts. |
| `JIBE_INSECURE` | **Disable TLS verification.** For debugging a proxy with a self-signed cert. Never leave it set. |
| `JIBE_SOCKS_PROXY` | Route provider traffic through a SOCKS proxy. See **[Proxies](proxies.md)**. |
| `SSL_CERT_FILE` · `SSL_CERT_DIR` · `CURL_CA_BUNDLE` | Standard OpenSSL root-store overrides. |
| `JIBE_NO_UPDATE_CHECK` | No background network fetches (the models.dev catalog). |

### Keeping config local and bulk elsewhere

`JIBE_HOME` moves everything. The per-directory variables move one thing
each, usually the parts that grow:

```sh
export JIBE_THREADS_DIR=/mnt/data/jibe/threads
export JIBE_LOGS_DIR=/mnt/data/jibe/logs
```

Use `jibe config move threads /mnt/data/jibe/threads` to bring
existing data along; it prints the export line to add.

See [Storage](storage.md) for every file and how long it stays.

Details worth knowing:

- A **relative** value is resolved against the root, not your current
  directory — `JIBE_LOGS_DIR=logs2` always means `~/.jibe/logs2`.
- An **empty** value counts as unset, so an exported-but-blank variable
  relocates nothing.
- If a directory **can't be created** (unmounted drive, a file in the way),
  jibe prints one warning and falls back to the default rather than losing
  the data silently.
- An overridden threads directory is forced to `0700`, because conversation
  history is as sensitive as the credentials it used to sit beside.

Symlinking the subdirectories works too, and predates these variables:
`ln -s /mnt/data/jibe-logs ~/.jibe/logs`.

## Interface

| Variable | Effect |
|----------|--------|
| `JIBE_GRID` | Grid-protocol rendering for cooperating hosts. `=0` opts out. (`JIBE_EMACS_GRID` is the legacy name.) |
| `JIBE_EDITOR` | The editor [[Ctrl+E]] opens the prompt in, as a shell command (`nvim`, `code --wait`). A GUI editor needs its wait flag (`code --wait`, `subl -w`, `zed --wait`, `mate -w`, `open -W -n -t`); without it the editor returns at once and the edit is lost. Wins over `EDITOR`; with neither set, [[Ctrl+E]] says so. |
| `JIBE_HOST` | Declare the cooperating host explicitly rather than autodetecting. |
| `JIBE_PAINTED_CARET` | `=1` draws the caret manually — for terminals with broken cursor-visibility handling. |
| `JIBE_REVEAL` | Master switch for the streaming reveal effect. **On by default**; `0`/`false`/`off`/`no` turns it off, anything else forces it on. Set it to `0` if your terminal/multiplexer combination ghosts the live tail. |
| `JIBE_REVEAL_TYPEWRITER` | The typewriter clip alone — text arriving character-by-character. ANDed with `JIBE_REVEAL`; same default and same truthiness rule. |
| `JIBE_REVEAL_DECORATE` | The decorative overlay on the revealing tail alone. ANDed with `JIBE_REVEAL`; same default and same truthiness rule. |
| `JIBE_NO_REVEAL_GLIDE` | `=1` disables the bounded **end-of-turn glide** (the visible catch-up when a turn finishes) and restores the immediate finish. Not the reveal animation itself — that's `JIBE_REVEAL`. The glide needs synchronized-output support; it runs over SSH too. |
| `JIBE_REPLAY_ROWS` | Rows of history redrawn into scrollback on open and resize, overriding Appearance → **Scrollback**. `0` turns the redraw off. |
| `JIBE_FROZEN_COLLAPSE` | `=1` opts **in** to collapsing frozen turns. Off by default. |
| `JIBE_NO_TRANSFORMS` | Disable output transforms. |

## Development & testing

Not for normal use. Listed so a reader of the source isn't left guessing.

| Variable | Effect |
|----------|--------|
| `JIBE_STRICT_TEST_ROOT` · `JIBE_TEST_FAKE_PASSWD_HOME` | Test-harness isolation: enforce a sandboxed user root and fake the passwd home lookup. |
| `JIBE_UNDER_TEST` | Set by the test mains before anything renders: arms the user-root tripwire so a test can never touch the real `~/.jibe`. |

## Variables jibe *reads* from your environment

Standard variables consulted for platform behaviour, listed for completeness:
`HOME` / `USERPROFILE` / `HOMEDRIVE` + `HOMEPATH` · `XDG_CONFIG_HOME` ·
`APPDATA` · `PATH` · `USER` / `USERNAME` · `SUDO_USER` · `HOSTNAME` ·
`COLUMNS` / `LINES` · `DISPLAY` / `WAYLAND_DISPLAY` / `XDG_SESSION_TYPE` ·
`SSH_CONNECTION` / `SSH_CLIENT` / `SSH_TTY` / `SSH_AUTH_SOCK` ·
`MOSH_CONNECTION` / `MOSH_KEY` / `MOSH_SERVER_PID` · `INSIDE_EMACS`.

Other tools' locations, so their files are found where they are:

| Variable | Used for |
|----------|----------|
| `CODEX_HOME` | Where Codex keeps `config.toml`, read by `jibe mcp import --from codex`. Default `~/.codex`. |
| `CLAUDE_CONFIG_DIR` | Where Claude Code keeps its sessions (`projects/`) and personal `CLAUDE.md`. Default `~/.claude`. |
