---
title: Subagents
description: Delegate a self-contained task to an autonomous subagent with its own context window — it works in isolation and returns one tight report, so the main thread never fills up with exploration.
nav_section: Tools
nav_order: 50
slug: subagents
---

A **subagent** is a fresh agent that does one self-contained task on its own and sends back a short report. Use one for a big investigation, like "map how auth works across these 12 files". The subagent has its **own context window** and its own tools, so its reading and tool output never fill up your main conversation. Only the report comes back.

Subagents run through the built-in **`task` tool**. The model starts one by itself when a job is worth splitting off, and you can also ask for one ("spawn an explorer to map the render pipeline").

## Built-in agent types

Each type is a role with a tailored system prompt and a tool allowlist. `general` is the default.

| Type | Role | Access |
|------|------|--------|
| **`explorer`** | Map and explain a codebase region — trace call sites, cite exact file:line | read-only |
| **`reviewer`** | Critically review code/changes — bugs, edge cases, races, security; prioritised findings | read-only |
| **`tester`** | Reproduce, run, and diagnose — build/run tests, report root cause with the failing assertion | read + run (no prod edits) |
| **`coder`** | Implement a change end-to-end, verify it builds | read + write |
| **`general`** | Complete any delegated task with whatever tools fit (default) | full toolset |

Read-only types (`explorer`, `reviewer`) are physically prevented from writing files, running commands, or reaching the network — the sandbox rejects any tool with a write/exec/net effect, so a review can't accidentally mutate your tree.

:::tip
Fan out. Because each subagent is isolated, the model can launch several in parallel — three explorers over three subsystems — and merge their reports, without any of them polluting each other's or the parent's context.
:::

## Custom agent types

Drop a Markdown file in `.agentty/agents/` (project) or `~/.agentty/agents/` (all projects). The **body is the role's system prompt**; optional frontmatter configures its sandbox:

```markdown
---
description: Reviews SQL migrations for safety.   # shown in the catalog
tools: read grep glob list_dir                    # optional allowlist (space-separated)
read-only: true                                   # optional effect gate
model: claude-sonnet-4-5                          # optional; or `inherit`
effort: low                                       # optional reasoning effort
---
Your role: MIGRATION REVIEWER. Check every migration for destructive
operations, missing transactions, and non-idempotent DDL. Report each
issue with the file and line and a safer rewrite.
```

| Field | Meaning |
|-------|---------|
| `description` | one-line summary for the subagents catalog and the `task` tool's type list |
| `tools` | space-separated allowlist — the agent may use only these tools (omit for all) |
| `read-only` | `true` blocks every write/exec/net tool, exactly like `explorer`/`reviewer` |
| `model` | the model this agent runs on (an exact id from your provider), or `inherit` for your current model. Same key as Claude Code's agent files |
| `effort` | `off`, `low`, `medium`, `high`, `xhigh` or `max`; omitted means as hard as your turn |
| *(body)* | the role prompt the subagent runs under |

The file name (without `.md`) is the type name you pass as `agent_type`. Search roots, project first: `.agentty/agents`, `.agents/agents`, `.claude/agents`, then the same three under your home directory. **Built-ins always win** — a `general.md` can't silently replace the built-in `general`. Files are picked up live (no restart); up to 32 custom agents, 32 KiB each.

:::note
A persona defined in a **project** `.agentty/agents/` can ride in on a cloned repo, and its role prompt steers a subagent that wields real (sandboxed) tools. That's a lower risk than a plugin — an agent names no command, its tools stay gated, and it runs only when invoked — so it isn't blocked, just **surfaced**: the task card tags a project-defined agent as `project agent` so an injected persona is never invisible. Built-in and your own `~/.agentty` agents show no tag. See [Plugin Trust](/docs/plugin-trust#a-related-case-project-defined-agents).
:::

A project agent's `model` and `effort` apply only once you have approved that file, so a cloned repo can't pick an expensive model for you.

## Managing subagents in the app

[[Ctrl+K]] → **Subagents** lists every agent type with the model it runs on. **Enter** on a row opens the model picker and the model you pick is used for that type from then on; **d** puts the row back on the automatic choice. The first row, **every subagent**, sets a default for all types without their own. Choices are saved in `settings.json`:

```json
"subagents": {
  "*":        { "model": "claude-sonnet-4-5" },
  "explorer": { "model": "claude-haiku-4-5", "effort": "low" },
  "reviewer": { "model": "claude-opus-4-5" }
}
```

## How a subagent runs

- **Isolated & autonomous.** It never sees the parent conversation and can't ask it questions — it works from the task prompt alone, makes a reasonable assumption on ambiguity (and notes it), then stops and writes a tight, evidence-cited report. The report is the *only* thing the parent receives.
- **Reports start with the outcome.** Every report opens with `outcome: complete` or `outcome: partial (turn limit | time limit | …)`, a `session_id`, and the model it ran on.
- **Resumable.** Passing that `session_id` back to `task` continues the same subagent with everything it already read and did, so a partial run is finished with a short "what remains" message instead of starting over. Sessions last for the agentty process; a follow-up keeps the model the session started with.
- **Bounded, per role.** A turn budget sized to the work: **64 turns** for read-only roles (explorer, reviewer), **80** for write roles (coder, tester, general), and 30 minutes of wall-clock time. These are ceilings, not quotas — an agent that finishes in five turns costs five. Tool results are kept at the same size the main conversation gets; cost is held down by the prompt cache, not by hiding output from the agent.
- **Thinks like your turn.** A subagent without a configured effort reasons as hard as the turn that started it.
- **Prompt-cached.** The heavy shared prefix (system prompt + tool schemas + accumulated results) is cached across the subagent's turns, so a long investigation doesn't re-pay for its prefix every turn.
- **Gated twice.** A role only sees the tools it's allowed, and a call to any other tool is refused when it arrives, so a read-only role can't write even if the model names a tool it wasn't offered.
- **Same prompt rules as the main turn.** On a model you run yourself (a local or LAN server), a subagent gets the short local-model prompt the main turn uses, with its "do the work with tools, don't refuse a big task" rules. See [Providers › The prompt local models get](/docs/providers#the-prompt-local-models-get).
- **Rate limits.** A short rate limit is retried up to 3 times, waiting what the provider asks for (at most 30 s). If the provider says to wait more than 15 minutes, that's a quota, and the subagent stops and reports it instead of waiting.

`agentty run` is this same loop with your prompt as the task, so everything here applies to it too. See [agentty run](/docs/cli#agentty-run).

## Which model a subagent runs on

The first of these that applies wins (the same order Claude Code and Zed use):

1. a `model` the `task` call names, when you asked for one in the conversation ("review this with opus");
2. the agent file's `model:` (`inherit` = your current model);
3. Settings → Subagents for that agent type;
4. Settings → Subagents → **every subagent**;
5. the automatic choice: read-only roles (`explorer`, `reviewer`) run **one tier below** your model, write roles keep your model. With [Smart Mode](/docs/smart-mode) subagent routing on, each role uses your pinned role slots instead (explorer → Utility, reviewer → Strategic, coder/tester/general → Implementation).

A model that isn't available on your provider is an error that names the ones that are; agentty never quietly swaps in another.

## Related

- [Smart Mode](/docs/smart-mode) — role-based routing that decides which model each subagent runs on.
- [Tools](/docs/tools) — the tools a subagent can be allowed.
- [Sandboxing & permissions](/docs/sandboxing) — how read-only enforcement and tool gating work.
