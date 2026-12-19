---
title: Configuration
description: Environment variables and on-disk paths jibe reads.
nav_section: User Manual
nav_order: 50
slug: configuration
---

This page lists the settings jibe reads: the settings file, environment variables, folders, and the guidance files (CLAUDE.md, AGENTS.md) it adds to the prompt. Most people never edit a file by hand; the in-app pickers save your choices for you.

## Settings file

Your settings live in `~/.jibe/settings.json` (under `$JIBE_HOME` if you set it). jibe writes it whenever you change something in the app, so the next launch picks up where you left off. Most of them are in [[Ctrl+K]] → [Settings](clip:settings), one searchable list. The settings people change most, and where to change them:

| Setting | Change it with |
|---|---|
| Provider and model (`--provider`, `-m`/`--model`) | [[Ctrl+P]] / [[Ctrl+/]] |
| Reasoning effort, favourite models | the model picker ([[Ctrl+/]]) |
| Permission profile | [[S-Tab]] |
| Compaction depth | [[Ctrl+K]] → *Compaction depth* (see [Providers](providers.md#1m-context-models) for when to raise it on a 1M-context model) |
| Appearance (theme, colours, density, shape, thinking animation…) | [[Ctrl+K]] → **Appearance** ([details](interface.md#appearance), [every animation](interface.md#thinking-animation)) |
| Smart Mode toggles | [[Ctrl+S]] |
| Wire tools (loaded, on demand or off, per built-in tool; saved with `"prefill"`) | [[Ctrl+K]] → Settings → Wire Tools, or `JIBE_WIRE_TOOL_PROFILE` for a session ([details](tools.md#wire-tools-loaded-on-demand-or-off)) |
| Web search (`"web_search"`) | [[Ctrl+K]] → Settings → Web Search ([below](#web-search)) |
| Prefill (`"prefill"`: none, chat, draft, refine, build, local, full, or a custom mix) | Settings → **Prefill**: what each TUI turn sends before your prompt, with its token cost. `JIBE_PREFILL_PROFILE` pins a profile for one run and locks the pane. The prompt never names a tool the turn cannot use: a row says "shorter" when a sentence about a tool you turned off is reworded, and "not sent" when the block needs it. A custom identity is `~/.jibe/IDENTITY.md`, used once approved in the pane. With a model on a server you run (Ollama, a LAN custom host) and any profile but `local`, jibe says once per model switch that `local` usually performs best; it never changes the setting. Ollama `-cloud` models are not counted as local |
| Automatic thread names (`"auto_title"`) | Settings → **Chat names** |

To use a different project folder without `cd`, see [Choosing a workspace](#choosing-a-workspace).

## Environment variables

The most commonly used ones are below. For the **complete** list — every
variable jibe reads, grouped by subsystem — see
**[Environment variables](environment.md)**.

| Variable | Effect |
|---|---|
| `ANTHROPIC_API_KEY` | Claude API key used when no -k flag is passed. Second-highest priority in credential resolution. |
| `CLAUDE_CODE_OAUTH_TOKEN` | OAuth token from the env (reuses Claude Code's token) — below API key but above on-disk creds. No refresh token. |
| `OPENAI_API_KEY` | Key for a custom OpenAI-compatible host, and the fallback key for every other OpenAI-compatible provider. |
| `GROQ_API_KEY / OPENROUTER_API_KEY / TOGETHER_API_KEY / CEREBRAS_API_KEY / DEEPSEEK_API_KEY / GEMINI_API_KEY / XAI_API_KEY / MISTRAL_API_KEY / FIREWORKS_API_KEY` | Provider-specific keys, checked before `OPENAI_API_KEY` for that provider. Gemini also accepts `GOOGLE_API_KEY`. Kimi signs in from the app, not with a key. Ollama needs none. |
| `JIBE_SOCKS_PROXY` | Route all TCP through this SOCKS5 proxy host:port. |
| `JIBE_API_HOST` | Override the API host (host[:port]) — dial a different upstream, keeping normal TLS chain verification (and any `JIBE_TLS_PINS` you set). |
| `JIBE_OAUTH_HOST` | Override the OAuth host (host[:port]). |
| `JIBE_INSECURE` | Set to 1 to skip TLS peer verification. Last-resort only — never ship it. |
| `JIBE_TLS_PINS` | Opt-in public-key pinning: comma-separated base64 SHA-256 SPKI hashes; the handshake fails closed if the leaf cert's key matches none. Off by default. Include a backup pin so cert rotation can't lock you out. |
| `JIBE_ENCRYPT_PASSPHRASE` | Set to 1 to encrypt the credentials file at rest with a passphrase (prompted on the tty, echo off). Sealed with AES-256-GCM under an Argon2id (or scrypt) key. |
| `JIBE_PASSPHRASE` | Supply the at-rest encryption passphrase non-interactively (CI/scripts) instead of the tty prompt. |
| `JIBE_KDF` | Set to `scrypt` to force the portable scrypt KDF instead of the default Argon2id for at-rest encryption. |
| `JIBE_MCP_CONFIG` | Explicit path to an mcp.json, overriding the project/user lookup. |
| `JIBE_MCP_ALLOW_PROJECT` | Blanket-trust a project-local .jibe/mcp.json so its stdio servers connect (gated off by default). Alternative to per-file [content-hash approval](plugin-trust.md). |
| `BM25_USE_STEMMER / BM25_HEADING_BOOST` | Lexical tuning. Porter stemming ("run/runs/running" match) is **on by default**; set `BM25_USE_STEMMER=0` to disable (e.g. a code-symbol corpus). `BM25_HEADING_BOOST` (default 3) is how many times a chunk's heading breadcrumb is folded into its BM25 tokens — heading matches out-score body matches; 1 disables the boost. |
| `JIBE_LOG` | **The** diagnostic knob — one log, every subsystem. RUST_LOG-style filter: `trace`, `debug`, `wire=trace`, `warn,auth=debug`, `off`. Channels: `wire` (raw request/response bytes, untruncated, tagged by dialect), `auth`, `persist`, `tool`, `ui`, `mcp`, `smart`, `net`, `model`, `perf`, `general`. **Release builds keep warnings + errors by default** (~2 lines per healthy session), so `jibe diagnostics` produces a useful bug report with no setup; debug builds capture everything. When a model "ignores tools", sends empty tool arguments, or a turn fails in a way that looks like model quality, `JIBE_LOG=wire=trace` shows the actual bytes instead of leaving you to guess. The file holds your conversation (prompts, file contents, tool results); request headers are not logged, so API keys stay out of it. See **[Logging & diagnostics](logging.md)**. |
| `JIBE_LOG_BODIES` | Include payloads (wire bodies, tool args) in the log. Off by default; these carry user data. The log destination is the `--log-file` flag, not a variable. |
| `JIBE_SMART_MODE` | Session pin for the Smart Mode master switch: `1` forces on, `0` forces off, for that process only. Never persisted (safe for CI / benchmarks). Unset = your saved setting governs. |
| `JIBE_SMART_NO_INTERNAL` | Escape hatch: keep engine-internal calls (compaction summary, thread title) on the main model instead of the Utility slot. For bisecting a routing bug — Smart Mode's three behaviours are otherwise one switch. |
| `JIBE_SMART_NO_ORCHESTRATE` | Escape hatch: run the main turn on the selected model instead of the Strategic slot, and drop the delegation directive. |
| `JIBE_SMART_NO_SUBAGENTS` | Escape hatch: resolve each `task` worker's model with the tier auto-router instead of by its role. |
| `JIBE_NO_TRANSFORMS` | Set to 1 to drop the transform/aggregate/structured-data tool family (`extract`, `aggregate`, `replace`, `read_filter`, `json_query`) — trims ~5 KB of tool schema off every request for a minimal or latency-sensitive profile, **without** losing `grep`/`read`/`edit`. On (family present) by default. |
| `JIBE_TRACE_TOOLS` | Older spelling of `jibe run --events jsonl`; `=1` selects the same stream. Prefer the flag — it appears in `--help`. Emits JSON lines to **stderr** (turns, reasoning, answer text and one per tool call), so the stdout answer stays clean and a harness can capture both. See [jibe run](cli.md#jibe-run). |
| `SSL_CERT_FILE / SSL_CERT_DIR / CURL_CA_BUNDLE` | Override the TLS root store jibe trusts (standard OpenSSL vars). |

### Smart Mode tuning

Which Smart Mode features run is set in the [[Ctrl+S]] overlay and saved to `settings.json`. The variables below are advanced number knobs. Each is clamped to a safe range, and unset means the default. Other internals (hash space, storage thresholds, classifier weights) are fixed on purpose, because changing them would break stored learning.

| Variable | Meaning |
|----------|---------|
| `JIBE_SMART_COMPLEX_THRESHOLD` | Feature-score at/above which a turn classifies as **Complex** (more reasoning, more cost). Lower ⇒ more turns escalate; higher ⇒ fewer. The Simple/Standard boundary tracks it. Default `3`; range 1–8. |
| `JIBE_SMART_DEEP_MARGIN` | How far *into* a tier (score margin) a turn must sit to earn the extra **continuous effort** step — a genuinely hard Complex turn reaches +2 immediately instead of waiting for the session bias to drift. Lower ⇒ eager; higher ⇒ stays close to the discrete tier. Default `3`; range 1–8. |
| `JIBE_SMART_BIAS_CLAMP` | Symmetric cap (±N steps) on the **session cascade bias** — how far this session's self-correction can drift effort from baseline. Default `2`; range 1–4. |

### Web search

`Ctrl+K → Settings → Web Search` edits these and saves them to `settings.json` under `"web_search"`. A variable wins over a saved value for that session only: it locks the matching row in the pane (naming the variable) and is never written to `settings.json`, so unsetting it restores what you saved.

| Variable | Meaning |
|----------|---------|
| `JIBE_WEB_SEARCH` | `auto` (default), `on`, or `off`. `auto` advertises `web_search` and leaves the result count to the model, as jibe did before the Web Search pane. `on` applies your `JIBE_WEB_SEARCH_COUNT` and `_MAX`. `off` removes `web_search` from every request, from the tool list `jibe mcp-serve` offers to other MCP clients, and refuses any call to it (a replayed thread, say). `0`/`false`/`no` mean `off`; `1`/`true`/`yes` mean `auto` (search available, the model picks the count). |
| `JIBE_WEB_SEARCH_COUNT` | Results when the model does not say how many. Applies only in `on`. Default `10`; range 1–20. |
| `JIBE_WEB_SEARCH_MAX` | Most results the model may ask for in one search; a larger request is clamped, and `0` or a negative count becomes `1`. Applies only in `on`. Default `20`; range 1–50. A search returns at most one result page from the service that answers, and each service caps it: 10 on Serply, 20 on Brave, Tavily, Serper and Perplexity, 30 on DuckDuckGo, 100 on Firecrawl and Exa. A larger request is cut to that cap. |
| `JIBE_WEB_SEARCH_EXCLUDE` | Domains never to return, space- or comma-separated (`pinterest.com w3schools.com`). Pasted URLs and `www.` are reduced to the host. Sent as `-site:` operators to Brave, DuckDuckGo, Serper and Serply, and as the service's own domain filter to Tavily, Firecrawl, Exa and Perplexity, so an excluded site never comes back and its slot goes to another result. Up to 20 sites go in the filter; any beyond that are added to the query as `-site:`. |
| `JIBE_WEB_SEARCH_PRIMARY`, `_SECONDARY`, `_FALLBACK` | Which service answers first, second and last; the first to succeed wins. A service id: `brave-free`, `ddg-free`, `tavily-free`, `firecrawl-free` (no account, card or key) or `brave-api`, `tavily-api`, `firecrawl-api`, `exa-api`, `serper-api`, `serply-api`, `perplexity-api` (need an API key). `_SECONDARY` and `_FALLBACK` also take `none`. Defaults: `brave-free`, `ddg-free`, `tavily-free`. |
| `JIBE_WEB_SEARCH_LANGUAGE` | `auto` (default) or a two-letter code (`en`, `de`, `ja`, ...) sent to the services that take one: Tavily, Brave API, Serper, Perplexity. The others ignore it. |
| `JIBE_WEB_SEARCH_KEY_<SERVICE>` | An API key, taken from the environment instead of the key store: `JIBE_WEB_SEARCH_KEY_EXA_API`, `_BRAVE_API`, `_TAVILY_API`, `_FIRECRAWL_API`, `_SERPER_API`, `_SERPLY_API`, `_PERPLEXITY_API`. Wins over a stored key and locks that row in the pane. Never written to disk. |

#### Choosing the services

The **Free** services need no account, card or key, but they are best effort: Brave Free and DuckDuckGo Free read a public results page, and Tavily Free and Firecrawl Free use the vendors' key-less tiers. Any of them can be blocked, rate-limited or withdrawn without notice. In particular, many networks are served a captcha by DuckDuckGo and Brave answers `429` after a burst of roughly ten searches. The report from a failed search names each service and why it did not answer (blocked, rate limited, quota used up, key refused, unreadable reply) rather than a bare error.

The **API key** services are the vendors' documented interfaces and do not depend on a page layout. Paste a key into the row under the slot that uses it and press Enter. It is stored encrypted in a machine-bound sealed file and is never written to `settings.json`; the row then reads `✓ key saved` and stays locked until *Remove key* forgets it. A key from `JIBE_WEB_SEARCH_KEY_<SERVICE>` reads `● key from` the variable and is locked for as long as it is set. A keyed service chosen with no key is reported as such in the search result and the next slot is tried.

Each service offers up to seven extra settings which appear under its slot, and none for a service that has none. Most are a list to pick from: freshness, region, safe search, spell correction, exact phrases, sort order, and so on. Two are typed: Brave API's *Goggle* takes the `https://` URL of a hosted Goggle (a rules file on GitHub, GitLab or a Gist, registered at [search.brave.com/goggles/create](https://search.brave.com/goggles/create)) that re-ranks Brave's results, and Firecrawl's *Location* takes a place such as `San Francisco,California,United States`. A typed value is saved when you leave the row, and only if it is one the service accepts; otherwise the row goes back to what was saved. Empty the row to clear it. Settings are saved per service in `settings.json` under `web_search.dials`, so a choice survives moving the service between slots. Some only take effect together with another: Tavily's *Country* applies with the General topic, its *Safe search* not with the fast depths, and *Language match* only when a language is set. Serply's *Country* defaults to United States: with no country, Serply answers from whichever region is free, and the results can change country from one search to the next.

Kagi, Mojeek and Linkup are not offered yet: their request and response formats could not be verified against documentation or a real reply.

## On-disk paths

jibe keeps everything in two places: `~/.jibe` for you, and
`<project>/.jibe` for each repo. `jibe config` shows the real paths and
sizes on your machine. The full map, with what every file is and how long it
stays, is in [Storage](storage.md).

```
~/.jibe/                       ($JIBE_HOME)
  settings.json  mcp.json  hooks.json  skills/  AGENTS.md   hand-edited config
  threads/     conversations, 0700           $JIBE_THREADS_DIR
  credentials/ sign-ins and keys, 0700       $JIBE_CREDENTIALS_DIR
  state/       approval hashes               $JIBE_STATE_DIR
  cache/       refetchable, safe to delete   $JIBE_CACHE_DIR
  logs/        rotates at 32 MB              $JIBE_LOGS_DIR
  memory.jsonl

<project>/.jibe/               ($JIBE_PROJECT_DIR)
  memory.jsonl  mcp.json  skills/
```

Every directory moves on its own with its variable. Storage is set by
environment only; nothing in the app changes it. Relative paths are relative
to the root, never your current folder. Empty means unset. If a folder can't
be made you get one warning and the default.

Threads are the only thing that grows without limit. To expire old ones:

```sh
export JIBE_THREADS_KEEP_DAYS=90
```

`jibe config move threads /mnt/big/threads` moves a folder's data and
prints the `export` line to add (refuses while jibe runs, verifies the
copy before removing anything).
`jibe config doctor` checks permissions and overrides.
`jibe config clean` lists files older versions left behind, and
`--yes` deletes them.

Credentials are sealed files under `credentials/`; `JIBE_ENCRYPT_PASSPHRASE`
adds a passphrase. See [Authentication](authentication.md).

A project `mcp.json` that starts processes only runs after you approve its
exact bytes ([Plugin Trust](plugin-trust.md)). Approvals live in your
`state/`, so a repo can't approve itself.

## Memory scope

A `remember`ed fact lives in one of two files: **project** (`<project>/.jibe/memory.jsonl`, this codebase only) or **user** (`~/.jibe/memory.jsonl`, every workspace). Project is the default — most facts you keep are about the repo in front of you.

jibe routes a fact **smartly** so a personal preference never bleeds into every repo. When you (or the model) don't pin a scope, it reads the fact text: a fact plainly about *you* — first-person “I prefer” / “my name is”, personal tooling — is auto-routed to **user** scope, and the reply notes `scope→user (reason)`. A fact about the codebase — a build command, a source path, “in this project we…” — stays **project**.

The correction is **one-directional and conservative**: it only ever nudges project→user (a personal fact escaping into shared project memory is the harm; the reverse is merely narrow), only when the signal is confident, and an explicit scope always wins. It's a deterministic guardrail on the model's judgment, not a second model call.

Both files are plain JSONL you can inspect or hand-edit. Project scope is only offered when the project directory is writable — under `--workspace /` (no containing project) everything falls back to user scope. The same underlying scope-resolution logic also drives skills, agents, and slash-command discovery (project shadows user, native `.jibe` shadows the `.agents`/`.claude` interop dirs).

## CLAUDE.md guidance

jibe appends up to three user-authored guidance files to the system prompt (each capped at 64 KiB, mtime-cached). The paths match Claude Code, so an existing setup works as-is:

- `~/.claude/CLAUDE.md` — user tier, every workspace (`$CLAUDE_CONFIG_DIR` if set). `~/CLAUDE.md` is still read when that file doesn't exist.
- `<project>/CLAUDE.md` and `<project>/.claude/CLAUDE.md` — project tier; when both exist they're joined, `./CLAUDE.md` first.
- `<project>/CLAUDE.local.md` — local tier (gitignore it for personal notes).

Moving over from Claude Code? [Coming from Claude Code](switching.md) covers your instructions, skills, MCP servers and past conversations in one place.

## AGENTS.md guidance

jibe also reads [AGENTS.md](https://agents.md), the cross-tool standard for agent guidance: build steps, test commands and code-style conventions.

jibe resolves AGENTS.md in three tiers (lowest precedence → highest):

### Global scope (~/.jibe/AGENTS.md)

Not part of the published spec (which is project-scoped only), but a pragmatic extension that other agent tools implement too. jibe checks two candidates in priority order — the first non-empty file wins:

1. `~/.jibe/AGENTS.md` — jibe-specific global guidance (highest priority).
2. `~/.agents/AGENTS.md` — shared global guidance for any agent tool.

When present, the content is injected as an `<agents-md-global>` block **before** the project-level block, so project guidance overrides global. Capped at 64 KiB.

### Project root (<project>/AGENTS.md)

Per the published spec, this is the primary file. jibe reads `<project>/AGENTS.md` (resolved from `--workspace`, not the raw process cwd). There is no local tier — that concern stays with CLAUDE.md. When present, the content is injected as an `<agents-md>` block in the system prompt, placed **before** the CLAUDE.md `<memory>` block, so standardized public project guidance lands first and personal/team memory layers on top. Capped at 64 KiB and mtime-cached (same pipeline as CLAUDE.md).

### Nested monorepo walk (nearest AGENTS.md)

The spec also describes nested files for monorepos: *"Place another AGENTS.md inside each package. Agents automatically read the nearest file in the directory tree, so the closest one takes precedence."* jibe implements this as an upward directory walk:

- When the agent's cwd (clamped inside the workspace via `project_root()`) is a subdirectory of `workspace_root`, jibe walks **upward** from the cwd toward the workspace root, looking for the closest `AGENTS.md` that is **not** the root file.
- The walk stops at the first file found (nearest wins) — it does not collect all files along the path. The nearest file's content is injected as an `<agents-md-package>` block, after the root block, so the model applies package-specific overrides where they conflict with root-level guidance.
- The walk never escapes the workspace boundary.
- If the nearest `AGENTS.md` is the same file as the root (same canonical path — e.g. the cwd is at the workspace root), no `<agents-md-package>` block is emitted (dedup).
- Capped at 64 KiB.

The walk starts from the agent's **cwd** (`project_root()`), not from the directory of a specific edited file — a TUI agent has a working directory, not a single "file being edited." In the common case (agent working inside a subpackage directory), the cwd and the relevant package directory coincide, so the nearest `AGENTS.md` is the package's own.

### Wire shape

When AGENTS.md files are present, jibe injects them as separate blocks in the system prompt (low → high precedence):

```
<agents-md-global>    ← ~/.jibe or ~/.agents AGENTS.md (optional)
<agents-md>           ← <workspace_root>/AGENTS.md (project root)
<agents-md-package>   ← nearest nested AGENTS.md (monorepo walk, optional)
```

All three tiers are elided when their content is missing or empty, so adding AGENTS.md is purely additive — workspaces without one see no change. Each file is capped at 64 KiB.

### Coexistence with CLAUDE.md

AGENTS.md is the cross-tool public standard (see the [list of tools](https://agents.md)), while CLAUDE.md remains jibe's personal/team memory hierarchy. A repo can ship AGENTS.md for cross-agent conventions and individual users can keep CLAUDE.md / CLAUDE.local.md for their own notes; both are injected, AGENTS.md first.

> **`AGENTS.md` is not the same as jibe's subagents.** Despite the similar name, `AGENTS.md` is a *document* — project guidance injected into the system prompt. It is unrelated to jibe's **subagents** (the delegate personas in `.jibe/agents/*.md` that the `task` tool spawns, shown in the command palette's *Subagents* entry). One is a project rulebook read into the prompt; the other defines *who* you can delegate to. AGENTS.md also does **not** apply to subagents — they run on a lean prompt that excludes both AGENTS.md and CLAUDE.md memory.

## Persisted settings

`--provider`, `-m`/`--model`, the reasoning effort tier, favourited models, your permission profile and your compaction depth are written to `~/.jibe/settings.json` whenever you change them in the app. You don't need to edit the file: the pickers ([[Ctrl+P]] / [[Ctrl+/]]) and [[S-Tab]] manage it. See [Settings file](#settings-file) for the full list of where each is changed.

## Choosing a workspace

By default the launch directory is the workspace. Override without `cd`:

```bash
jibe --workspace ~/code/other-project
jibe --workspace /          # opt out of the boundary entirely
```

## TLS trust store

jibe picks up the system trust store at startup. Behind a TLS-terminating corporate proxy, install the proxy's CA into the system store (`update-ca-certificates` / `update-ca-trust`). See [Corporate Proxies](proxies.md).

