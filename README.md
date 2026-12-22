# cgtp

A minimal native terminal client for the Claude API, written in C.

cgtp is a chat client, nothing more: streamed replies, readable Markdown,
syntax highlighted code blocks and conversations that survive restarts. It
has no tools, no function calling, no MCP, no file or shell access and no
autonomous workflows.

Licensed under the GNU Affero General Public License v3.0 or later
(see `LICENSE`).

## Features

- Streaming replies over server-sent events, cancellable at any time
- Markdown: headings, bold, italic, inline code, fenced code blocks, lists,
  block quotes, links and tables
- Syntax highlighting for C/C++, Java and friends, JavaScript/TypeScript, Go,
  Rust, Python, shell, Ruby/PHP/Perl, Lua, SQL, JSON, YAML/TOML, diff, HTML, CSS
- Multiline input, scrollable history, Unicode (wide characters included),
  live terminal resizing, dark and light themes
- Conversations stored in SQLite with atomic transactions, a navigation panel
  to switch between and delete them
- Copy the last code block to the clipboard through the terminal (OSC 52)
- Rate limit handling with automatic, cancellable retries

## Requirements

- Linux (other platforms are not blocked by the design, but untested)
- A C compiler with C11 `<threads.h>` (glibc 2.34 or newer); the build fails
  clearly otherwise, it never falls back to pthreads
- Meson (>= 1.0) and Ninja
- Dynamically linked libraries: `libltdl`, `ncursesw`, `sqlite3` and `libcurl`
  (by default looked up in `/opt/curl8-quic`, see below)
- `git` and network access the first time you configure, to fetch the
  `prettyprint` subproject through its Meson wrap file

## Build

```sh
meson setup build                    # debug-friendly default (debugoptimized)
meson setup build-release --buildtype=release
ninja -C build
meson test -C build
```

`libcurl` is taken from `-Dcurl_prefix=/opt/curl8-quic` by default. Use
`-Dcurl_prefix=` (empty) to use the system library through pkg-config.

Only shared libraries are ever produced; Meson refuses `-Ddefault_library=static`
or `-Dprefer_static=true`. The `dynamic-linking` test inspects the built
artifacts to prove it.

Install and run:

```sh
meson setup build --prefix=$HOME/.local
meson install -C build
export ANTHROPIC_API_KEY=sk-ant-...
cgtp
```

The installation is relocatable: modules are found relative to the executable
(`<exe>/../lib/<multiarch>/cgtp`), then `$CGTP_MODULE_PATH`, then the compiled-in
install directory.

## Usage

```
cgtp [--config FILE] [--help] [--version]
```

### Keys

| Key | Action |
| --- | --- |
| Enter | send the message |
| Alt+Enter, Ctrl+J | new line (pasted text keeps its line breaks) |
| Ctrl+C | stop the running reply, otherwise quit |
| Esc | stop the running reply, otherwise toggle normal mode |
| Ctrl+N | new conversation |
| Ctrl+B | show/focus the conversation panel |
| Ctrl+L | redraw the screen |
| PgUp / PgDn | scroll history |
| Ctrl+Y | copy the last code block (or reply) to the clipboard |
| Ctrl+A / Ctrl+E / Ctrl+U / Ctrl+K / Ctrl+W | line editing |

Shift+Enter is not distinguishable from Enter in most terminals, so Alt+Enter
and Ctrl+J insert newlines instead.

Normal mode (after Esc) is vim-inspired: `j`/`k` scroll, `Ctrl+D`/`Ctrl+U` half
pages, `g`/`G` top/bottom, `y` copy code, `Y` copy reply, `[`/`]` previous/next
conversation, `/` start a command, `i` back to typing, `q` quit.

In the panel (Ctrl+B): `j`/`k` or arrows move, Enter opens, `d` deletes, `n`
starts a new conversation, Esc returns to the input.

### Commands

`/help`, `/new`, `/clear`, `/title TEXT`, `/delete`, `/retry`, `/model [NAME]`,
`/quit`.

### Configuration

Settings live in `~/.cgtp.conf` (or the file named by `CGTP_CONFIG` or
`--config`); see `data/cgtp.conf.example`. Environment variables override the
file:

| Variable | Setting |
| --- | --- |
| `ANTHROPIC_API_KEY` | API key (never hard-coded) |
| `ANTHROPIC_BASE_URL` | API endpoint |
| `CGTP_PROVIDER`, `CGTP_MODEL`, `CGTP_MAX_TOKENS` | provider, model, output limit |
| `CGTP_THEME`, `CGTP_STREAMING` | `dark`/`light`, `true`/`false` |
| `CGTP_DB` | database file (default `~/.cgtp.db`) |

The config and database live directly in the home directory because creating
directories would require POSIX calls; the application code only uses ISO C
and the libraries listed above.

### Clipboard

Copying uses the OSC 52 terminal escape sequence. Most modern terminals support
it (kitty, WezTerm, iTerm2, foot, Alacritty, xterm with `allowWindowOps`); inside
tmux enable `set -g set-clipboard on`.

## Architecture

```
cgtp (thin executable)
 └─ libcgtp_module.so   loader and module ABI (libltdl)
     └─ cgtp_app.so     controller, loaded at runtime
         ├─ cgtp_tui.so                       ncurses UI, Markdown, highlighting
         ├─ cgtp_provider_anthropic.so        loaded by name from `provider=`
         └─ libcgtp_{api,config,conversation,message,storage,stream}.so
```

- `src/` core libraries, `tui/` terminal UI, `providers/` provider ABI and the
  Anthropic implementation, `tests/` unit tests, `tools/` build verification.
- Modules export `cgtp_module_entry()` returning a versioned descriptor with
  `init`/`shutdown` and an interface table. The loader checks ABI version,
  module kind and interface version before use.
- The UI thread owns the terminal. A single C11 worker thread talks to the
  provider and communicates through a mutex/condition-variable queue.
- Paragraph wrapping uses the C API of
  [prettyprint](https://github.com/afranchuk/prettyprint), fetched through
  `subprojects/prettyprint.wrap` and built as a shared library.

## Tests

`meson test -C build` runs: rendering and input editing, message JSON
round-trips, SSE parsing with every chunking of a sample stream, the queue,
the provider interface, the request worker, configuration parsing, SQLite
persistence with forced transaction rollback, and the dynamic-linking check.
Run them under `/opt/valgrind` if available; they are clean.

## Security notes

Model output is stripped of control characters before it reaches the
terminal, so replies cannot inject escape sequences. API keys are only taken
from the environment or the config file and are never logged.
