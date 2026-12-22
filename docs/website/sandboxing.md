---
title: Sandboxing
description: Every shell command runs inside a sandbox the kernel enforces. What it allows, how to loosen it, and what it doesn't cover.
nav_section: Tools
nav_order: 20
slug: sandboxing
---

Every shell command the agent runs goes into a sandbox, enforced by the Linux kernel. Your project folder stays writable. Your keys, cloud credentials and `.env` files are hidden from the command.

You don't have to configure anything. This page explains what the sandbox does and how to change it.

## What it allows and blocks by default

The default preset is `balanced`. Under it, a command:

- **can read and write your project folder**, plus the session's `/tmp`.
- **can read your toolchains and system files**: `/usr`, `/bin`, `/lib`, `~/.cargo/bin`, `~/.rustup`, `~/.nvm`, `~/.pyenv` and similar, plus your git config.
- **sees credentials as empty files**: `~/.ssh`, `~/.aws`, `.env` in your repo, and many more (full list [below](#what-the-command-can-reach)). The file opens but reads as empty. This is on purpose: a tool that gets "permission denied" often crashes, while one that reads an empty config usually carries on.
- **inherits only the environment variables it needs**: `PATH`, `HOME`, locale, temp dirs and toolchain variables. A token you export in your shell (`GH_TOKEN`, a registry token) doesn't reach the command. See [environment variables](#environment-variables).
- **reaches the internet through jibe's proxy**. The proxy refuses `localhost`, your local network, and cloud metadata addresses.
- **can't write outside your project**. Those writes are refused.
- **can't write files your editor or shell will later run** (git hooks, `.vscode/tasks.json`, `.envrc`). See [the escape a sandbox can't see](#the-escape-a-sandbox-cant-see).

## Something got blocked?

At startup jibe prints one line about the sandbox:

```
jibe: sandbox: active (mudbin) · turn it off entirely with --sandbox off
```

jibe prints `active` only after it has actually built a test sandbox and the kernel allowed it. If the sandbox can't run, the line says so.

Approving a command doesn't give it more access. The approval profile you pick with [[Shift+Tab]] (Write, Ask, Minimal) only decides whether jibe asks you first. Every command still runs inside the sandbox.

To loosen the sandbox, open **Settings → Sandbox**. There you can:

- pick a looser preset, such as `permissive` (see [presets](#pick-a-posture-not-28-switches))
- add folders the command may read or write ([adding paths](#adding-paths))
- set **Allowed hosts** to limit the network to named sites ([below](#only-the-sites-you-name))

Changes save as you type but **apply on the next launch**, so restart jibe afterwards ([why](#why-changes-need-a-restart)).

To turn the sandbox off entirely:

```sh
jibe --sandbox off
```

:::tip
A program that ignores `https_proxy` gets *no* network inside the sandbox, because the proxy is the only thing it can reach. If something "can't connect" inside the sandbox but works outside, that is usually why.
:::

The pane also shows every wall, what enforces it, and anything it *can't* enforce on your machine.

## Pick a posture, not 28 switches

The pane has many settings. Most people only need the first one: **posture**. A posture is a preset that fills in every other setting.

| Posture | Pick it when | Files | Network | What you give up |
| --- | --- | --- | --- | --- |
| `permissive` | a build breaks and you suspect the sandbox | toolchain dirs readable | full, via proxy | syscall filter and resource caps (except the process cap); masks and file walls stay |
| `balanced` | **the default**, everyday work | toolchain dirs readable | full, via proxy | the network is open, so a leaked secret could be sent out |
| `hardened` | running an agent you haven't reviewed | minimal | TCP ports 443, 80, 22, 53 only | an unusual build might need something it can't do |
| `airgapped` | reading or editing code you don't trust | minimal | none | `git push`, `npm install` and `curl` stop working |

You can still see and edit every setting afterwards. If you change one row, the pane relabels itself `custom`. Your own lists (extra paths, ports, **Allowed hosts**) never turn a preset into `custom`.

:::tip
In every mode with network, a command that can read your files can also send them somewhere. `airgapped` turns the network off, and costs nothing if you only read and edit code. If you need *some* network, use [Allowed hosts](#only-the-sites-you-name).
:::

## What the command can reach

**Read and write**

- your project folder
- the session's `/tmp`, shared by every command of the session and removed when jibe exits

**Read only**

- system libraries and binaries (`/usr`, `/bin`, `/lib`) so builds work
- your language toolchains: `~/.cargo/bin`, `~/.rustup`, `~/go/bin`, `~/.nvm`, `~/.pyenv`, `~/.rbenv`, `~/.asdf`, `~/.bun/bin`, `~/.deno/bin`, `~/.dotnet`, `~/.sdkman`, `~/.local/bin`
- your git config: `~/.gitconfig` and `~/.config/git` (git won't run without them). Your git *credentials* stay masked.
- a short allow-list of `/etc`: DNS config, CA certificates, your git identity. The rest of `/etc` isn't visible.

**Masked (reads as empty)**

- **Credentials:** `~/.ssh`, `~/.aws`, `~/.gnupg`, `~/.kube`, `~/.docker/config.json`, `~/.config/gh`, `~/.config/gcloud`, `~/.azure`, `~/.netrc`, `~/.npmrc`, `~/.pypirc`, `~/.cargo/credentials`, `~/.git-credentials`, `~/.password-store`, `~/.config/op`, `~/.config/rclone/rclone.conf`, `~/.terraform.d/credentials.tfrc.json`, `~/.m2/settings.xml`, `~/.gradle/gradle.properties`.
- **Other agents' sign-ins:** `~/.codex/auth.json`, `~/.claude/.credentials.json`, `~/.claude.json`, `~/.config/github-copilot`.
- **Keyrings and browser profiles:** `~/.local/share/keyrings`, `~/.config/google-chrome`, `~/.config/chromium`, `~/.config/BraveSoftware`, `~/.mozilla`. These are encrypted, but a key and the data it unlocks shouldn't leave together.
- **Shell and REPL history:** `~/.bash_history`, `~/.zsh_history`, fish history, and the Python, psql, MySQL and Node REPL histories. Pasted tokens end up there.
- **jibe's own state:** its credential store, and the memory file older versions kept in `~/.jibe`.

A mask always wins. Nothing else the sandbox mounts can make a masked path readable again.

**Not there at all:** everything else in your home directory, such as other projects and documents.

**The network:** with Network set to `full` (the default), a command reaches the internet only through jibe's proxy. The proxy refuses your machine's own services, your local network and cloud metadata addresses. So a command can't reach your router, a database on `localhost`, or a cloud credentials endpoint. jibe sets `https_proxy` and friends, so `curl`, `git`, `pip`, `npm`, Python and Node work as usual.

With Network set to `ports`, a command doesn't need proxy settings: every TCP connection it makes is handed to jibe, which allows it only to a port on the list and a public address (the same refusals as above). Programs that ignore proxies work too, `ssh` and `git` over ssh included. DNS goes through your own resolver; other UDP is refused at once, so QUIC falls back to TCP. IPv6 is used when your machine has it.

### Only the sites you name

**Settings → Sandbox → Network → Allowed hosts** limits commands to *only* the hosts on the list.

| You write | It allows | It doesn't allow |
| --- | --- | --- |
| `github.com` | `github.com` | `api.github.com` |
| `*.github.com` | `api.github.com`, `codeload.github.com` | `github.com` itself, `githubusercontent.com` |

A typical list for a JavaScript project that pushes to GitHub:

```
github.com
*.github.com
registry.npmjs.org
```

- **Empty list:** nothing changes. Any public site is reachable (the default). The row says *any public host*.
- **`*.example.com` means subdomains only.** Add `example.com` too if you want the site itself. The editor reminds you, and the pane warns if every entry is a wildcard.
- **Paste a URL** and it's trimmed to the host. `https://GitHub.com/me/repo` is saved as `github.com`.
- **Raw IP addresses are refused** once there's a list. `curl https://140.82.112.3` fails, because a list of names can't vouch for an address.
- **Typos are flagged, not guessed.** `*`, `*.com`, `git*hub.com`, an IP, or anything that isn't a host name is marked with the reason and dropped when you close the editor.
- **The agent is told.** Its instructions list the allowed hosts. When a command is refused, the agent gets a note naming them, so it picks a mirror you allowed.

:::note
The proxy checks the name the command *asked for*, then looks up that name itself. So a fake DNS answer, `curl --resolve`, or a forged `Host:` header won't get past it. An allowed name that points at your local network is still refused.
:::

Allowed hosts only applies while Network is `full`. Under `ports` or `none` it's kept but unused, and the row says so.

## Secrets inside your own repo

Credentials also end up inside projects: committed, copied into examples, or made by tooling. So jibe walks your project and masks these files by name:

`.env` and its variants, `.npmrc`, `.netrc`, `.git-credentials`, `.pgpass`, SSH keys (`id_rsa`, `id_ed25519`, `id_ecdsa`, `id_dsa`), `credentials.json`, `service-account.json`, and anything ending in `.pem` or `.tfvars`.

The walk goes three levels deep by default (configurable). It skips `.git`, `node_modules`, `target`, `build` and `.venv`, which are large and rarely hold credentials.

:::tip
A monorepo's `services/api/.env` is masked too, not just the one at the repo root.
:::

## Environment variables

A secret in your shell's environment is one no file mask can see, so commands get a filtered copy of jibe's environment. **Settings → Sandbox → Environment variables** picks how much:

| Scope | Passes | Used by |
| --- | --- | --- |
| `essential` | a fixed list: `PATH`, `HOME`, `USER`, `LOGNAME`, `SHELL`, `LANG`, `TZ`, `LC_*`, `TMPDIR`, the `XDG_*_HOME` dirs | `hardened`, `airgapped` |
| `toolchain` | `essential`, plus what builds read to find a compiler, a library, an activated environment or a trust store: `CC`, `CXX`, `CFLAGS`, `LDFLAGS`, `LD_LIBRARY_PATH`, `MAKEFLAGS`, `VIRTUAL_ENV`, `JAVA_HOME`, `GEM_HOME`, `SSL_CERT_FILE`, Go's variables, `CI`, `NO_COLOR`, MSVC's `INCLUDE`/`LIB` on Windows, Xcode and Homebrew on macOS; and whole families by prefix: `CARGO_`, `RUSTUP_`, `RUST*`, `PYTHON*`, `PIP_`, `UV_`, `POETRY_`, `CONDA_`, `NODE_`, `npm_config_`, `YARN_`, `CMAKE_`, `PKG_CONFIG*`, `CCACHE_`, `MAVEN_`, `GRADLE_`, `ANDROID_`, `NVM_`, `PYENV_`, `ASDF_`, `BUN_`, `DENO_`, `DOTNET_` and more. A name in a family that looks secret (`CARGO_REGISTRY_TOKEN`, `npm_config__authToken`, `CONAN_PASSWORD`, `*_KEY`) is still dropped, and so is any value with a password in a URL (`PIP_INDEX_URL=https://user:pw@host`) | **the default**, `balanced` |
| `host` | everything except desktop and session sockets, and the model provider keys | `permissive` |

- **Values pass as you have them.** `PATH` is never rewritten. Its folders the sandbox can't read simply miss.
- **Custom variables** lists additional names to pass under `toolchain` and `essential`, such as `MKLROOT` or `GH_TOKEN`. A name you list passes whatever it is called and whatever its value. Adding to it keeps your preset's label.
- **Some variables never pass**, under any scope and even if listed: the desktop and session sockets (`DISPLAY`, `WAYLAND_DISPLAY`, `DBUS_SESSION_BUS_ADDRESS`, `SSH_AUTH_SOCK`, `GPG_AGENT_INFO`, tmux, kitty and compositor sockets) and every model provider key (`*_API_KEY`, `ANTHROPIC_AUTH_TOKEN`). Each is a way out of the sandbox or the key that pays for the agent. To push over ssh, use an https remote with a token instead.
- **Changing the scope** makes the preset read `custom`. Pick `host` in Balanced if you want the agent to push over https with a token from your environment, and keep the rest of Balanced's walls.
- The variables jibe itself sets for its tools (`TERM`, `PAGER`, `GIT_TERMINAL_PROMPT`, the proxy) reach the command under every scope.

:::note
Matching a name against a list can't catch everything. `toolchain` admits names nobody listed, by prefix. `essential` admits nothing you didn't name, which is why the strict presets use it.
:::

## Adding paths

Need a folder outside your project to be readable? In **Settings → Sandbox**, the **Also readable** row opens a list editor with path completion. Type a few characters and [[Tab]] accepts. It completes folders and files.

The lists cover jibe's own file tools as well as commands: `read` reaches **Also readable** paths, and `edit` and `write` reach **Also writable** ones. **Masked** paths and jibe's built-in credential masks (`~/.ssh`, `~/.aws` and the like) stay hidden from both, inside your project too. The file tools also refuse private files such as `.env` and keys, including through a symlink; `write` may create one but not replace it.

- clear a line (or press [[Ctrl+X]]) to remove an entry
- **Masked** hides something *inside* a folder you granted ("this whole folder, except that one file")
- **Allowed ports** appears when Network is `ports`, **Allowed hosts** when it is `full` or `ports`; under `none` neither is shown. Your lists are kept while a row is hidden.
- **Allowed hosts** limits the network to named sites (see [above](#only-the-sites-you-name)); you can paste URLs

## Why changes need a restart

This is the one place in jibe where saving doesn't apply right away.

If the walls could change while commands run, they could only usefully get looser, and loosening can't be undone: tightening again doesn't un-read a key that already left. It would also make the sandbox hard to audit, with two commands in one session getting different walls.

So edits save as you type and take effect on the next launch. The pane checks this. If the next launch can't deliver what the settings describe (the policy won't compile, the engine can't start, a feature degrades), the footer says which and why.

## The escape a sandbox can't see

One attack gets past any process sandbox, and it shows up in real incidents.

The agent writes an ordinary file in your project, such as `.vscode/tasks.json`, a git hook, a `.envrc` or a virtualenv interpreter. That's a normal write inside the folder it may write. Later **you** open the project in your editor, run `git commit`, or activate the virtualenv, and that file runs outside any sandbox.

jibe refuses those writes by default and tells the model to write the content somewhere inert and ask you to wire it up. You can relax this to warn-and-allow in the pane, but `refuse` is the default.

The files it guards:

- **Editor and agent config:** `.vscode`, `.idea`, `.cursor`, `.claude`, `.jibe`, `.codex`, `.gemini`. Inside `.jibe`, [auto memory](configuration.md#auto-memory)'s `MEMORY.md` and `memory/*.md` are notes nothing runs, so they are not guarded.
- **git:** `.git/config`, `.git/hooks`, `.git/info/attributes`, and what `.git/config` points at inside your project. These follow their own rows, not this one: see [Git](#git) below.
- **Shell start-up:** `.bashrc`, `.zshrc`, `.profile`, `.bash_profile`, `.zprofile`, `.zshenv`, `.xprofile`, `.xinitrc`, `.envrc`, `.config/fish`, `.config/environment.d`, a virtualenv's `bin/activate`
- **Login session:** `.config/autostart`, `.config/systemd`, and window-manager config (Hyprland, Sway, i3, Plasma)
- **Executables found on `PATH`:** `.local/bin`, `node_modules/.bin`, virtualenv interpreters (`.venv`, `venv/bin`)

Build scripts (`Makefile`, `package.json`, `build.rs`) are not on the list: editing them is ordinary work, and the build they drive runs inside the sandbox.

Where it can, the sandbox also mounts the existing ones read-only, so the write fails with `EROFS`. Where it can't (a host without user namespaces), the write is still detected and reported.

Shell writes to these files are recorded in the feed under every setting, `allow` included. Adding a path under **Also writable** doesn't lift `refuse` for it; set Trusted files to `warn` or `allow` instead.

## Git

git runs programs its repository names: hooks on commit and checkout, `core.fsmonitor` on almost every command, clean and smudge filters, diff drivers, `core.sshCommand` and credential helpers. They run outside the sandbox, the next time **you** run git. So git has its own rows under **Host Handoff**, and Trusted files never decides a git path.

### The four switches

All four are on in every posture.

| Row | What it covers |
| --- | --- |
| **Git hooks read-only** | `.git/hooks`, each submodule's hooks, and the `core.hooksPath` folder (`.husky`, `.githooks`) |
| **Git config read-only** | `config`, `config.worktree` and `info/attributes` in every git dir, and the scripts inside your project that the config names |
| **Pin git dirs** | each git dir stays where it is, so `mv .git` fails and can't carry the config away from its read-only parts. Under `hardened` and `airgapped`, a nested repository's folder is pinned too |
| **Report new repositories** | a git dir created during a command, with a live hook or a config that names a program, is recorded in the feed. It has no protection until the next command, when the rows above cover it |

With a switch on, the file tools refuse the write and tell the model to put the content somewhere inert and ask you, and a shell write fails with `EROFS`. With it off, the write lands and is still recorded in the feed. **Also writable** doesn't lift a switch; turn the switch off.

The same rules cover submodules (`.git/modules/<name>`), linked worktrees, and bare repositories under any name: a folder with `HEAD`, `objects` and `refs` is a git dir to git, whatever it is called.

git's own state (`HEAD`, `index`, refs, `packed-refs`, the commit message) stays writable, so `commit`, `add`, `checkout`, `rebase` and `stash` work under every posture.

### Guarded git commands

The last row lists commands that are refused before they run:

| Posture | Guarded by default |
| --- | --- |
| `permissive`, `balanced` | `git config` |
| `hardened`, `airgapped` | `git config`, `git lfs install`, `git submodule`, `git clone --recurse-submodules`, `git init --template`, `git clone --template`, `git remote add`, `git remote set-url` |

- **Matched as words, where a command starts.** `git config` matches `git -C sub config user.name x` and `sudo env git config ...`, but not `echo git config`. git's own options (`-C`, `-c`, `--git-dir`) are skipped. An option in an entry, like `--recurse-submodules`, matches anywhere in the command.
- **Entries** start with `git` and a subcommand. Quotes and shell operators are refused.
- **Your additions** stay when you switch postures and never turn the pane `custom`. Removing a standard entry does.

This is a guard on intent, not a wall: an alias or `sh -c "$cmd"` gets past it. The read-only switches are what stop the write.

### The git review card

When a shell command creates a file inside an existing git dir (a new hook, or a `commondir` that points git at another repository), jibe holds the result before the model sees it and asks you:

- [[y]] keeps the files, and the result goes to the model.
- [[n]] or [[Esc]] deletes the files the command created, and tells the model the operation is prohibited and was undone.

Nothing else runs while the card is up. Quitting answers it as Undo. Switching threads or cancelling the turn drops the card and leaves the files; the feed still has them. The card appears under every Trusted files setting.

Undo deletes only regular files still inside a git dir. A symlink, or a path that now resolves somewhere else, is left in place and named in the report. Some changes are only reported, not offered on the card:

- a git file the command **modified or deleted**: there is no copy to restore
- a **new repository** (`git init` or `git clone` in a subfolder): that is ordinary work

Only the interactive session shows the card. In `jibe run`, these writes are recorded in the feed, and the read-only switches still apply.

### jibe's own git

jibe runs git itself: `status` and `log` for the `@` picker, and checkpoints before each turn. These run inside the sandbox too, over the whole repository even when you started jibe in a subfolder, so a planted config can't use jibe to run a program on your machine. With the sandbox off, jibe switches off what git lets it switch off for one command: fsmonitor, hooks, filter drivers, signature checks and external diff. That narrows what runs; it isn't a wall.

Restoring a checkpoint can't bring back a file that is read-only in the sandbox and has changed since, such as a hook in `.husky/`, or `.vscode/tasks.json` under `refuse`.

## What it doesn't stop

- **Sending data over a network you allowed.** If a command can read your files and the network is on, it can upload them: to any public site, or with **Allowed hosts** set, to the sites on your list (and anywhere they forward it). Blocking the network breaks `git push` and `npm install`, which is why `airgapped` and Allowed hosts are opt-in. For one headless run, `jibe run --no-network` removes the network without changing your saved setting.
- **Tools that ignore the proxy settings.** They get *no* network, not an unfiltered one.
- **DNS in ports mode.** With Network set to `ports`, DNS queries go to your own resolver, so data can still leave inside DNS names. Remove 53 from the allowed ports to stop it (names then no longer resolve). Under `full` there is no ports list; every port is open, through the proxy.
- **Map, write, then make executable.** W^X refuses a mapping that is writable and executable at once. Writing a page and then making it executable still works, because JITs need it.
- **Secrets deeper than the scan depth,** or inside a skipped folder like `node_modules`.
- **Credential files with unusual names.** A secret in `config.local.yaml` doesn't look like a secret.
- **Kernel bugs.** The command shares your kernel. A kernel flaw defeats any sandbox of this kind. That is what the pane means by kernel isolation `none`.
- **One `/tmp` per session.** Commands share the session's `/tmp`, and it has no size cap of its own.
- **A secret created mid-session keeps its name visible.** It is unreadable, but it is not masked until the next session builds the commands' view again.
- **A host that can't build a wall.** mudbin needs Landlock ABI 12, which arrived in Linux 7.4, and unprivileged user and pid namespaces. Where any is missing jibe refuses to start and says why; `--sandbox off` runs it with nothing confined.

## The model knows it's sandboxed

A model that doesn't know it's confined misreads every wall it hits. A permission error becomes "your corporate proxy is blocking this". Then it sends you after a problem that doesn't exist, or retries a command that will never be allowed.

So jibe tells it twice: in the system prompt (what's *allowed*, so it works in the right place first time), and on the output of any command that was denied. Both tell it that approval doesn't widen the sandbox, to say the sandbox is the likely cause rather than certain, and to offer you a next step: run the command yourself, add the folder in Settings → Sandbox, or restart with `--sandbox off`.

## Locking down a single run

`jibe run` takes two flags for running on code you don't trust, like a pull request in CI:

- `--no-network` runs every command with no network at all (an empty network namespace, so not even DNS works) and refuses network tools. It needs the mudbin sandbox. With the sandbox off or unavailable, the run refuses to start.

```sh
jibe run --no-network "review this branch for anything that leaks secrets"
```

It applies to that run only. Your saved sandbox setting is untouched.

## The session

The sandbox confines jibe itself, not only the commands it runs. When you start jibe it starts again inside a session:

- **Its own namespaces.** User, mount and pid namespaces. jibe sees only the processes it may trace, and its `/tmp` is private: `~/.cache/jibe/tmp/<session>`, removed when jibe exits. Other sessions' folders are hidden from it.
- **Trust files pinned for the whole session.** `.git/hooks`, `.git/config`, `.vscode/tasks.json` and the other files the trust handoff watches are read-only for jibe and every command.
- **jibe under Landlock.** jibe can reach what its commands can (they run inside its domain and can only lose rights), plus its own folders: `~/.jibe`, the project's `.jibe`, your repository, `CLAUDE.md`/`AGENTS.md`, skills, `/etc`, the terminal, the Wayland socket for the clipboard, and its cgroup. `~/.ssh`, your browser profile and everything else in your home directory are out of its reach.
- **Your editor** (^E) runs inside jibe's domain. vim, nvim, zed and emacs work out of the box: their config is read-only, their swap, undo and history state is writable. For any other editor, list the paths it reads in `"editor_paths"` under `"sandbox"` in `settings.json`; they are read-only.
- **No browser.** A browser started by jibe would inherit all of this. To sign in, press ^Y on the sign-in screen to copy the URL and open it yourself.
- **The clipboard lasts as long as jibe.** On Wayland the copied text is served by `wl-copy` inside the session, so it is gone when jibe exits. Paste it first.

jibe refuses to start inside another confined process, such as a shell jibe itself runs. Start it from a plain terminal.

## Modes

| Mode | Behaviour |
| --- | --- |
| `on` (default) | Confine the session and every command. Refuse to start if the machine can't. |
| `off` | Nothing is confined: no session, no Landlock for jibe, no sandbox for commands. "Off" means off. |

```sh
jibe --sandbox off
```

If your machine lacks something jibe needs, jibe prints why and refuses to start. A host that blocks unprivileged user namespaces (Ubuntu's AppArmor default, most containers) can't run a session; use `--sandbox off` there, ideally inside a VM.

:::warn Never your home directory
jibe refuses to start with its workspace at or above your home directory, with or without the sandbox. That workspace would hold every dotfile, your credentials and jibe's own config. Start jibe in a project folder.
:::

## See it work

```bash
# inside the sandbox
$ cmake --build build -j     # works: project + system libraries reachable
$ cat ~/.ssh/id_rsa          # empty: the key never reaches the command
$ cat .env                   # empty: masked even inside your own project
```

:::warn
A sandbox limits the damage. It doesn't replace reading what the agent proposes. With the network on, an approved command can still send your code somewhere.
:::

## What the walls actually are

The sandbox is several mechanisms, each closing a different way out. 

- **A private view of the filesystem.** The command gets its own *mount namespace*. Your project is there, system libraries are there read-only, and `~/.ssh` is an empty file. It isn't hidden by convention; it isn't in that view.
- **A list of allowed syscalls.** A program asks the kernel to do things (open a file, start a process, send a packet) through **syscalls**. A *seccomp filter* lists which are allowed. The default profile blocks the ones used to escape a sandbox (`ptrace`, `mount`, `unshare`) and allows what a compiler needs. Sockets are limited to Unix, IPv4 and IPv6; netlink, vsock, raw and packet sockets are refused.
- **File rules the kernel checks.** *Landlock* lets a program permanently drop its own file access. It applies to that process and everything it starts, so a build script that starts a shell that starts Python is still confined.
- **Resource ceilings.** *cgroups* cap memory, CPU and process count. A runaway build hits a limit instead of taking your laptop down.
- **No new privileges.** The `no_new_privs` flag stops a program from gaining permissions through a setuid binary.
- **A detached terminal session.** Without it, a command could push fake keystrokes into your terminal (the `TIOCSTI` trick) and make your shell run them after jibe exits.

Technical detail, the full threat model, and how to verify all of this on your machine: [`docs/SANDBOX.md`](../SANDBOX.md).
