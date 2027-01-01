# AGENTS.md

Guidance for automated coding agents and human contributors working on cgtp.
Read `PROJECT.md` for the original requirements; this file is the working
summary. License: AGPL-3.0-or-later (every source file carries an SPDX header).

## What cgtp is

A minimal native C terminal chat client for the Claude API. By default it is
NOT an agent: no autonomous workflows, no file access. The model only gets
files the user names with `@`. Tools are a closed, opt-in set (`src/tools.c`
and the tool modules). `/ide` and `/fleet` are explicit user modes: file
access only inside the project (`src/project.c`), programs only inside a
registered build root, never on the host, always approved. Never add a tool
that runs a program without that isolation, and do not add features nobody
asked for.

## Build, test, run

```sh
meson setup build                  # fetches the prettyprint wrap on first run
ninja -C build
meson test -C build                # render, core, storage, process, tools, sandbox,
                                   # clip-x11 (Xvfb), dynamic-linking
sh tools/check-dynamic.sh build    # same dynamic-linking check by hand
./build/src/cgtp --help
```

- Release build: `meson setup build-release --buildtype=release`.
- libcurl comes from `-Dcurl_prefix=/opt/curl8-quic`; `-Dcurl_prefix=` uses pkg-config.
- Run tests under valgrind at `/opt/valgrind/bin/valgrind` (no `VALGRIND_LIB`
  needed); `tools/valgrind.sh` stands in for the executable in the end-to-end
  tests. Sanitizers are unreliable on this riscv64 kernel (ASan crashes at
  startup); do not rely on them.
- Read and edit files with editor tools, not `cat`, `sed` or heredocs.
  Parallel agents each build in their own directory (`/tmp/cgtp-b-<name>`).
- The warnings must stay at zero for our code (`warning_level=3`).
- Live smoke test: point `ANTHROPIC_BASE_URL` at a local mock SSE server and
  set `CGTP_CONFIG`/`CGTP_DB` to throw-away files; never test with real keys
  committed anywhere.

## Hard constraints (do not break)

1. C99 baseline (`c_std=c99`); `src/depgraph.c` and its test are C11 by
   request. C11 `<threads.h>` is enabled with
   `-D_ISOC11_SOURCE`, not by raising the language standard. No pthreads,
   no detached threads. If threads are unavailable the configure step fails.
2. No POSIX APIs in application code: no `dlopen`, `mkdir`, `getcwd`,
   `fork`, `poll`, `strncasecmp`, `wcwidth`, signals. Use ISO C plus the
   allowed libraries. Display widths come from `tui/text.c`.
   (`-D_XOPEN_SOURCE` only appears through the ncurses pkg-config flags.)
   The single exception is the platform layer, `src/process.c` and
   `src/sandbox.c` (built with `-D_XOPEN_SOURCE=700`): child processes go
   through `posix_spawn` there, never `system()`, `popen()` or a shell.
3. Allowed third-party libraries: libltdl, ncursesw, sqlite3, libcurl, the
   `prettyprint` and `bittyhttp` (web front end, MIT) subprojects, the
   prebuilt `libdoldoc` (optional `doldoc` tool module, GPL-3.0-or-later),
   `libpcre2-8` (10.38 or newer, `coreutils` module), and
   optionally libX11/libXt/libXaw for the X11
   modules. Anything new needs a Meson wrap or an installed shared library,
   agreed first. External programs (`wl-copy`, `npx`, sandbox launchers) are
   optional and only started through `libcgtp_process`.
4. Everything is dynamically linked. No static libraries, no
   `default_library=static`, no `prefer_static`. Every `src/` module is a
   `shared_library`; providers are `shared_module`s loaded through libltdl
   (never `dlopen` directly).
5. The UI thread owns the terminal. Background threads never touch ncurses or
   shared UI state; they only push events on the queue.
6. Explicit error codes (`cgtp_err`). Check every allocation, write and
   network result; release resources on all error paths; never swallow API
   errors; never crash on malformed provider data.
7. Storage updates are single SQLite transactions. A failed save must leave
   both the database and the in-memory conversation unchanged.
8. Never hard-code secrets. Never log API keys. Child processes get a
   reduced environment; a key goes only to the process that needs it.
9. Model-written code runs only through a launcher that passes
   `cgtp_sandbox_verify()` right before the run, after the user approved
   that exact code, with `require_isolation` set.

Host programs that exist today without a sandbox, each hardened and opt in:
`git` (git module and coreutils' `find`), `clangd` (`/ide`), `ssh`, `telnet`,
registered services and `nmblookup` (`remote`, approved per call) and `gdb`
(never the debugged program). The user's own `!command` runs in `/bin/sh`
through `cgtp_proc_foreground`, only without age rating and restricted mode,
never from the web front end and never from model output. Do not add to this
list without the owner.

See `MODULES.md` for the dependency graph; keep it current.

## Layout

| Path | Contents |
| --- | --- |
| `src/main.c` | thin executable: creates the loader, opens module `app` |
| `src/module.[ch]` | module ABI (`cgtp_module_info`), ltdl-based loader |
| `src/app.[ch]` | controller; loads `tui` and `provider_<name>` modules |
| `src/api.[ch]` | C11 worker thread + event queue around a provider, tool loop, approvals |
| `src/stream.[ch]` | incremental SSE parser, thread-safe queue |
| `src/message`, `json`, `conversation`, `config`, `storage` | data model, JSON, INI config, SQLite |
| `src/process.[ch]`, `src/sandbox.[ch]` | platform layer: `posix_spawn`, isolation probe, sandbox verifier |
| `src/tools.[ch]`, `src/mcp.[ch]`, `src/toolhost.h` | closed tool set, MCP stdio client, worker/tool and toolset contracts |
| `src/session.[ch]`, `src/export.[ch]`, `src/i18n.[ch]` | session tools (summary, alerts, stop, subtask), file export (md/rtf/txt), translations |
| `src/debug.[ch]`, `src/debugcmd.c` | request overrides, redacted exchange record, suggested fixes; the `/debug` command (only without age rating and restricted mode) |
| `src/providers.c`, `prompt.c`, `grant.c`, `helpers.c` | parts of module `app`: several providers, built-in instructions, `%file`, sub-agent wiring |
| `src/agents/` | `libcgtp_agents`: steerable sub-agents and the rubber duck |
| `modules/coreutils/`, `modules/lsp/` | `/ide` file and text tools; clangd client |
| `modules/fetch/`, `modules/remote/`, `modules/gdb/` | web fetch; ssh, telnet, services; GDB/MI |
| `tui/editor.[ch]`, `tui/snippet.[ch]`, `tui/palette.[ch]` | prompt editing, snippet editor, command palette |
| `modules/doldoc/` | DolDoc document tools on `libdoldoc` (`doldoc.h` and the library are not committed) |
| `tui/` | `tui.h` (front end interface), ncurses UI, `render.c`, `highlight.c`, `input.c`, `text.c`, `blocks.c`, `viewer.c`, `clipboard.c` |
| `tui/x11.c`, `tui/x11_pictures.c`, `tui/clip_x11.c`, `tui/clipsink.h`, `tui/pictures.h` | optional Athena front end and picture window, X11 selection module, their interfaces |
| `providers/provider.h`, `providers/http.[ch]` | provider ABI, shared libcurl transport |
| `providers/anthropic/`, `providers/openai/` | main provider (with tools and thinking), secondary OpenAI-compatible provider |
| `modules/gpio/` | hardware tool module: core plus `pins`, `uart`, `bus`, `media`, `avr` plugins |
| `modules/console/`, `modules/git/`, `modules/ml/`, `modules/pictures/` | background processes, shared-file editing, learning loops (`learn.c` is a plain library), picture decoders |
| `data/locale/` | translation catalogs (`.po`) |
| `tests/` | `test_core`, `test_render`, `test_storage`, `test_export`, `test_process`, `test_tools`, `test_modules.sh`, `test_network.sh`, `test_sandbox.sh`, `test_clip_x11` |
| `subprojects/` | `prettyprint.wrap` and its Meson overlay |
| `src/match`, `usage`, `expand`, `project`, `diff`, `depgraph` | search patterns, cost and limits, `@` inclusion, safe project files, unified diffs, dependency graphs |
| `src/features.c`, `src/fleet.c` | commands, pins, activity, `/ide`, `/fleet` (part of module `app`) |
| `modules/ide/`, `modules/index/`, `tui/web.c` | `/ide` tools, project index, web front end |
| `docs/TIMELINE.md` | project history by phase |

## Conventions

- Style: tabs, Linux-kernel-like braces, `cgtp_` prefix for every exported
  symbol, `CGTP_API` on exported functions (`-fvisibility=hidden` is on).
- New module: export `cgtp_module_entry()` via `CGTP_MODULE_ENTRY`, bump the
  interface version on any ABI change, and add Meson install rules.
- Ownership is documented in headers. `*_free` functions accept NULL.
- Model text is untrusted: strip control characters before it reaches the
  terminal (`sanitize()` in `render.c`) and repair invalid UTF-8.
- Comments only explain why, never what. No em dashes in source.
- Add tests for new core behaviour (SSE, storage, config, serialization,
  provider interface). Keep them small; no elaborate mocks.

## Known gotchas

- `prettyprint` measures text in bytes and a `pp_line` outside a group always
  breaks; `render.c` therefore lays out placeholder words of the right display
  width and maps the output back to the real text. Do not feed it raw UTF-8.
- `<term.h>` and some ncurses names (`clear`, `scroll`, `move`, `border`,
  `flash`) are macros or functions: avoid them as identifiers in `tui/`.
- ltdl unloads libncursesw/libtinfo on exit, which makes valgrind report a
  few internal terminfo caches (about 8 KB) as lost. That is not our leak.
- The provider must never latch cancellation; the worker passes
  `is_cancelled` through the callbacks (a late cancel must not hit the next request).
- Config and database are single files in `$HOME` because directory creation
  is not available without POSIX.
- The terminal UI renders each message block by block (`tui/blocks.c`); the
  block offsets index the message source, which is what edits splice.
- Messages from `CGTP_UI_INFO` are not part of the conversation; the UI
  converts its message index before emitting `CGTP_UI_EV_EDIT_BLOCK`.
- The isolation probe reads `/proc`; it is Linux specific and fails closed.

## Commits and Git

- Commit messages are written in Romanian WITHOUT diacritics, imperative,
  concise (first line under 72 characters), e.g. `Adauga suport pentru
  API-ul Anthropic`. Verify with `git log --format=%B | LC_ALL=C grep '[^ -~]'`.
- One logical change per commit; never commit a broken build; do not amend
  or force-push; do not commit keys, credentials or personal configuration.
- Keep `PROJECT.md`, `README.md` and this file in sync with behaviour changes.
