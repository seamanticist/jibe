---
title: "How to use OpenRouter as your coding agent backend"
description: "Route dozens of models through one API: use OpenRouter with xibe for flexible, cost-optimized terminal coding. Step-by-step setup."
competitor: "OpenRouter coding agent"
verdict: "Point xibe at OpenRouter to access dozens of models (Claude, GPT, Llama, DeepSeek, and more) through a single API key — switch models per task without changing tools."
updated: "2026-08-19"
---

# How to use OpenRouter as your coding agent backend

[OpenRouter](https://openrouter.ai) gives you one API for many model providers. With xibe you can tap all of them from the terminal and pick the right model per task.

## 1. Install xibe

```
curl -fsSL https://xibe.ai/install.sh | sh
```

## 2. Add your OpenRouter API key

Configure the OpenRouter provider with your key. You can then select any model OpenRouter offers — Claude, GPT, Llama, DeepSeek, Qwen, and more.

## 3. Pick models per task

Use Smart Mode to map a flagship model to strategic reasoning and a cheaper/faster one to mechanical edits — all through the same OpenRouter key. xibe's built-in retrieval keeps each request small so you pay for less context.

## Why OpenRouter + xibe

- **One key, many models** — experiment without juggling provider accounts.
- **Cost control** — route by price/latency per task.
- **No lock-in** — swap to Claude Pro/Max, Groq, or local Ollama anytime.
- **Agent-gated models work** — xibe identifies itself to OpenRouter on
  every request, so models that only serve a recognised agent harness are
  available to you, and your usage shows up against xibe in OpenRouter's
  [app rankings](https://openrouter.ai/rankings). Nothing about your prompts
  or code is sent — it is two headers naming the tool and its homepage.

See the [providers docs](/docs/providers/) for configuration.
