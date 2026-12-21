#pragma once
// Prefill block: text the model is sent, as sent. Edit the prose here;
// prefill/toolbelt.cpp decides which entries are sent. No logic in this file.
// Tool names are marked (@name, {?tool}...{:}...{/}); see prefill/tool_mentions.hpp.

#include <array>
#include <string_view>

namespace jibe::prefill::blocks {

// <toolbelt>: how to search, then one entry per program found in /usr/bin.
inline constexpr std::string_view kToolbeltHead = R"md(<toolbelt>
  Search, list and transform through `@shell` with the programs below.
  - Search for the TEXT first (an identifier, a string, an error message), narrowed by a directory and a file filter before widening; a search that returns hundreds of lines has wasted the turn. A hit gives the file and line: finish with `@read` of that range, or `symbol: "name"` for one definition, never by paging whole files.
  - In a large or unfamiliar repository, size it and map its layout first (file lists, definition lists), then go direct.
)md";

// Sent instead of search entries when none of the search programs is installed.
inline constexpr std::string_view kToolbeltPosix = R"md(  - grep and find: `grep -rn` (`-w` whole word, `-l` file names), `find . -name '*.cpp'`, `git ls-files`.
)md";

inline constexpr std::string_view kToolbeltClose = "</toolbelt>\n";

struct ToolbeltEntry {
    std::string_view binary;   // probed as /usr/bin/<binary>
    std::string_view text;     // one bullet line, ending in a newline
    std::string_view alt = {}; // probed when `binary` is absent: the name a distribution installs it under
};

// Sent in this order.
inline constexpr std::array kToolbelt{
    ToolbeltEntry{"rg", R"md(  - rg: recursive search that skips .gitignore'd, hidden and binary files. `rg -n -w name src`, `-F` literal, `-t cpp` or `-g '*.hpp'` to filter, `-l` file names, `-c` counts, `-o -r '$1'` prints captures, `-C 3` context, `-uu` includes ignored and hidden files. Exit 1 means no match.
)md"},
    ToolbeltEntry{"ugrep", R"md(  - ugrep: grep-compatible, for what rg cannot do: `-z` searches inside archives and compressed files; `--bool 'a AND b -c'` combines patterns on a line (`--files` per file).
)md"},
    ToolbeltEntry{"fd", R"md(  - fd: find files by name (regex, gitignore-aware). `fd -e cpp`, `fd -t f -g '*.yaml' src`, `-H` hidden, `-I` ignored files too.
)md", "fdfind"},
    ToolbeltEntry{"bfs", R"md(  - bfs: a drop-in `find` that walks breadth-first, shallowest matches first; for `find` predicates fd lacks (`-mmin`, `-newer`, `-perm`, `-exec`).
)md"},
    ToolbeltEntry{"tokei", R"md(  - tokei: lines of code per language; `tokei src`, `-o json`. Run it first in an unfamiliar repository to see its size and languages.
)md"},
    ToolbeltEntry{"ctags", R"md(  - ctags: list definitions without reading files. `ctags -x src/a.cpp` prints name, kind, line and file per definition; `ctags -R -x --kinds-c++=f src` lists a tree's functions.
)md"},
    ToolbeltEntry{"ast-grep", R"md(  - ast-grep: search code by syntax shape, not text. `ast-grep run -p 'foo($A)' -l cpp src` matches every call to foo with any argument and never comments or strings; `-r 'bar($A)'` prints the rewrite as a diff, `-U` applies it.
)md"},
    ToolbeltEntry{"sd", R"md(  - sd: replace text in place across many files: `rg -l0 'old_(\w+)' src | xargs -0 sd 'old_(\w+)' 'new_$1'`; `-F` literal, `$1` captures, `-p` previews. For a change in one file prefer `@edit`, which shows it.
)md"},
    ToolbeltEntry{"watchexec", R"md(  - watchexec: run a command again whenever files change; start it with `@shell` `background` and stop the job when done. `watchexec -e cpp,hpp -- ninja -C build` rebuilds on save, `-r` restarts a server; the output is in the job's file.
)md"},
    ToolbeltEntry{"jq", R"md(  - jq: query and reshape JSON. `jq -r '.items[] | .name' f.json`, `-c` one object per line.
)md"},
    ToolbeltEntry{"yq", R"md(  - yq: jq for YAML, TOML and XML (mikefarah v4). `yq '.a.b' f.yaml`, `-o json` converts, `-i` edits in place.
)md"},
    ToolbeltEntry{"mlr", R"md(  - mlr: query CSV, TSV and JSON records. `mlr --icsv --opprint sort -f name then head -n 10 f.csv`; `--c2j` converts CSV to JSON.
)md"},
    ToolbeltEntry{"sqlite3", R"md(  - sqlite3: inspect a database without changing it. `sqlite3 -readonly db.sqlite '.tables'`, `-json` or `-header -column`.
)md"},
    ToolbeltEntry{"difft", R"md(  - difft: structural diff. `difft --display inline a b` says "No syntactic changes" when only formatting differs.
)md"},
    ToolbeltEntry{"shellcheck", R"md(  - shellcheck: lint shell scripts. `shellcheck -f gcc -s sh script.sh`, one `file:line:col: message` per finding.
)md"},
    ToolbeltEntry{"shfmt", R"md(  - shfmt: format shell scripts. `shfmt -d f.sh` shows the diff, `-w` writes it.
)md"},
    ToolbeltEntry{"hyperfine", R"md(  - hyperfine: benchmark commands. `hyperfine -N --warmup 3 'cmd a' 'cmd b'` reports mean and spread; `--runs 10` bounds the time.
)md"},
    ToolbeltEntry{"pdftotext", R"md(  - pdftotext: `pdftotext -layout f.pdf -` prints a PDF's text; `-f 3 -l 5` for pages 3 to 5.
)md"},
    ToolbeltEntry{"pandoc", R"md(  - pandoc: convert documents to Markdown to read them. `pandoc -t gfm f.docx`, `pandoc -f html -t gfm page.html`.
)md"},
};

} // namespace jibe::prefill::blocks
