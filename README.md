# jibe

A terminal coding agent for Linux, written in C++26. You describe a change; jibe reads your code, edits files and runs commands to make it, inside a sandbox, and shows every step.

jibe is built from source. There are no release binaries.

## Requirements

- Linux on x86_64 or aarch64.
- Linux 7.3 or later (Landlock ABI 11) for the sandbox. On older kernels jibe runs commands unconfined, and `--sandbox on` refuses to start.
- GCC 16, CMake 3.28+, Ninja, pkg-config.
- OpenSSL, nghttp2 and zlib development headers.
- Optional: `wl-clipboard` for image paste on Wayland.
- Optional: search and data tools the agent uses through the shell when installed in `/usr/bin`: `ripgrep`, `fd`, `ugrep`, `bfs`, `ctags`, `tokei`, `ast-grep`, `sd`, `watchexec`, `jq`, `yq`, `miller`, `sqlite3`, `difftastic`, `shellcheck`, `shfmt`, `hyperfine`, `poppler` (pdftotext) and `pandoc`. See [Tools](docs/website/tools.md#search-through-the-shell).

## Build

```sh
git clone --recursive https://github.com/seamanticist/jibe.git
cd jibe
cmake --preset release
cmake --build build --target jibe
```

The binary is `build/jibe`; put it on your `PATH` however you like. Configure fetches missing submodules itself. Ninja pools sized from your RAM and cores keep a full build from swapping; `-DJIBE_COMPILE_JOBS=N` and `-DJIBE_LINK_JOBS=N` override them.

To run the tests, build the `tests` target and run `ctest --test-dir build`. The `sanitizer` preset builds the ASan + UBSan set.

## First run

```sh
cd your-project
jibe
```

The first launch asks how to connect: sign in with Claude Pro/Max or Kimi, paste an API key, or pick a local Ollama model. `jibe login` takes an API key or a Claude Pro/Max sign-in from the command line.

| `--provider` | Models | Key |
|---|---|---|
| `anthropic` | Claude: API key or Pro/Max sign-in | `jibe login` |
| `kimi` | Kimi K2 | sign in from the app |
| `deepseek` | DeepSeek V4 | `DEEPSEEK_API_KEY` |
| `gemini` | Google Gemini | `GEMINI_API_KEY` |
| `xai` | Grok | `XAI_API_KEY` |
| `mistral` | Mistral, Codestral, Magistral | `MISTRAL_API_KEY` |
| `groq` | Open models on Groq | `GROQ_API_KEY` |
| `cerebras` | Open models on Cerebras | `CEREBRAS_API_KEY` |
| `together` | Open models on together.ai | `TOGETHER_API_KEY` |
| `fireworks` | Open models on fireworks.ai | `FIREWORKS_API_KEY` |
| `openrouter` | Any model via openrouter.ai | `OPENROUTER_API_KEY` |
| `opencode-go` | An OpenCode Go plan | `OPENCODE_API_KEY` |
| `ollama` | Local models on `localhost:11434` | none |
| `host:port` | Any OpenAI-compatible server (llama.cpp, vLLM, ...) | `OPENAI_API_KEY`, optional |

`--provider` persists. Inside a thread, `Ctrl+P` switches provider and `Ctrl+/` switches model.

## Sandbox

Shell and build commands run inside [mudbin](https://github.com/seamanticist/mudbin): Landlock, seccomp and cgroup2, with user namespaces where the host allows them. Your workspace is writable, credential files such as `~/.ssh`, `~/.aws` and `.env` are masked, and file tools refuse paths outside the workspace. `--sandbox off` turns it off.

## Manual

The manual is in [`docs/website/`](docs/website/): start with [Quick Start](docs/website/quick-start.md), then [Configuration](docs/website/configuration.md), [Providers](docs/website/providers.md), [Keybindings](docs/website/keybindings.md), [CLI](docs/website/cli.md) and [Sandboxing](docs/website/sandboxing.md). Developer notes are in [`docs/`](docs/), starting with [ARCHITECTURE.md](docs/ARCHITECTURE.md).

All state lives in `~/.jibe` (override with `JIBE_HOME`); per-project settings go in `.jibe/` in the repository.

## Credits

jibe is a fork of [xibe](https://github.com/xibe-ai/xibe) by Ayush Bhat, and mudbin a fork of [claybin](https://github.com/xibe-ai/claybin). The UI runs on maya and jaal, which live in this tree.

## License

MIT; see [LICENSE](LICENSE).
