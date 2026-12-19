---
title: Authentication
description: Each way to sign in, the credential override order, and where credentials are stored.
nav_section: Getting Started
nav_order: 45
slug: authentication
---

This page covers every way to sign in to jibe and where your credentials are kept. The short version is in [Quick Start](quick-start.md#3-connect-a-model). Most people pick a sign-in option the first time jibe asks and never come back.

## The sign-in options

On first run a modal lists these options. Press the number to choose:

| # | Option | Use it when |
|---|--------|-------------|
| 1 | **Paste an API key** | you have a key from any provider (pay as you go) |
| 2 | **OAuth via claude.ai** | you have Claude Pro or Max |
| 3 | **Custom OpenAI-compatible host** | you run your own endpoint ([custom hosts](providers.md#custom-hosts)) |
| 4 | **Sign in with Kimi** | you have a Kimi plan |

`jibe login` in a shell offers the first two.

For a local model with no account or key, use [Ollama](providers.md).

## API key

Paste an `sk-ant-…` key (or any provider's key) into the modal, or set the provider's environment variable. This is pay-as-you-go, clearly within each provider's terms, and the same key works headless and over SSH.

The key is saved to `~/.jibe/credentials/credentials.json` at mode `0600`. Set `JIBE_CREDENTIALS_DIR` to move that folder.

## Claude Pro/Max (OAuth)

jibe uses the **same OAuth flow and `CLAUDE_CODE_OAUTH_TOKEN` mechanism as Claude Code**.

1. Choose **OAuth via claude.ai**.
2. Your browser opens. Approve the sign-in.
3. Paste the callback code back into jibe.

The token goes into the same credentials file. There is no extra billing; it's the same account. jibe is a third-party client on subscription auth; if you want no ambiguity, use an API key or Ollama.

## Kimi (OAuth)

Choose **Sign in with Kimi** to run Kimi's K2 models with your [Kimi](https://www.kimi.com) plan and **no API key**. This is the OAuth device flow (RFC 8628):

1. Type `/login` in the composer and choose Kimi.
2. jibe shows a one-time code and opens the Kimi authorization page.
3. Over SSH, press [[c]] to copy the code to your local clipboard (OSC 52) and paste it in any browser.
4. jibe polls and switches over once you approve.

The token is stored encrypted and refreshed automatically. You can hold several Kimi accounts and switch between them in the app. Full walkthrough: [Providers & Models](providers.md#sign-in-with-kimi).

## Override order

When more than one credential is present, jibe uses the first one found (highest priority first):

1. `-k <key>` / `--key <key>`: this session only, never written to disk.
2. `ANTHROPIC_API_KEY` environment variable.
3. `CLAUDE_CODE_OAUTH_TOKEN` environment variable.
4. The credentials saved from the modal.

## Other providers

With `--provider`, jibe reads that provider's key from its environment variable (for example `OPENAI_API_KEY`, `DEEPSEEK_API_KEY`, `GEMINI_API_KEY`, `GROQ_API_KEY`). It falls back to `OPENAI_API_KEY`, or to `-k` for the session. Ollama needs no key. A key entered in the app is saved per provider, so you paste it once. See [Providers & Models](providers.md).

## Sign in from the command line

```bash
jibe login     # API key or Claude Pro/Max
jibe logout    # clear stored credentials
jibe status    # show which auth source will be used
```

## How credentials are stored

:::warn
All credential files are **encrypted at rest** with AES-256-GCM, tied to this machine, and written atomically (temp file, fsync, rename) at mode `0600`:

- `credentials.json`: the active token
- `accounts.json`: every signed-in account
- `provider-keys.json`: one API key per provider and custom host

Encryption is tied to the machine, so it protects a stolen file, not a compromised account: anything running as your user can still ask jibe to decrypt. For stronger protection, add a passphrase (`JIBE_ENCRYPT_PASSPHRASE=1`).
:::
