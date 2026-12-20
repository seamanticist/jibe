---
title: Tool Overview
description: The full set of tools jibe can call, and how they render.
nav_section: Tools
nav_order: 10
slug: tools
---

This page lists every tool the model can call. Each tool has its own display. Diffs show as diffs with a line-number gutter. Search results are grouped by file with their real line numbers. File reads keep their true line numbers. Shell commands and background processes show exit codes. Todos become checklists.

| Tool | Effect class | What it does |
|---|---|---|
| `read` | Read | Read a text file, numbered line by line. Without a range it returns the whole file, up to 2000 lines or 60 KB, and says where to continue. A file over 32 KB returns an outline of its definitions instead, for C, C++, Python, Rust, Go, TypeScript, JavaScript and Lua. `start_line` / `end_line` read a part; `symbol="name"` reads one definition, body included. Files over 16 MiB are read by range only. Binary files are refused; bytes that aren't UTF-8 are shown as U+FFFD with a note. Images (PNG, JPEG, GIF or WebP, up to 8 MiB, detected by content) are attached for a vision model; if the provider refuses, jibe drops the image and retries the turn. |
| `write` | Write | Create a file or replace all of its content, with an atomic write; missing folders are created. Replacing a file is refused unless this conversation has already seen its current content (read it or wrote it); the refusal shows the file's first lines. |
| `edit` | Write | Replace text in an existing file and show the diff. Each item in `edits` replaces `old_text` with `new_text`; `old_text` must match exactly, indentation included, and occur once unless `replace_all` is set. All edits are written or none: a miss names the failing edit and shows the file's closest lines. An `old_text` copied with `read`'s line numbers matches without them. A note says when the file changed since the conversation last saw it. CRLF, a UTF-8 BOM and the final newline are kept. |
| `apply_patch` | Write | Apply a unified diff to one file, or many files in one call: a `*** Begin Patch` envelope (Add / Update / Move / Delete File) or a multi-file `--- a/x` / `+++ b/x` diff. Everything is checked in memory first and written all-or-nothing; a failed write rolls back the files already written. Honours `\ No newline at end of file`. |
| `replace` | Write | Find and replace text (literal or regex) across files under a glob. Previews first. |
| `rewrite_structural` | Write | Replace a code shape (same patterns as `search_structural`) across files. Previews first. |
| `move` | Write | Move or rename a file or folder without a shell. |
| `remove` | Write | Delete a file or folder. Folders need an explicit `recursive` flag. A path that is already gone counts as done. |
| `shell` | Shell | Run a shell command in the sandbox, from the project root or `cd`. A command still running when `timeout` (default 120 s, max 600 s) fires keeps running as a job; `background` starts one at once (8 running at most), and `stop` ends a job or reports how it ended. A job belongs to the conversation that started it and is stopped when that conversation's run, subagent or ACP session ends. The complete output goes to a file under `~/.jibe/cache/shell/`; the result shows its start and end with the file's path when it is too long, and one status line (`[exit 2, 12 s]`). Children get a non-interactive environment (no pager, colour or prompts). A few commands are refused before they run: recursive deletes of `/`, home or the working directory, `mkfs`, `dd` onto a device, power off or reboot, `git push --force`, fork bombs and downloads piped into a shell. |
| `grep` | Read | Regex search across files, shown as a table per file. Uses ripgrep when installed. Skips generated trees (`build*`, `_deps`, `node_modules`, `vendor`, `.git`, …). Smart case: an all-lowercase pattern ignores case, an uppercase letter makes it exact (`case_sensitive` overrides). `word=true` matches whole words only. `context:"block"` returns the whole enclosing function. |
| `glob` | Read | Find files by glob pattern. |
| `list_dir` | Read | List a folder with type, size and name. |
| `read_filter` | Read | Read a file but keep only lines that match a pattern, plus context. |
| `extract` | Read | Pull the matched values of a pattern out of files (like `rg -o`). |
| `aggregate` | Read | Count or group a pattern's matches by file, match or capture group. |
| `json_query` | Read | Run a jq program over a JSON file: paths, `select`/`map`, `..`, `//`, `reduce`, regex, `@csv` and the rest, with about 110 builtins. Checked query by query against jq 1.8 (no `def`, dates or `$ENV`). Key order is kept, step and size budgets stop runaway queries, and an all-`null` result points out the likely typo'd key. |
| `outline` | Read | Show a file's definitions as a tree, without bodies. |
| `repo_map` | Read | A size-limited, PageRank-ranked map of the codebase: top files with their definitions. `focus` re-centres it. Stops at nested repos and never leaves the workspace. Call it first in a large or unfamiliar repo. |
| `find_definition` | Read | Find where a symbol is defined. For uses, use `grep` with `word=true`. |
| `search_structural` | Read | Search by code shape, not text. Never matches inside comments or strings. `$X` matches one node (an atom or a balanced `(…)`/`[…]`/`{…}` group); `$$$X` matches many. Examples: `foo($$$)`, `if ($$$C) return $X;`, `catch ($$$) {}`, `$X = $X`. No tree-sitter needed. |
| `web_fetch` | Network | Fetch a URL as readable text. Every redirect is checked against private and metadata addresses, and credentials are dropped on a cross-origin redirect. Legacy charsets are decoded. Long pages come in chunks (`max_chars`, `start_char`), and repeat fetches in the same session come from a cache. A page that needs JavaScript is flagged; rendering it through r.jina.ai is opt-in (`render:"jina"`) and refused for URLs carrying tokens or internal hosts. |
| `web_search` | Network | Search the web and return snippets. `allowed_domains` / `blocked_domains` filter results (subdomains included). In `Ctrl+K → Settings → Web Search` you pick which services answer (free ones need no account; others take an API key, stored encrypted), the result count (auto, on or off), and sites to exclude. See [details](configuration.md#web-search). |
| `todo` | Pure | Keep a session todo list, shown as a checklist. |
| `question` | Pure | Ask you up to four multiple-choice questions when a request is ambiguous or a decision is yours, and wait for the answers. The card starts on the model's suggestion (★). ↑↓ and Enter or a digit to pick, Space to tick where several are allowed, or type your own answer in the message box under the card and press Enter. With several questions, Tab / Shift+Tab move between them and a Review page shows every answer before Enter sends them. Esc stops the turn, like it does mid-reply, so you can answer in your own message. Only in the interactive app (not `jibe run`, ACP or subagents). Turn it off in `Ctrl+K → Settings → Ask clarifying questions`; the model then decides on its own or asks in plain text. |
| `diagnostics` | Shell | Run the project's build or lint and report errors and warnings. |
| `test` | Shell | Run focused tests (CTest, Cargo, Go, npm or Make, auto-detected) with pass/fail results. |
| `skill` | Read | Load a skill's full instructions from `.jibe/skills/`. |
| `task` | Shell | Start a subagent (explorer, reviewer, tester, coder or general) with its own context. It returns one short report. Read-only roles (explorer, reviewer) use the cheapest capable model; the others use the parent's model. Settings → Subagents (or a `model:` line in the agent file) picks a model per type. Every report says whether the job is complete and carries a `session_id`, so a partial run can be continued. Agents defined inside a project are read-only until you trust the file, and even then get only the tools they list. |
| `git_status` | Read | Show the branch, staged and unstaged changes, and untracked files. |
| `git_diff` | Read | Show a diff (unstaged, staged or a ref range). |
| `git_log` | Read | Show commit history. |
| `git_show` | Read | Show a commit, or a file as it was at a revision. |
| `git_blame` | Read | Show which commit, author and date last changed each line. |
| `git_commit` | Write | Stage files and commit. |
| `git_branch` | Write | List, create, switch or delete branches. |
| `git_stash` | Write | Shelve or restore uncommitted work. |
| `git_rebase` | Write | Rebase onto a ref, or continue, skip or abort a rebase. |
| `git_cherry_pick` | Write | Apply existing commits onto HEAD. |
| `remember` / `forget` | Write | Save or remove facts that last across sessions. Near-duplicates are merged, but a negation ("never" vs "always") keeps them apart. `forget` matches text case-insensitively and can be limited to one `scope`. |
| `wipe_memory` | Write | Clear every remembered fact in a scope. Asks for confirmation. |
| `tool_search` | Pure | Find and load the built-in tools you set to on demand. Only present when some load on demand. A found tool stays loaded for the conversation. |

## Wire tools: loaded, on demand or off

Every loaded tool's description and schema is sent with every request. The full built-in set costs about 14,000 tokens before the model reads a word, and small models pick tools worse the more they are offered ([RAG-MCP](https://arxiv.org/abs/2505.03275), [Less-is-More](https://arxiv.org/abs/2411.15399)). So each built-in tool is in one of three states:

| State | On the wire |
|---|---|
| **loaded** | its schema, on every request |
| **on demand** | only its name, in `tool_search`'s list; the model loads it with `select:<name>` and it stays loaded for the conversation |
| **off** | nothing; the model can't reach it |

On demand keeps every capability for a few hundred tokens: `tool_search`'s schema and the names it lists. A **wire tools profile** sets every row at once:

| Profile | Loaded | The rest |
|---|---|---|
| **none** | nothing | off |
| **draft** | the core tools and file operations | on demand |
| **refine** | + code intelligence, refactor, verify, plan | on demand |
| **build** | + git, processes, project docs | on demand |
| **core** | the eight core tools (`read`, `write`, `edit`, `apply_patch`, `shell`, `grep`, `glob`, `list_dir`) | on demand |
| **full** (default) | every built-in tool | - |

The profile is never saved: it is whatever the rows add up to, and "custom" once you change one. Each Prefill profile carries its wire tools: `local` carries **core**, `chat` carries **none**.

Change it in `Ctrl+K → Settings → Wire Tools`, or `Settings → Prefill → Wire tools`: both open the same rows. For a session, `JIBE_WIRE_TOOL_PROFILE=none|draft|refine|build|core|full` pins it everywhere (`JIBE_TOOL_PROFILE` and `lean` still work).

`jibe run`, ACP and subagents have no Prefill pane. Unless the variable pins a profile, they use **core** when the model runs on a server you run (llama.cpp, Ollama, vLLM, LM Studio on this machine or your LAN), when the model's id says it is 32B parameters or smaller, when jibe already knows it as weak at tool use, or when the context window is 64k or less; **full** otherwise.

### Names from other harnesses

Models often call tools by the names other agents use (Claude Code, opencode, Cline, SWE-agent), with those agents' argument names. jibe maps the common ones onto its own tools, so such a call runs instead of failing as unknown.

:::note
The **effect class** decides which permission profile runs the tool without asking. *Pure* and *Read* tools run on their own in **Ask** and **Write**. *Write*, *Shell* and *Network* depend on [your profile](profiles.md). **Minimal** asks for every class, reads included.
:::

## Compile-time enforcement

Each tool declares its effects at compile time. A `static_assert` checks them against the permission matrix, so a tool can't gain a side effect the policy doesn't cover. The build fails instead.

## Parallel & speculative execution

The effect classes also drive a scheduler that overlaps tool work:

- **Parallel batches.** When the model sends several tool calls in one turn, jibe runs the safe ones at the same time and waits only where calls conflict. Two reads, a grep and a web fetch all run at once. A `write` waits for anything touching the same path. A `shell` call waits for exclusive access. A wide batch is never unsafe, so the model is encouraged to send many calls at once.
- **Speculative reads.** A *Read* tool starts as soon as its arguments finish streaming, while the model is still writing the rest of the turn. Reads can't change what the model is saying, so this is always safe. Anything that writes, runs commands or uses the network waits for the end of the turn.

Neither changes the result, only when the work happens. Tool-heavy turns finish sooner.

## Extending the toolset

Three features add to the built-in tools:

- **[Subagents](subagents.md)** hand a self-contained task to a separate agent with its own context window, through the `task` tool.
- **[Slash commands](slash-commands.md)** are reusable prompts you run as `/name`.
- **[Hooks](hooks.md)** run your own shell commands around every tool call, to block or observe it.
