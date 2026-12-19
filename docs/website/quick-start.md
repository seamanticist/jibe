---
title: Quick Start
description: Build jibe, connect a model, and ask your first question.
nav_section: Getting Started
nav_order: 20
slug: quick-start
---

## 1. Build

jibe is built from source; the [README](../../README.md) has the requirements and the four commands. Put `build/jibe` on your `PATH`.

## 2. Start it in your project

```bash
cd your-project
jibe
```

jibe works inside the folder you start it in. It won't edit files outside it.

## 3. Connect a model

The first time, jibe asks how to connect. Pick whichever you already have:

| You have | Pick |
|---|---|
| An API key (Anthropic, DeepSeek, Gemini, ...) | **1) Paste an API key** |
| Claude Pro or Max | **2) OAuth via claude.ai** |
| A local or self-hosted server (Ollama, llama.cpp, vLLM, LM Studio) | **3) Custom OpenAI-compatible host**, e.g. `localhost:11434` for [Ollama](https://ollama.com) |
| Kimi | **4) Sign in with Kimi** |

Sign-ins open your browser. No API key needed for those.

:::tip
Already have a key in your shell, like `DEEPSEEK_API_KEY`? jibe skips this step and opens the provider list instead. Pick that provider and press [[Enter]].
:::

## Ask something

Type what you want and press [[Enter]]:

```text
explain what this project does
```

jibe reads your code, edits files and runs commands to get it done. You see each step as it happens. Press [[Esc]] to stop it.

## Five keys worth knowing

| Key | What it does |
|---|---|
| [[Ctrl+K]] | Everything else: search any command |
| [[Ctrl+/]] | Switch model |
| [[Ctrl+R]] | Review the changes it made, keep or undo each one |
| [[Ctrl+J]] | Your past conversations |
| [[Shift+Tab]] | Ask before it edits or runs anything |

## Need full power? Turn the sandbox off

By default, commands run in a sandbox. Your project is writable, and your SSH keys, cloud credentials and `.env` files are hidden. Some commands won't work there: reaching `localhost`, writing outside your project, or tools that need your credentials.

If you need jibe to run anything you could run yourself, start it like this:

```bash
jibe --sandbox off
```

Commands can now reach every file your user can, and the network. jibe shows a **SANDBOX IS OFF** warning when it starts.

To also let its file tools (read, edit, write) work outside your project folder:

```bash
jibe --sandbox off --workspace /
```

These flags last for that run only. To make it permanent, add an alias to your shell:

```bash
alias jibe='jibe --sandbox off'
```

:::warn
With the sandbox off, and the default Write profile, jibe runs commands without asking. Press [[Shift+Tab]] to switch to Ask if you want to approve each one. Best for a machine or container you're happy to trust it with.
:::

Only need one extra folder? You can add it in [[Ctrl+K]] → Settings → Sandbox (read or write paths) and keep the rest of the sandbox. Reaching `localhost` or your local network always needs `--sandbox off`. See [Sandboxing](sandboxing.md).

## Next

- Used Claude Code before? Press [[Ctrl+J]]: your old conversations are there. [Coming from Claude Code](switching.md)
- [The interface](interface.md): what each part of the screen is
- [Providers & models](providers.md): every model it works with
