---
title: Storage
description: Every file xibe writes, where it lives, how long it stays, and how to move it.
nav_section: Advanced
nav_order: 57
slug: storage
---

This page lists every file xibe writes, where it goes, how long it stays, and how to move it. Your settings are in `~/.xibe/settings.json` and your conversations in `~/.xibe/threads/`; move everything at once with `$XIBE_HOME`. Most settings are changed in the app, see [Configuration](/docs/configuration).

`xibe config` prints all of this for your machine, with real paths and sizes:

```run
xibe config
```

| command | what it does |
|---|---|
| `xibe config` | every folder, where it is, how big |
| `xibe config <name>` | one folder in detail: where it's read from, where it's written, how long things stay |
| `xibe config env` | every variable, and its current value |
| `xibe config move <dir> <path>` | move a folder and its data, safely (below) |
| `xibe config doctor` | check every folder is usable, secrets are private, no override is silently ignored |
| `xibe config clean` | list files older versions left behind; `--yes` deletes them |

## Two roots

xibe keeps its files in two places.

| root | follows | default | move it with |
|---|---|---|---|
| user root | you | `~/.xibe` | `$XIBE_HOME` |
| project root | the code | `<project>/.xibe` | `$XIBE_PROJECT_DIR` |

The **project** is the nearest folder above where you started xibe that
has a `.git`, `.xibe`, `.hg` or `.svn` in it. So `cd src && xibe` uses
the same project root as running it at the top of the repo. If there is no
marker, the start folder is the project. `/` is never one.

When `$XIBE_PROJECT_DIR` is set, every project gets its own subfolder
under it, named `<folder>-<hash>`, so two checkouts never share an index.

## What lives where

### User root, `~/.xibe` (0700)

| path | what | grows? | kept |
|---|---|---|---|
| `settings.json` | your settings | no | until you change them |
| `settings.json.lock` | lock so two instances don't clobber each other | no | always |
| `xibe.running.lock` | held shared by every running xibe, so `config move` can tell | no | always |
| `credentials/` (0700) | sign-ins and API keys: `credentials.json` (Claude), `accounts.json`, `provider-keys.json`, `embed_keys.json`, copilot/codex/kimi files, each 0600 | no | until you sign out |
| `threads/` (0700) | conversations: `<id>.jsonl` (the log), `<id>.ofs` (offsets), `<id>.meta.json`, `index.json` (picker cache), `<id>.transcript.md` (exports) | **yes** | until deleted, or `XIBE_THREADS_KEEP_DAYS` |
| `threads/blobs/` | images and big tool outputs, shared between threads by content hash | **yes** | swept daily once no thread uses them (24 h grace) |
| `memory.jsonl` | facts saved with `remember`, user scope | slowly | until forgotten |
| `state/` | approval hashes: `skills_approved.json`, `hooks_approved.json`, `mcp_approvals.json` | no | until revoked |
| `cache/` | `modelsdev.json` (model catalog), `update_check.json`, `copilot_model_support.json` | no | refetchable, safe to delete |
| `logs/` | `xibe.log`, `xibe.log.old`, `xibe-diagnostics.txt`, `xibe-flight.txt` | capped | log rotates at 32 MB, one old copy kept |
| `mcp.json`, `hooks.json` | your MCP servers and hooks | no | hand-edited |
| `skills/`, `agents/`, `commands/`, `AGENTS.md` | your skills, subagents, slash commands, global guidance | no | hand-edited |

### Project root, `<project>/.xibe`

It comes with a `.gitignore` of `*`, so none of it gets committed by
accident. Delete a line from it to start tracking something.

| path | what | kept |
|---|---|---|
| `cache/rag_code.<tag>.ragdb`, `cache/rag_docs.<tag>.ragdb` (+ `.meta.json`) | search indexes. `<tag>` names the embedder, so switching one never reads vectors from another | rebuildable. the newest 1 old variant is kept so switching back is cheap |
| `state/rag_feedback.tsv` | which search results helped, so ranking learns | until deleted |
| `memory.jsonl` | facts saved with `remember`, project scope | until forgotten |
| `mcp.json`, `skills/`, `agents/`, `commands/` | project config | committed by you if you want |

A project `mcp.json` starts processes, so it only runs after you approve its
exact bytes. The approval lives in the user `state/`, so a repo can never
approve itself.

### Read but never written

- `.agents/` and `.claude/` (project and user): skills, agents and commands
  in the shared markdown format. Same files, no conversion.
- `~/.claude.json`: only through `xibe mcp import --from claude`.
- `~/.claude/CLAUDE.md`, `.claude/CLAUDE.md`, `~/.codex/AGENTS.md`: read live as
  guidance, same as Claude Code and Codex read them.
- `~/.codex/config.toml`: only through `xibe mcp import --from codex`.
- `~/.codex/sessions/` and `~/.claude/projects/` (or `$CODEX_HOME`, `$CLAUDE_CONFIG_DIR`): Codex and Claude Code conversations, listed in [[Ctrl+J]]. Opening one saves an xibe copy under `threads/`; the original is never changed. See [Coming from Codex or Claude Code](/docs/switching).

### Outside both roots

- hook payloads: `$TMPDIR/xibe_hook_<pid>_*`, 0600, removed after the hook runs.

## Moving things

Storage is configured with environment variables only. Nothing in xibe,
including the TUI, changes where your data lives. Set them in your shell
profile:

```sh
export XIBE_THREADS_DIR=/mnt/big/xibe/threads
export XIBE_LOGS_DIR=~/.local/state/xibe
```

| what | variable |
|---|---|
| whole user root | `XIBE_HOME` |
| threads | `XIBE_THREADS_DIR` |
| credentials | `XIBE_CREDENTIALS_DIR` |
| approvals | `XIBE_STATE_DIR` |
| cache | `XIBE_CACHE_DIR` |
| logs | `XIBE_LOGS_DIR` |
| whole project root | `XIBE_PROJECT_DIR` |
| search indexes | `XIBE_RAG_DIR` |
| search feedback | `XIBE_PROJECT_STATE_DIR` |
| thread retention, days | `XIBE_THREADS_KEEP_DAYS` |
| one MCP config file | `XIBE_MCP_CONFIG` (a file, not a dir) |

Rules, the same for all of them:

- empty means unset
- a relative path is relative to its root, never to your current folder.
  `XIBE_LOGS_DIR=logs2` is always `~/.xibe/logs2`
- if the folder can't be made, you get one warning naming why, and the
  default is used
- `credentials` and `threads` are forced to 0700 wherever they go
- a search-index or project-state override pointed at one shared folder
  gives each project its own `<name>-<hash>` subfolder inside it, so
  projects never share an index

### Moving existing data

Setting a variable points xibe at a new folder; it doesn't bring your
data along. `config move` does that part:

```sh
xibe config move threads /mnt/big/xibe/threads
# then add what it prints to your shell profile:
export XIBE_THREADS_DIR='/mnt/big/xibe/threads'
```

`xibe config move threads default` moves it back and tells you which
variable to unset. It:

- refuses while any xibe is running (every session holds a shared lock
  on `xibe.running.lock`; the kernel drops it if xibe crashes, so
  there is never a stale one)
- renames when the target is on the same disk, which is instant
- otherwise copies, then checks the file count and byte total match before
  touching the original. If they don't, the copy is removed and nothing changes
- refuses a target that isn't empty, or that is inside the source
- keeps `credentials` and `threads` at 0700
- never edits a config file. It only moves data and prints the line to add

## Keeping it small

Threads are the only thing that grows without a limit. To expire them:

```sh
export XIBE_THREADS_KEEP_DAYS=90
```

Once a day, threads with no activity for that many days are deleted, along
with their files. A thread open in a running xibe is never touched. Their
blobs go in the same pass if nothing else uses them. `0` or unset keeps
everything, which is the default.

Other things that clean themselves:

- blobs: once a day, anything no thread points at and older than 24 h
- search indexes: old embedder variants beyond the newest one, after a save
- logs: rotate at 32 MB

Files from older versions that nothing reads now (an old `~/.cache/xibe`,
`*.thread.ragdb`, `routing_memory.tsv`, `settings.json~`) are listed by
`xibe config clean` and deleted by `xibe config clean --yes`.

## Backing up

Copy `~/.xibe`. That's everything except per-project indexes, which
rebuild on their own. If you moved a directory out, copy that too;
`xibe config` shows where each one is.

Leave out `credentials/` if the backup goes somewhere less private than
your home folder.

## For contributors

One rule: **every path is declared once**, in
`include/xibe/config/inventory.hpp`, and nothing else builds one. A
`dirs::Spec` names the root, the leaf, the override variable and the
retention. `config_inventory_test` fails the build if a file declares its
own. `xibe config` prints the same table the code reads, so the two
can't disagree.

- user dirs resolve through `include/xibe/util/user_root.hpp`
- project dirs through `xibe::dirs::resolve` (`include/xibe/dirs/dirs.hpp`)
- settings `dirs` keys map to variables in `src/util/storage_env.cpp`, applied
  at the top of `main()` before any thread starts
- new storage: add a Spec to the inventory, a key to `storage_env.cpp`, and a
  row to the tables above

Design notes and history: `docs/design/data-dirs.md`, `docs/design/dot-xibe.md`.
