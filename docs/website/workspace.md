---
title: Workspace Boundary
description: Why filesystem tools refuse paths outside your project, and how to opt out.
nav_section: Tools
nav_order: 30
slug: workspace
---

jibe's filesystem tools only touch paths inside the workspace, which is the directory you launch in. Anything outside it (your home directory, system files, other projects) is refused. To widen it, pass `-w` / `--workspace DIR`.

## What's inside and outside

By default the workspace root is the current directory. The file tools (`read`, `write`, `edit`) check every path against it. A path that escapes is rejected before the tool runs (`src/runtime/main.cpp:1568`).

```bash
cd ~/code/my-app
jibe                          # root = ~/code/my-app
# read ../other-project/secret  → refused
```

## Widening the workspace

Point the boundary at another directory:

```bash
jibe --workspace ~/code/other-project
```

The path must be an existing directory, or jibe exits with an error.

The workspace is never your home directory or anything above it (`~`, `/home`, `/`): jibe refuses to start there, sandbox or not. Such a workspace would hold every dotfile, your credentials and jibe's own config.

Nor may it overlap jibe's own home (`JIBE_HOME`, `~/.jibe` by default, and any store moved with `JIBE_*_DIR`): not the same folder, not inside it, not above it. Commands may write the workspace; jibe's config is never theirs.

## Access boundary vs. active project

jibe tracks two roots. They are the same folder unless you widen the boundary.

- The **access boundary** is the gate above: the outermost path the tools may touch. `--workspace` moves it.
- The **active project** is the directory you launched in. jibe never changes directory away from it.

When you widen the boundary, **relative paths still resolve against the project, not the boundary**:

```bash
cd ~/code/my-app/web
jibe --workspace ~/code/my-app   # boundary = ~/code/my-app, project = ~/code/my-app/web
# read src/main.ts   → ~/code/my-app/web/src/main.ts
# shell: rg TODO     → runs in ~/code/my-app/web
```

These are anchored on the project:

- relative-path resolution
- the directory `shell` commands start in
- checkpoints
- the `@`-file picker and the symbol index

Auto memory lives in the project's `.jibe/MEMORY.md`: the nearest folder above the project with a `.git` (or another project marker), so `cd src && jibe` shares the repository's notes. That file is reachable even when it sits above the workspace boundary; nothing else there is.

The boundary is used only to *reject* paths. Absolute paths still work anywhere inside it, so you can reach a sibling package by naming it in full.

## Boundary vs. sandbox

The workspace boundary and the [sandbox](sandboxing.md) are separate layers, and both apply at once. The boundary governs jibe's own filesystem tools. The sandbox governs what spawned shell commands can reach.
