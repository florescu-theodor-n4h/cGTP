# Project timeline

Development followed the phase order of `PROJECT.md`. Dates are taken from the
commit history (single working session, 2026-12-22). Verification notes state
what was actually run.

## Phase 1: Foundation

- `6f773ac` Project skeleton, AGPL-3.0 license, requirements document.
- `84db9aa` Meson project (C99, Ninja, shared libraries only, C11 threads
  feature check that refuses a pthread fallback), `prettyprint` wrap file with
  a Meson overlay, thin `cgtp` executable, `libcgtp_module.so` loader on libltdl
  and the versioned module ABI.
- Verified: the executable loads `cgtp_app.so` at runtime; `ldd` shows only
  dynamic dependencies.

## Phase 2: TUI

- `1545058` `cgtp_tui.so`: ncurses layout (conversation area, status bar,
  multiline input, optional conversation panel), UTF-8 width handling,
  scrolling, Markdown renderer wrapping paragraphs with the prettyprint C API,
  tables, fenced code blocks with language label and syntax highlighting,
  dark/light themes, vim-style normal mode, OSC 52 clipboard.
- `5dd54b2` Compiler warning fix in the status bar.
- Verified: render unit tests; interactive run through a pseudo terminal
  (typing, pasting multiline text, Esc/normal mode, copy, clean quit).

## Phase 3: Provider

- `1929b27` Provider ABI, message and JSON code, SSE parser (all chunkings
  tested), mutex/condvar queue, C11 worker thread, Anthropic provider on
  libcurl (streaming and non-streaming, 401/429/529 handling, `retry-after`,
  interrupted stream detection, cancellable retries).
- Verified: unit tests for serialization, SSE, queue, provider interface and
  worker; end to end against a local mock SSE server, and a real HTTPS request
  to the Anthropic API with an invalid key returned the expected
  `authentication_error` (TLS and request format confirmed).

## Phase 4: Chat

- `bc9a048` Controller wiring UI, worker and provider; streaming display,
  cancellation (Esc/Ctrl+C), error banners that never crash the app,
  configuration file plus environment overrides, `/new /clear /retry /model`.
- Verified manually with the mock server: streaming with a split SSE event,
  cancel mid-stream (partial text kept), 401, 429 with retry, truncated
  connection, `max_tokens` stop reason.

## Phase 5: Persistence

- `bc0435e` SQLite storage with schema versioning, one transaction per
  logical update, conversation panel (open, delete, new), `/title`, `/delete`.
- Verified: storage tests including a trigger-forced rollback that leaves
  database and in-memory objects untouched; restart showed the saved
  conversations; deletion fell back to the next conversation.

## Phase 6: Polish

- `1cdcfb8` `dynamic-linking` Meson test (`tools/check-dynamic.sh`), example
  configuration.
- README, AGENTS.md and this timeline.
- Verified: release build without warnings; install into a prefix and move it,
  modules are still found relative to the executable (also through `PATH`);
  resize smoke test through a pseudo terminal (shrink, grow, clean exit); the
  tests are clean under valgrind (`/opt/valgrind`), no invalid accesses or
  leaks in our code (about 8 KB of terminfo caches are reported only because
  ltdl unloads libncursesw before exit).

## Phase 7: Navigation, tools and front ends (2026-12-27)

- Platform layer: `posix_spawn` process module with environment filter,
  limits, process-group kill and a `/proc` isolation probe; sandbox verifier
  (path and ownership checks, `__sandbox__` answer, escape canary).
- Block navigation in the terminal UI: select, pin as context, edit, delete,
  full-screen copy view, `:` command line, `/` search, typing goes straight
  to the prompt; the panel returns to typing after opening a chat.
- Per-chat model and saved drafts (schema version 2, migration tested).
- Clipboard backends: xterm OSC 52, `wl-copy`, X11 selection module.
- Tool use in the Anthropic provider, the worker's tool loop with user
  approval, Brave Search over MCP, sandboxed Python/Perl/shell.
- Shared HTTP library, secondary OpenAI-compatible provider, Athena front end.
- `MODULES.md` with the dependency graph.
- Verified: all tests including real bubblewrap jails (accepted) and escape
  attempts (refused); the X11 clipboard read back by `xclip` under Xvfb; the
  X11 front end rendered under Xvfb; TUI smoke test against
  `tools/mock-anthropic.py` (streaming, block selection, viewer, pinned
  context, search, edit, delete, drafts and per-chat model across a
  restart); new tests clean under valgrind.

## Phase 8: Robustness, modules and collaboration (2026-12-28)

- Network brownouts: automatic retries before the first token, resumable
  replies (Ctrl+R), tested against a deliberately flaky local server.
- Export to Markdown, text and hand-written RTF; window state and Ctrl+Z
  suspend; summaries (schema 4); thinking with automatic fallback; session
  tools (alerts with sounds, stop, suggested deletion, subtasks).
- Policy settings (restricted mode, age rating, locks) and translations
  with format-checked catalogs (Romanian ships).
- Tool modules through a toolset contract: gpio (pins, UART, I2C/I3C, I2S,
  cameras, AVR flashing), console (registered processes and pipes), git
  (shared files with optimistic concurrency), ml (regression, Q-learning on
  sandboxed environments); picture decoding for the X11 front end.
- Verified: 11 test suites (helpers and processes are real, hardware is a
  logging stand-in); the new tests are clean under valgrind; release build
  without warnings.

## Phase 9: Stage 2 (2026-12-28)

- Fixed the X11 window quitting on window manager pings.
- Search patterns with live highlighting, selector commands, cost and
  runaway limits, activity view, pins, `@file` and `@paste` inclusion, lazy
  MCP start, mouse and prompt menu (schema 5, provider and front end
  interface 4).
- `/ide` tools (builds only in a bubblewrap root) ordered by a C11
  dependency graph, project index, `/fleet` workers with exclusive scopes,
  and a BittyHTTP web front end on the loopback interface.
- Verified: 15 test suites, including real containment and an end to end
  `/ide` and `/fleet` run against a scripted local API.

## Decisions worth remembering

- Data lives in `~/.cgtp.conf` and `~/.cgtp.db`: creating directories needs
  POSIX calls, which the requirements forbid for application code.
- Alt+Enter and Ctrl+J insert newlines; Shift+Enter cannot be told apart
  from Enter on most terminals.
- Cancellation state is owned by the worker and reported to providers through
  a callback, so a late cancel can never abort the following request.
- `prettyprint` measures bytes, so the renderer lays out placeholder words of
  the correct display width and maps the output back to styled text.
- Sanitizers (ASan) crash at startup on this kernel; valgrind was used instead.

## Known limits and next steps

- Linux only has been exercised; Windows/macOS need a C11 threads shim check.
- New stage 2 messages are not yet in the translation catalogs.
- Docker build roots are untested. The web server writes synchronously, so a
  stalled browser on this machine can stall the program.
- The system prompt is configuration-only (no in-app editor).
- Token usage is displayed but there is no context window management; very
  long conversations are sent in full and the API error is shown if too large.
