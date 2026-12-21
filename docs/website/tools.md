---
title: Tool Overview
description: The full set of tools jibe can call, and how they render.
nav_section: Tools
nav_order: 10
slug: tools
---

This page lists every tool the model can call. Each tool has its own display: diffs show as diffs with a line-number gutter, file reads keep their true line numbers, and shell commands show their exit codes. Searching and listing go through `shell`, with the programs jibe finds installed (see [Search through the shell](#search-through-the-shell)). Calls to tools from older jibe versions in saved threads show as plain cards.

| Tool | Effect class | What it does |
|---|---|---|
| `read` | Read | Read a text file, numbered line by line. Without a range it returns the whole file, up to 2000 lines or 60 KB, and says where to continue. A file over 32 KB returns an outline of its definitions instead, for C, C++, Python, Rust, Go, TypeScript, JavaScript and Lua. `start_line` / `end_line` read a part; `symbol="name"` reads one definition, body included. Files over 16 MiB are read by range only. Binary files are refused; bytes that aren't UTF-8 are shown as U+FFFD with a note. Images (PNG, JPEG, GIF or WebP, up to 8 MiB, detected by content) are attached for a vision model; if the provider refuses, jibe drops the image and retries the turn. |
| `write` | Write | Create a file or replace all of its content, with an atomic write; missing folders are created. Replacing a file is refused unless this conversation has already seen its current content (read it or wrote it); the refusal shows the file's first lines. |
| `edit` | Write | Replace text in an existing file and show the diff. Each item in `edits` replaces `old_text` with `new_text`; `old_text` must match exactly, indentation included, and occur once unless `replace_all` is set. All edits are written or none: a miss names the failing edit and shows the file's closest lines. An `old_text` copied with `read`'s line numbers matches without them. A note says when the file changed since the conversation last saw it. CRLF, a UTF-8 BOM and the final newline are kept. |
| `shell` | Shell | Run a shell command in the sandbox, from the project root or `cd`. A command still running when `timeout` (default 120 s, max 600 s) fires keeps running as a job; `background` starts one at once (8 running at most), and `stop` ends a job or reports how it ended. A job belongs to the conversation that started it and is stopped when that conversation's `jibe run` ends. The complete output goes to a file under `~/.jibe/cache/shell/`; the result shows its start and end with the file's path when it is too long, and one status line (`[exit 2, 12 s]`). Children get a non-interactive environment (no pager, colour or prompts). A few commands are refused before they run: recursive deletes of `/`, home or the working directory, `mkfs`, `dd` onto a device, power off or reboot, `git push --force`, fork bombs and downloads piped into a shell. |
| `web_fetch` | Network | Fetch a URL as readable text. Every redirect is checked against private and metadata addresses, and credentials are dropped on a cross-origin redirect. Legacy charsets are decoded. Long pages come in chunks (`max_chars`, `start_char`), and repeat fetches in the same session come from a cache. A page that needs JavaScript is flagged; rendering it through r.jina.ai is opt-in (`render:"jina"`) and refused for URLs carrying tokens or internal hosts. |
| `web_search` | Network | Search the web and return snippets. `allowed_domains` / `blocked_domains` filter results (subdomains included). In `Ctrl+K → Settings → Web Search` you pick which services answer (free ones need no account; others take an API key, stored encrypted), the result count (auto, on or off), and sites to exclude. See [details](configuration.md#web-search). |
| `question` | Pure | Ask you up to four multiple-choice questions when a request is ambiguous or a decision is yours, and wait for the answers. The card starts on the model's suggestion (★). ↑↓ and Enter or a digit to pick, Space to tick where several are allowed, or type your own answer in the message box under the card and press Enter. With several questions, Tab / Shift+Tab move between them and a Review page shows every answer before Enter sends them. Esc stops the turn, like it does mid-reply, so you can answer in your own message. Only in the interactive app (not `jibe run`). Turn it off in `Ctrl+K → Settings → Ask clarifying questions`; the model then decides on its own or asks in plain text. |
| `skill` | Read | Load a skill's full instructions from `.jibe/skills/`. |

The model also keeps notes for later sessions in `.jibe/MEMORY.md` with `read`, `edit` and `write`; see [Auto memory](configuration.md#auto-memory).

## Search through the shell

jibe has no search tool of its own. At startup it checks `/usr/bin` for these programs and describes the ones it finds in the system prompt, under `<toolbelt>`: `rg`, `ugrep`, `fd`, `bfs`, `tokei`, `ctags`, `ast-grep`, `sd`, `watchexec`, `jq`, `yq`, `mlr`, `sqlite3`, `difft`, `shellcheck`, `shfmt`, `hyperfine`, `pdftotext` and `pandoc`. None is required. Without `rg`, `ugrep`, `fd` and `bfs` the prompt describes `grep`, `find` and `git ls-files` instead. Install them with your distribution's package manager; a copy in `~/.local/bin` is usable but not described. The check runs once per start, so a newly installed program is described from the next one.

## Tools on the wire

Every request carries all of jibe's built-in tools, or none: `Ctrl+K → Settings → Prefill → Tools`. The `none` and `chat` Prefill profiles send none; every other profile sends them all. A tool that policy withholds (web search off, clarifying questions off, `question` in `jibe run`) is left out, and the prompt never names a tool the request does not carry.

### Names from other harnesses

Models often call tools by the names other agents use (Claude Code, opencode, Cline, SWE-agent), with those agents' argument names. jibe maps the common ones onto its own tools, so such a call runs instead of failing as unknown.

:::note
The **effect class** decides which permission profile runs the tool without asking. *Pure* and *Read* tools run on their own in **Ask** and **Write**. *Write*, *Shell* and *Network* depend on [your profile](profiles.md). **Minimal** asks for every class, reads included.
:::

## Compile-time enforcement

Each tool declares its effects at compile time. A `static_assert` checks them against the permission matrix, so a tool can't gain a side effect the policy doesn't cover. The build fails instead.

## Parallel & speculative execution

The effect classes also drive a scheduler that overlaps tool work:

- **Parallel batches.** When the model sends several tool calls in one turn, jibe runs the safe ones at the same time and waits only where calls conflict. Two reads and a web fetch all run at once. A `write` waits for anything touching the same path. A `shell` call waits for exclusive access. A wide batch is never unsafe, so the model is encouraged to send many calls at once.
- **Speculative reads.** A *Read* tool starts as soon as its arguments finish streaming, while the model is still writing the rest of the turn. Reads can't change what the model is saying, so this is always safe. Anything that writes, runs commands or uses the network waits for the end of the turn.

Neither changes the result, only when the work happens. Tool-heavy turns finish sooner.

## Extending the toolset

Three features add to the built-in tools:

- **[Slash commands](slash-commands.md)** are reusable prompts you run as `/name`.
- **[Hooks](hooks.md)** run your own shell commands around every tool call, to block or observe it.
