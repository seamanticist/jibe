# Sandboxing

Every shell command jibe runs — the `shell` tool, git, lifecycle
hooks — runs inside an OS-enforced sandbox. This is the reference
for what that boundary is, how to configure it, and what it deliberately does
not cover.

Two companion documents, plus the user guide
([Sandboxing](website/sandboxing.md): pick a posture, what commands can reach):

- [`docs/design/sandbox-boundary.md`](design/sandbox-boundary.md) — the design
  record: why each decision was made, which bugs forced it, and what was tried
  and rejected. Read it before changing anything here.
- `tests/sandbox_audit.cpp` — a runnable report of what your host actually
  enforces. Build and run it; it prints the table in [Capabilities](#capabilities)
  for your machine rather than for ours.

---

## The one property

**An approved command must not be able to read a credential it was never
granted, and must not be able to write outside the workspace.**

Everything below serves that. The failure mode this subsystem is built around is
not "the user set a switch wrong" — it is **a boundary that reports itself as
active while enforcing nothing**. jibe shipped exactly that once (issue #21:
`sandbox: active` while every command died on a `uid_map` denial), which is why
so much of the design is about *measuring* rather than *claiming*.

---

## Quick start

| you want | do this |
|---|---|
| see what is enforcing right now | the startup banner, or the Sandbox settings pane |
| tighten everything at once | Sandbox pane → **Posture** → `hardened` |
| stop anything phoning home | Posture → `airgapped` |
| let commands reach only some sites | Network → **Allowed hosts** → `github.com`, `*.npmjs.org`, … |
| a build that breaks under the filter | Posture → `permissive` (keeps the mount walls) |
| turn it off entirely (no session, nothing confined) | `--sandbox off` |

Settings persist as you edit and apply **on the next launch** — see
[Why the policy is sealed](#why-the-policy-is-sealed).

---

## Engine

The engine is [mudbin](https://github.com/seamanticist/mudbin), linked in as a
library: namespaces where the host allows them, plus Landlock, seccomp-bpf and
cgroup2. It needs Landlock ABI 12 (Linux 7.4); below that its compiler refuses
every policy, so jibe refuses to start under `--sandbox on` (the default) and
names the reason. Phase 6 also confines jibe itself: see the session in
docs/website/sandboxing.md and include/jibe/session/session.hpp.

### What a command sees

The session builds each command's view once, at startup, while it can still
mount: the system roots read-only, the workspace, the trust pins read-only, a
minimal `/dev`, and the session's own `/tmp`. Every command enters a copy of that
view; nothing else of the host is there. In it:

- `/proc` is the command's own and lists its own processes only, so `ps`, `$$` and
  `/proc/self` agree. A command cannot see jibe or another command. How: a second
  small process beside the harness makes it and puts it there before the command
  starts (`mudbin/src/linux/proc_maker.cpp`). It is told whose processes and into
  which view, and never touches jibe's own. Without it no command runs.
- `$HOME` secrets (`~/.ssh`, `~/.aws`, ...) are not in the view at all.
- A secret in the workspace (`.env`, `*.pem`) is an empty read-only file dated
  1970: its name stays visible, nothing else about it.
  When the name is a link, the file it leads to is the secret: that one is
  masked, whatever it is called.
- A secret created after the session started is hidden before the next command
  starts, from that command and from those already running: opening it says
  "permission denied". Nothing beside it changes. jibe follows the file, so
  renaming, moving or hard-linking it does not help, and jibe's own file tools
  refuse it too.
  - `rm` and `mv` work on it (jibe makes the call, see "Syscall brokering"). A
    command cannot write to it; it can remove it and make a new one.
  - `git add -A` stops at it with an error unless it is ignored, rather than
    committing it.
  - A secret in a folder of yours that is closed even to you (mode 000) is hidden
    too, before a command can open the folder. jibe's harness holds one
    capability for this, `CAP_DAC_READ_SEARCH`, asleep except while it looks for
    secrets. It only reads, only reaches files you own, and commands do not get it.
  - Not covered: a secret made while a command runs, for that command, until the
    next one starts (it could not use a key it just made otherwise); a copy made
    outside the sandbox; and a secret renamed before jibe started.
  - jibe follows up to 4096 such files (or half the open-file limit, if lower).
    Past that, or when one cannot be hidden, no command runs until a restart.
  - How: a small process started beside the harness mounts an empty file over it
    in the commands' view (`mudbin/plan/masker.hpp`). The harness itself cannot
    mount. That process can cover a file and nothing else; it shares code with the
    one for `/proc`, but no process and no rights.
- Ptys work (`pexpect`, `script`), on a `/dev/pts` private to the session; not
  under the Strict syscall mode. Your own terminal is never reachable.
- `/tmp` is shared by every command of the session. It is a folder on disk,
  `~/.cache/jibe/tmp/<session>` (`$XDG_CACHE_HOME` counts, unless it is inside
  the workspace), with no size cap of its own. jibe removes it at the end, or at
  the next start after a crash. The folder that holds every session's is covered
  for jibe and its commands alike, so one session never sees another's. Deleting
  it while jibe runs makes commands stop with a message: restart jibe. The
  `read`, `write` and `edit` tools use the same folder.
- A write-protected file (`.git/config`, a hooks folder) loses its protection
  when something outside the session replaces it, as `git config` or `git push -u`
  in another terminal does. jibe cannot put it back, so no command runs until jibe
  is restarted. A command already running at that moment is not stopped.
- The external editor (^E) is not a command: jibe runs it itself, under its own
  confinement.

### Availability is a probe, not a `which`

`available()` forks and attempts the real `uid_map` write, then checks the
Landlock ABI against mudbin's floor. At startup jibe also compiles the shipped
posture once: a host that can build *some* wall but refuses this policy is a
startup fact stated in the banner, not a failure on every command. A
capability that reads as present but fails on use is how `sandbox: active`
came to mean nothing.

---

## Postures

Twenty-eight individually-correct switches is still the wrong thing to hand
someone who wants "tighter than this". The **Posture** row is a preset that
writes every other row:

| posture | what it is | what it costs |
|---|---|---|
| `permissive` | mount walls only | no syscall filter, no memory/cpu/time caps |
| `balanced` | the default, byte for byte | network is filtered, not open: the box has its own namespace and reaches the internet through a proxy jibe serves (no host loopback, no LAN, no cloud metadata, no tailnet) |
| `hardened` | every wall mudbin can build | a build needing an unusual syscall may fail |
| `airgapped` | hardened + no network at all | `git push`, `npm install`, `curl` all stop working |
| `custom` | not selectable | what the pane *reports* when the rows match no preset |

**A preset survives a restart.** Picking `airgapped` and relaunching shows
`airgapped`, not `custom` — which was not always true. Two bugs made it lie,
both fixed and both pinned by `tests/sandbox_preset_roundtrip_test.cpp`,
which applies every preset (and every switch between two), writes the real
settings file, loads it as a launch does, and names any field that did not
survive:

- the loader's range check read every positive 64-bit value (`memory_mb`)
  as out of range and reset it — so `hardened` and `airgapped`
  came back without their memory cap;
- the pane read **locked** rows back into the config. A locked row shows
  what the *engine* enforces (Scope IPC is always on), and
  writing that display into the config turned `permissive` into `custom`
  the moment it was picked.

If an older build saved `hardened` or `airgapped` for you, pick it once more
and it will stick.

**`permissive` keeps the fork-bomb cap.** It drops memory, CPU, file-descriptor
and time limits, because the right ceiling for those is a property of the
machine and a wrong guess turns a working `cargo build` into an OOM kill that
looks like jibe's fault. `max_procs` is the exception the field comment
already argued for: there *is* a number safe everywhere (no build needs 4096
concurrent processes; `:(){ :|:& };:` wants millions). It used to be zeroed
along with the rest, and `0` means *unlimited* at the boundary — mudbin sets
no rlimit and no `pids.max` at all — so permissive shipped an unbounded fork
bomb. That is the exact finding `tests/sandbox_audit.cpp` was written for,
reintroduced through a preset. Permissive means "the walls are off", not "the
machine is forfeit".

### What the label asserts — and what it doesn't

`detect_posture` is a fixpoint test, so a field `apply_posture` does not *write*
is outside the posture's definition by construction. Three such fields are
genuinely enforced: `write_paths`, `allow_ports` and `allow_hosts`. A config
can therefore read **Hardened** while carrying extra grants you added.

That is deliberate — invariant 3 below says a preset never touches your path
lists, because wiping a project's `read_paths` when you *tried* a preset would
make presets hostile to explore. So read the label as **"the walls this preset
sets are in force"**, not "this is all there is". The pane shows all 28 rows for
exactly this reason (invariant 1): the label summarises, the rows are the truth.
Pinned by `sandbox_pane_test` so the reading is on the record rather than
inferred.

`airgapped` is the one worth singling out: it is the only configuration where
the admission in [Threat model](#threat-model) — *read access plus network is
read plus exfiltrate* — stops being true.

Three properties make presets safe rather than a second source of truth:

1. **A preset writes the rows, it does not replace them.** All 28 stay visible
   and editable. A preset that hid the detail would be another "sandbox:
   active" — a label standing in for a boundary you can no longer inspect.
2. **The label is derived, never stored.** `detect_posture()` asks
   `apply_posture()` what each preset would produce and compares. A stored field
   would drift the moment you edited one row, and the pane would claim
   "Hardened" for a config that is not. Deriving it means the label can only be
   right, or `Custom`.
3. **A preset never touches the engine or your path lists.** Picking `hardened`
   on a host where mudbin cannot start must not silently switch backends, and
   wiping your project's `read_paths` because you tried a preset would make
   presets hostile to explore.

---

## Allowed hosts

With Access at `full`, every connection goes through jibe's proxy, which
already refuses loopback, private ranges, link-local and cloud metadata. The
**Allowed hosts** row narrows it further, by name:

| entry | matches | does not match |
|---|---|---|
| `github.com` | `github.com` | `api.github.com`, `github.com.evil.io` |
| `*.github.com` | `api.github.com`, `a.b.github.com` | `github.com` itself, `evilgithub.com` |

- **Empty means any public host** — today's behaviour, and the default. The
  row says so ("any public host · Enter to restrict").
- **`*.x` is strictly under `x`.** List both `github.com` and
  `*.github.com` if you mean both; the editor reminds you, and the pane
  warns when every entry is a wildcard.
- **IP addresses are never allowlisted.** Once a list is set, `curl
  https://140.82.x.x` is refused — otherwise every name rule could be
  bypassed with the address.
- **Checked on the name the command asked for,** before resolution, and the
  proxy then resolves that same name itself. A command cannot steer it with
  DNS, `--resolve` or a forged `Host:` header, and an allowed name that
  resolves to `10.0.0.1` is still refused by the address filter.
- **Paste a URL and it is trimmed to its host** (`https://GitHub.com/x` →
  `github.com`); the editor shows "saved as …" under it. `.npmjs.org` is
  read as `*.npmjs.org`. A bare `*`, `*.com`, a wildcard that is not the
  first label, an IP, or anything that is not a host name is rejected with
  the reason, and dropped on close.
- **The pane and the proxy share one rule** (`netproxy::normalize_host_entry`),
  so what the editor accepts is exactly what is enforced. A hand-edited
  `settings.json` entry the rule rejects is named in a warning, and a list
  where *every* entry is invalid blocks everything rather than widening to
  "any host".
- **Proxy-aware clients only.** curl, git, pip, npm, python's urllib and
  node's `fetch` all honour the proxy variables jibe sets. A tool that
  ignores them gets **no network**, never an unfiltered one — the kernel
  rule underneath only lets it reach the proxy.

The model is told the list: the system prompt names the allowed hosts and
the `*.` rule, and a refused command (curl's `CONNECT tunnel failed`,
python's `Tunnel connection failed`, a `403` from the proxy) gets a
`[sandbox]` note listing what *is* reachable, so it picks an allowed mirror
instead of retrying.

Saved as `sandbox.allow_hosts` in `settings.json`:

```json
"sandbox": { "net_mode": 0, "allow_hosts": ["github.com", "*.github.com", "registry.npmjs.org"] }
```

---

## Capabilities

What a policy compiles to, per capability. Run `sandbox_audit` for your host.
On Linux with mudbin, every wall exists:

```
=== everything the pane can ask for
  filesystem.read        strong  mount-ns
  filesystem.write       strong  mount-ns
  filesystem.exec        strong  landlock
  network.isolation      strong  netns+loopback
  process.isolation      strong  userns+pidns
  syscall.filter         strong  seccomp-bpf
  resource.memory        strong  cgroup2 memory.max
  resource.cpu           strong  cgroup2 cpu.max
  resource.pids          strong  cgroup2 pids.max
  privilege.drop         strong  no_new_privs+empty bounding set
  device.isolation       strong  dev allowlist
  host.kernel_isolation  NONE    process-backend, kvm available
```

**A host that lacks one of these walls is refused, never given a weaker box.** jibe will not start
without Landlock ABI 12, seccomp, and user, pid, mount and network namespaces (Ubuntu 24.04's
AppArmor default denies the first of those namespaces to unconfined programs), and it says which
one is missing. The same holds for each command: jibe looks at the host again every few seconds,
and a command that could not get every wall does not run.

Memory and process caps are the exception, because many hosts delegate no cgroup. Without one they
fall to rlimits, and the pane says `partial`. A session that started with a cgroup keeps that
promise: if one can't be made later, the command is refused.

---

## Secret masking

Credential files are masked — bound over with an empty file — whether or not you
configure anything. This is not optional, and that is the point: a control you
can switch off to make your build work is a control that is off.

Three sources, in order of how much they are your business:

1. **`kAlwaysMasked`** — `$HOME` credential paths. `.ssh`, `.aws`, `.gnupg`,
   `.kube`, `.docker/config.json`, `.config/gh`, `.config/gcloud`, `.azure`,
   `.netrc`, `.npmrc`, `.pypirc`, `.cargo/credentials`, `.git-credentials`, and
   jibe's own credentials, memory and past threads, wherever `$JIBE_HOME`,
   `$JIBE_CREDENTIALS_DIR` or `$JIBE_THREADS_DIR` put them. Not configurable. To
   let the model study an old thread, copy it into the workspace. A forked thread
   can read its parent's transcript, with `read` only.
2. **`kAlwaysMaskedNames`** — credential *basenames*, found by walking the
   workspace to `mask_scan_depth`. Not configurable except for the depth.
3. **`deny_paths`** — whatever you add in the pane's **Masked** row. Applied
   last, so an explicit deny of yours cannot be undone by one of ours.

### Why the walk exists

A basename rule cannot become a mount without knowing where the file is. Masking
only `<workspace>/.env` missed `services/api/.env`, which is where it actually
lives in any monorepo.

The walk is **bounded** (`mask_scan_depth`, default 3) because it runs on every
spawn — an unbounded scan of a large tree would put a full directory walk in the
latency path of every shell command. It skips `.git`, `node_modules`, `target`,
`build`, `.venv`: reliably enormous *and* not where credentials legitimately
live. Directory symlinks are not followed.

### Name rules vs suffix rules

Entries are exact basenames (`.env`, `.npmrc`, `id_ed25519`, `credentials.json`)
except those marked with a leading `*`, which match by suffix (`*.pem`,
`*.tfvars`).

The marker is **explicit rather than inferred from shape**. Inferring "starts
with a dot, no second dot" looks tidy and silently promotes `.env` and `.npmrc`
to suffixes — so `prod.env` and `scoped.npmrc` start being masked as a side
effect of adding an unrelated entry. Widening a security rule by accident is as
bad as narrowing one, and nobody reviewing the list would see it.

---

## Syscall brokering

The sandbox does not only *filter* syscalls — for two of them it **decides at
runtime, with the arguments in hand**. `ptrace` and `kill` are brokered through
seccomp user-notification: a self-`PTRACE_TRACEME` is allowed, `PTRACE_ATTACH` to
pid 1 is denied, and the process keeps running either way instead of being killed.

A command may signal any of its own processes, so `pkill`, `timeout` and `make` work.
It cannot signal jibe, jibe's helpers or another command: each command has a process
space of its own, in which those have no number, and its Landlock layer refuses
signals out of it as well. The broker lets a `kill` on to the kernel only from such a
space, and never to pid 1 (it holds the command's box together) or to everyone (-1).
As in any shell, `pkill -f text` can hit the very shell whose command line has the text.

That turns the sandbox from a filter into a capability system — "may you ptrace
**this** pid" rather than "may you ptrace".

In a session, removes and renames (`unlink`, `rename` and their variants) go
through it too, for one case: the kernel refuses both for a hidden secret,
because the mask is a mount. When one side of the call is such a secret, jibe
makes the call itself, on its own copy of the path, within the workspace. All
others continue to the kernel unchanged (`secret_moves.hpp`). With the syscall
filter set to off there is no broker, and `rm` of a hidden secret says "device or
resource busy".

### Why the broker is small, and must stay small

seccomp user-notification is the sharpest footgun in Linux sandboxing, and the
kernel documentation says so outright. Two hazards, both structural:

1. **TOCTOU on pointer arguments.** A notification carries the syscall's
   *register* values. A pointer names memory in the guest, and the guest has
   other threads — it can rewrite that memory between our read and the kernel's
   act. Reading a path out of the guest and then allowing the call is a
   vulnerability, not a feature.
2. **`CONTINUE` is not a decision.** It re-runs the syscall with stale checks
   after the supervisor answers.

mudbin refuses both: the decision is allow/deny only, and the request carries no
path field. **Policy decides from scalars alone.** Any rule wanting a path belongs
in landlock, where the kernel resolves it.

A syscall qualifies for brokering only if all three hold: a scalar argument
carries the decision, a flat deny is sometimes wrong, and a flat allow is
sometimes wrong. That is why the list is two entries long.

---

## What runs sandboxed

| process | filesystem | network |
|---|---|---|
| `shell` tool, git, lifecycle hooks | workspace rw; secrets masked | per your Network setting |
| code blocks you run yourself (`^G` on a block) | **not sandboxed**: these are you, at your terminal | — |

---

## The trust-handoff gate

The sandbox confines the **process**. It cannot see the escape that matters most
in practice:

> the agent writes a perfectly ordinary file, inside the workspace it is allowed
> to write, which something **outside** the sandbox executes later.

A `.vscode/tasks.json`, a git hook, a venv interpreter, a `.envrc`. By the time
VS Code runs that file there is no sandbox in the picture at all. Pillar
Security's July 2026 series reproduced this across Cursor, Codex, Gemini CLI and
Antigravity — in almost none of them did the agent break the sandbox.

So the gate sits on the **tool call**, before the bytes land, on both
authoring tools: `write` and `edit`. Auto memory's files (`.jibe/MEMORY.md`,
`.jibe/memory/<name>.md`) are notes, not something a host runs, so they are
exempt; the rest of `.jibe` is not.

| policy | behaviour |
|---|---|
| `refuse` (default) | the call fails with a message naming the mechanism and the alternative; existing files are also bound read-only for shell commands |
| `warn` | the write happens and is recorded in the feed; no read-only binds |
| `allow` | no gate; still recorded in the feed |

`refuse` is the default because this is not a "might be risky" prompt. The cost
of a false negative is an escape; the cost of a false positive is one declined
tool call that tells the model exactly what to do instead.

The feed records **allowed** handoffs too. A feed that only listed refusals would
go blank exactly when you have turned the gate off — which is when you most need
to see what the agent is authoring.

`--sandbox off` disables this too. "Off" has to mean off.

Shell writes are caught by observation: the trusted paths are snapshotted before
the command and compared after it, under every policy. A **Also writable** entry
does not lift `refuse` for a trusted path; the gate and the binds judge the
path's shape only.

### Paths the gate covers

Editor tasks, venv interpreters, shell and login init,
daemon sockets, and **other agents' config**: a project
`.mcp.json` or `~/.claude.json` (Claude Code), `.codex/`, `.gemini/`,
`.junie/`. Each of those names commands the other agent starts, outside any
sandbox of ours, the next time it opens the folder. Git paths are covered too,
but by their own switches: see the next section.

---

## Git

git runs programs named by the repository: hooks, `core.fsmonitor`, filter and
diff drivers, `core.sshCommand`, credential helpers. They run on the host, the
next time anyone runs git there. Git paths are therefore decided by four
switches under **Host Handoff**, never by the Trusted files policy. Every
posture turns all four on.

| switch | config key | effect when on |
|---|---|---|
| Git hooks read-only | `git_hooks_ro` | `hooks/` of every git dir and the in-workspace `core.hooksPath` dir are refused by the file tools and bound read-only (a dir mount, so a new hook fails too) |
| Git config read-only | `git_config_ro` | `config`, `config.worktree`, `commondir`, `info/attributes`, and in-workspace files the config names (fsmonitor, filters, textconv, sshCommand, credential helper, included files), refused and bound read-only |
| Pin git dirs | `git_pin_dirs` | each git dir is a mount point, so a rename fails with `EBUSY` and cannot carry the config off its binds; under the strict syscall mode (`hardened`, `airgapped`) a nested repo's worktree is pinned too |
| Report new repositories | `git_report_repos` | a git dir created during a command, with a live hook or config targets, is recorded in the feed; it is bound from the next command on |

**What counts as a git dir.** `.git`, each `.git/modules/<name>` at any depth,
and any directory git would treat as a bare repository (`HEAD`, `objects/`,
`refs/`), whatever its name. A linked worktree's `commondir` is followed to the
config it names. Everything else in a git dir (`HEAD`, `index`, refs,
`packed-refs`, `COMMIT_EDITMSG`) stays writable: git rewrites those by renaming
a lock file over them, which a read-only bind would break.

**Off** means the write lands and is still recorded. The four switches are
independent of each other and of `handoff`.

### Guarded git commands

`git_guarded` lists commands refused before they run, for `shell`.

- An entry is `git` plus at least one word; whitespace is collapsed, and quotes
  and shell operators are refused (`normalize_git_rule`), both in the pane and
  when a hand-edited settings file is loaded.
- Matching (`git_command_matches`) works on shell words at command position:
  after `;`, `&`, `|`, `(`, `)`, a newline, a `VAR=value` prefix or a wrapper
  (`env`, `command`, `exec`, `nohup`, `time`, `sudo`). git's global options are skipped,
  with their value where they take one. The entry's words must then appear in
  order as the subcommand's positional words; an entry word starting with `-`
  matches any option of that command (`--opt` or `--opt=value`).
- Standards: `git config` for `permissive` and `balanced`; `hardened` and
  `airgapped` add `git lfs install`, `git submodule`,
  `git clone --recurse-submodules`, `git init --template`,
  `git clone --template`, `git remote add` and `git remote set-url`.
- A config matches a posture when the list holds at least that posture's
  standard; extra entries never make it `custom`. Switching postures keeps the
  extras. A settings file with no git keys takes the list of the posture it
  matches.

The guard reads text, so an alias, a variable or `sh -c "$x"` gets past it. It
states intent; the read-only binds are the wall.

### The git review card

The binds stop writes to git files that exist. A shell command can still
*create* one where no bind reaches, or where the switches are off. After each
shell call, the trusted-file review lists files the command created inside an
existing git dir (`ToolOutput::git_undoable`). A non-empty list holds the
settled result from the model, and the turn waits in `AwaitingPermission`:

- `y` (`GitReviewAllow`) releases the result unchanged.
- `n` or Esc (`GitReviewUndo`) closes the card and runs the undo on a worker;
  the result stays held until `GitReviewUndone` appends what was removed and
  what could not be, with a note that the operation is prohibited.
- Quit undoes too, through the `RemoveGitFiles` effect, which runs before the
  quit. A pending task would be dropped when the pool shuts down.
- Cancelling the turn, a new thread, or loading a thread drops the card and
  the hold; the files stay and the feed has them.

The undo (`handoff::undo_git_files`) deletes a path only if it is still a
regular file (not a symlink), its resolved path keeps its name and is inside a
git dir. That holds even if a process left running swapped a directory for a
link. Files modified or deleted in a git dir, and new repositories, stay
feed-only: there is no old copy to restore, and `git init` in a subdirectory is
ordinary work.

The card is raised under every Trusted files policy, but only by the
interactive session. `jibe run` records the same
writes in the feed without holding the result. `PostToolUse` hooks run on the
result before the card is answered.

### jibe's own git

The `@` picker's file signals (`status`, `log`) and checkpoints (`add -A`,
`write-tree`, `commit-tree`, `read-tree`, `checkout-index`, `diff`) go through
`sandbox::run_git_confined`. With a sandbox active, they run inside it, rooted
at the repository's toplevel even when jibe started in a subdirectory. If
the sandbox cannot wrap the call, it is refused, never run on the host. Repo
discovery (`rev-parse --show-toplevel`) runs on the host with fsmonitor and
hooks off and `safe.bareRepository=explicit`: it runs no configured program.

With no sandbox, every call carries overrides through `GIT_CONFIG_COUNT` /
`GIT_CONFIG_KEY_n` / `GIT_CONFIG_VALUE_n`:
`core.fsmonitor=false`, `core.hooksPath=/dev/null`,
`safe.bareRepository=explicit`, `log.showSignature=false`, and for every
filter driver any config scope or initialised submodule defines, empty
`clean`, `smudge` and `process` plus `required=false`. Checkpoint commits pass
`--no-gpg-sign` and diffs `--no-ext-diff --no-textconv`. The driver lookup is
cached per repository and redone when the global, system or any repo or
submodule config, `.gitmodules` or a `.git` changes size or mtime; included
config files are not watched. This narrows what runs; it is not a wall.

Checkpoint restore reads the tree with `read-tree --reset` over a copy of the
index, so `checkout-index -f` rewrites only changed files. A changed file that
is read-only in the sandbox (a hook, or a trusted file under `refuse`) cannot
be restored, and the restore fails.

---

## The agent cannot loosen its own box

A sandbox that the sandboxed agent can reconfigure is a suggestion. Ona showed
the chain against Claude Code in 2026: the denylist matched a *command name*,
the agent ran the same binary under another path, and when that was blocked too
it turned the sandbox off with the tool parameter that existed for retrying
unsandboxed. jibe closes each link:

- **No wall looks at names.** Landlock, seccomp and the mount tree act on the
  file and the syscall, so `/proc/self/root/bin/sh`, `ld.so /bin/sh` and a copy
  of `sh` in `/tmp` hit the same rules as `sh`. `sandbox_live_check` runs each
  spelling against a write outside the workspace.
- **No way out for the model.** No tool has a "run unsandboxed" argument
  (`toolset_e2e_test` fails if one appears). A blocked command is reported as
  blocked; only you change the posture, in the Sandbox pane, and it applies on
  restart.
- **jibe's own config is read-only to everything it runs.** `~/.jibe`
  (`$JIBE_HOME`) holds `settings.json` — the sandbox policy itself — and
  `hooks.json`, which runs without an approval prompt because of where it
  is. `state/` is the approval store. The file
  tools (`write`, `edit`) refuse
  to write, delete or move anything in there **under every Trust handoff
  setting, `allow` included**, through a symlink too; so do the stores and
  `$JIBE_STATE_DIR`, `$JIBE_CREDENTIALS_DIR` and `$JIBE_CACHE_DIR` point at. Inside the box it is read-only (or
  invisible) wherever a writable bind would otherwise reach it — the workspace
  at `$HOME`, a write path you added, a `$JIBE_HOME` under `/tmp` — with the
  memory, credential and thread masks inside it kept.

The project's `.jibe/` is not in that list. What can *run* from it (servers,
hooks, agents) is gated by a content-hash approval that lives in the user
store, so a cloned repo cannot vouch for itself; it stays an ordinary
trust-handoff path.

Without a mount namespace the in-box read-only bind is absent (the same caveat
as the handoff binds); the native gate and handoff detection still run there.

---

## Telling the model

A model that does not know it is sandboxed **misdiagnoses every wall it hits**.
`EPERM` becomes "your corporate proxy is blocking this"; a blocked connect becomes
"check your firewall". The agent then either sends you chasing a phantom or
retries a call the kernel will never allow.

Two mechanisms, and the second matters more:

1. **The system prompt** gets a stanza in `<environment>`, next to the OS and
   shell — it is the same class of fact. It states what is *allowed* (not just
   what is blocked), because a denial list invites probing the edges while
   "write here" tells the model where to work on the first try.
2. **The error gets annotated.** The prompt is thousands of tokens away by the
   time a `Permission denied` arrives; the model is looking at the output. A
   failed command whose output looks like a wall gets a `[sandbox]` note naming
   the cause and forbidding the two wrong moves — do not retry unchanged, do not
   blame the firewall.

## What the sandbox stopped

The Sandbox pane footer lists what was blocked this session, newest first:
brokered syscalls (`ptrace PTRACE_ATTACH pid=1`) and, since step 5 of the
roadmap, **files**. When a command fails on `Permission denied` or `Read-only
file system`, the paths in its output are recorded — but only those you could
have written yourself, so a refusal caused by the file's own mode does not show
up as the sandbox's. That is the path to add in Settings → Sandbox, if adding it
is what you want.

mudbin also asks the kernel to audit the
command's own denials (`LANDLOCK_RESTRICT_SELF_LOG_NEW_EXEC_ON`); with auditd
running, `ausearch -m LANDLOCK_ACCESS` has the exact record. Reading it needs
root, which is why the footer uses the command's output instead.

Only on failure, and only when the output matches. A note on every command is
noise the model learns to skip, which is how an explanation stops working.

---

## Why the policy is sealed

The pane writes to disk for the **next** launch. Restart is the apply step.
Everything else in jibe applies live; this is the one exception.

A boundary that can move mid-session only ever moves usefully in the loosening
direction — and loosening cannot be undone, because re-tightening does not
un-read a key that already left. It would also make the sandbox unauditable: two
commands in one session would get two different walls, with nothing recording
which got which.

The pane says so, and — since the promise is checkable — it *checks* rather than
asserts. `restart_outcome()` reports when the next launch will **not** deliver
what the rows describe:

| state | footer |
|---|---|
| clean | `applies on restart, verified against this host` |
| will not compile | `will NOT apply on restart · <reason>` |
| engine refused | `mudbin cannot start on this host · jibe will refuse to start` |
| degraded | `applies on restart, but this host cannot enforce: …` |

---

## Threat model

**Stops:** an approved command reading `~/.ssh/id_rsa`, `~/.aws/credentials` or a
workspace `.env`; writing outside the workspace; forking a bomb; exhausting host
memory; ptracing another process; mapping W+X pages; reaching the network when
you said not to; reaching the HOST's own loopback services, the LAN, cloud
metadata (169.254.169.254) or a tailnet even when the network is on; the agent
authoring a file your host later executes.

**Does not stop:**

- **Exfiltration to the open internet — unless you list hosts.** With network
  on and **Allowed hosts** empty, a command that can read can also send, to
  any public address. The proxy refuses private ranges, so the blast radius
  never includes your own machines. Set [Allowed hosts](#allowed-hosts) and it
  can send only to those names (and anything a listed host will relay). This
  is why the default read set is narrow rather than convenient, and why
  `airgapped` exists.
- **A proxy bug.** The private-range refusal is policy code in jibe, not a
  kernel rule, so its strength is that code being right. What the KERNEL
  guarantees is the part underneath: without a descriptor from the supervisor
  the box has no route off its own loopback, so a bug there fails closed
  (connection refused) rather than open.
- **Secrets deeper than `mask_scan_depth`,** or inside a skipped directory. The
  bound is a setting, so the trade is yours.
- **Credential names we do not know about.** A secret in `config.local.yaml` is
  invisible to a basename list.
- **Kernel-level escape.** The command shares your kernel. A kernel LPE defeats
  every process backend, which is what `host.kernel_isolation: none` means.
- **jibe's own API traffic.** In-process, never crosses the boundary.

---

## Verifying

Three layers, deliberately:

| | what it proves | run it |
|---|---|---|
| `sandbox_audit` | what your host enforces, per capability | `cmake --build build --target sandbox_audit && ./build/sandbox_audit` |
| `sandbox_live_check` | the child actually experiences it — spawns real commands and reads the results | `cmake --build build --target sandbox_live_check && ./build/sandbox_live_check` |
| `exec_exit_probe` | any command list, through the exact shipped spawn path | `./build/exec_exit_probe /tmp/ws on 0 cmds.txt` · `PROBE_DUMP=1` prints the sandbox argv · `PROBE_ALLOW_HOSTS=a,b` sets the host list |
| the ctest suite | every table-level and reducer-level property, plus every preset through a real restart | `ctest --test-dir build -R 'sandbox\|netproxy'` |

The middle one exists because the gap between "the plan says X" and "the child
experiences X" is where real bugs live. A missing `mremap` in the syscall profile
once made `curl` report "out of memory" on a machine with free RAM — every
table-level test passed while `realloc()` failed in the guest.

The startup banner states the backend, and it is a capability probe rather than a
claim:

```
jibe: sandbox: active (mudbin)
```

---

## For contributors

Read [`docs/design/sandbox-boundary.md`](design/sandbox-boundary.md) first. The
rules that matter most:

- **Never call `set_config` outside startup.** If you need to, the design is
  wrong — change the design, not the call site.
- **Do not declare a control that is not wired end to end.** A row id, a struct
  or a message for an unbuilt feature reads as shipped to the next person. This
  has caused three separate bugs here: `kSbMode`, the handoff row that enforced
  nothing for months, and the two feed types that existed before their producers.
- **A new pane row needs an entry in the per-backend table and a lock reason.** A
  row with no honest answer for one backend is not ready.
- **Anything written in the present tense derives from `HostFacts`, never from
  `Config`.** The config is what the user *wants*; only `HostFacts` knows what
  they *have*.
- **Prove enforcement in the child, not in the table.**
