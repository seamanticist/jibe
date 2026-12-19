---
title: Coming from Claude Code
description: Pick up your Claude Code conversations in jibe and keep going, on any model. Your CLAUDE.md, AGENTS.md, skills, commands and MCP servers come along too.
nav_section: Getting Started
nav_order: 50
slug: switching
---

Your past Claude Code conversations show up in jibe's thread list, and you can open one and keep talking. Your instructions, skills and slash commands are read from where Claude Code keeps them. MCP servers come over with one command.

Nothing here changes Claude Code's files. You can keep using both.

## Continue a conversation

Open the thread list with [[Ctrl+J]]. Claude Code sessions sit next to your jibe threads, newest first, marked with `↗`.

Press [[Tab]] to cycle through **all → this folder → Claude Code**, and [[S-Tab]] to go back. Tab skips any list that would be empty. The panel title shows which list you're on, and the hint row shows where Tab goes next.

With **Thread preview** on (Appearance), the card above the list shows the session's turns, and the hint reads `Enter continue here`.

Press [[Enter]] and the session opens as a jibe thread. Type your next message and send it. The model gets the whole conversation, even if it's a different model from a different company. A line marks where jibe took over.

### What comes across

| | |
|---|---|
| your messages and the replies | yes, with timestamps |
| images you pasted | yes |
| tool calls | yes, shown with jibe's own cards (below) |
| tool output | yes, including errors |
| reasoning | the readable summary, when Claude Code saved one |
| token counts | yes, so the context meter is right from the start |
| compactions | yes, the summary is kept and a divider shows where it applied |
| which model wrote each reply | yes, in the turn header |

### What doesn't come across, and why

- **Signed thinking.** Claude Code signs its thinking, which only works for the account and model that made it, so it's dropped. The readable part stays.
- **Sessions that weren't yours.** SDK and editor runs and Claude Code's subagent side-chats aren't listed.
- **Rewound branches.** If you rewound a conversation, you get the branch you ended on, the same thing Claude Code shows.

### How tool calls look

Each call is mapped to the jibe tool that does the same job:

| Claude Code | shows as |
|---|---|
| `Bash` | Shell, with the command and its output |
| `Edit`, `MultiEdit` | Edit, with a coloured diff |
| `Write` | Write |
| `Read` | Read |
| `Grep`, `Glob`, `LS` | Grep, Glob, List |
| `TodoWrite` | Todo list |
| `WebSearch`, `WebFetch` | Search, Fetch |
| `Task` | Agent |

Anything else keeps its own name and arguments and shows as a generic card.

### When you keep using Claude Code

If you continue a session in jibe and then carry on in Claude Code, jibe re-reads it next time you open it: Claude Code's new turns come in, and your jibe turns stay after them. Opening the same session again always goes back to the same thread.

### Where it's saved

Opening a session saves it as a normal thread under `~/.jibe/threads/`. From then on it works like any other thread: rename it with [[Ctrl+R]] in the thread list, fork it, compact it, delete it with [[Ctrl+D]]. Deleting it in jibe doesn't touch the original session.

## Find sessions from the command line

`jibe sessions` lists every session jibe can see, newest first. `jibe sessions --dump N` prints how session `N` reads once it's a jibe thread: each turn, each tool call with its arguments and output, and where compactions are.

## Where jibe looks

Claude Code sessions are read from `~/.claude/projects/<project>/<session>.jsonl` (override: `$CLAUDE_CONFIG_DIR`). The list is read in the background each time you open [[Ctrl+J]]; a file that hasn't changed isn't read again.

Don't want them in the list? Turn off **Appearance → Claude Code sessions**. Threads you already opened stay, since they're jibe threads now.

## Your instructions come with you

| file | read from |
|---|---|
| Claude Code, personal | `~/.claude/CLAUDE.md` (or `$CLAUDE_CONFIG_DIR/CLAUDE.md`) |
| Claude Code, project | `./CLAUDE.md` and `./.claude/CLAUDE.md` |
| Claude Code, local | `./CLAUDE.local.md` |
| any tool, project | `./AGENTS.md`, plus the nearest one in a monorepo package |

Details and the order they're applied in: [Configuration → CLAUDE.md](configuration.md#claudemd-guidance) and [AGENTS.md](configuration.md#agentsmd-guidance).

## Skills, subagents and slash commands

jibe reads them where Claude Code keeps them: `.claude/skills/`, `.claude/agents/` and `.claude/commands/`, in the project and in your home folder. The shared `.agents/` folders work too. See [Skills](skills.md) and [Slash Commands](slash-commands.md).

## MCP servers

MCP servers start programs, so jibe doesn't run Claude Code's config behind your back. It copies the servers over once, after showing you what it found:

```bash
jibe mcp import                 # what Claude Code offers
jibe mcp import --from claude   # copy them
```

`--dry-run` shows what would change, and `--force` replaces servers jibe already has with the same name. More in [MCP](mcp.md).

## Sign-in

`jibe login` signs in with your Claude Pro/Max account. jibe doesn't read Claude Code's saved login: if two programs share one refresh token, one of them gets signed out. See [Authentication](authentication.md).
