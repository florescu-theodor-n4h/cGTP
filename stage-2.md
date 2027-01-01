# Stage 2: handoff for the next session

Also fix the X11 immediately quits with EXIT Window bug.
Make sure we add the feature to lazystart MCPs when not needed, and add a better summary and panel for what was used, in the tokens and in terms of apis,files read, commands done, files touched, and easier finding and grepping in the UIs including this new one. including highlitht grepping  and easy to use REGExs , with live showing when doing a regex so user knows whats going on and use a mini regex engine with the most intuitive, fool proof syntax - think about despearate coders that will use this at 3:AM type of syntax, no-brainer-friendly. Aside from the "zombie friendly" syntax and nav, we should focus on not releasing another bugged release. We want the commands to be more easier such as /delete @a for delete all, basically like minecraft commands level of understanding. And for the nav we should support all the PAUSE for a special function, X11 xterm mouse suppport, ScrollLock,  adding more tools such as everyything needed for full featured dev in modules/* such as working with files, images, a plugin for Xvfb and its image replies for desktop debug, handling common projects java,meson,npm,mvn,etc.. but these shouldnt be big just mostly one file with a lot of common macros/commands for the ai and its permissions template packaged in safely. This should only work when /ide is enabled, to enable IDE/dev work so normal sessins arent affected.  Make sure to use a TODO list for all the features to not get "lost". also if in ide make all settings use a local per project sqlite/settings, and the settings to come on top of the global(per the global policy of unoverridable settings like ratings etc) and also allow a copy paste menu for the prompt itself so you can transfer it to clipboard and clear or do a command

Basically the web site would look mostly like a simple TempleOS-like GUI interfcace. Please Do not break the current tree and just add features carefully without introducing regressions.
And the @paste syntax should instead instead of making a file reference introduce if possible the file content into the ai context directly without a dual step read.

This file is a briefing for whoever (human or agent) continues cgtp after
the first big session. It has three parts: what to build (the request, tidied
up), everything learned that is not obvious from the code, and a plan with
the open questions to settle first. Read `AGENTS.md`, `README.md` and
`MODULES.md` before this file; they are the source of truth for rules and
layout. This file adds the history and the reasoning behind them.

Note on the request: `paste_1.txt` arrived as a garbled terminal copy (the
same paragraph interleaved with UI chrome). The text below is the
reconstruction. Where the wording was ambiguous, the interpretation is
marked **[assumption]** and listed again under "Questions to ask first".

## 1. The request (stage 2 feature list)

1. **Cost display.** An X11 menu and a terminal command that show the
   approximate cost (in money) of the API usage so far, plus a way to limit
   spending and stop runaway tasks.
2. **/fleet.** A command, similar in spirit to a "fleet" feature, that lets
   divide-et-impera style groups of AI agents work on larger projects.
3. **Indexing MCP.** An indexing tool so the AI can work faster on large
   codebases. Either a system tool or a local Meson C/C++ subproject.
4. **Paste blocks and drag and drop.** Support `<paste #1.txt>` style blocks
   (large pasted text kept as a named block instead of flooding the prompt)
   and `<D&D drag>` blocks (dropped files), the latter optionally in X11.
5. **Pinned context.** Let the AI pin important task lists and context so
   they stay in the request: initial requirements, current bugs, delayed
   work, code style, READMEs.
6. **@ syntaxes.** Support `@file` and `@paste:file` in the prompt.
7. **Diff view and modified files view.**
8. **At the end: push the work as a pull request** (git push plus
   `gh pr create`).

The same working agreements as in session one apply (section 2.1).

## 2. Context from session one

### 2.1 How the user wants to work (follow these)

- Use the editor tools (`edit`, `multiedit`, `write`, `view`) for code. The
  shell is for building, testing, git and small probes, "not a playground or
  a Vim replacement". Do not edit files with `sed` or heredoc scripts: the
  editor then refuses later edits ("file modified since last read") and you
  lose time re-reading.
- A file must be read before it is written or edited.
- **Batch the work:** code a large increment first, then build and test in
  one go. Do not rebuild after every small change.
- Be careful and professional, like a maintainer of a rigorous open source
  project. No dubious commands, nothing destructive, no pushing unless it
  is asked for. Never use `curl` in the shell (use the `fetch` tool).
- Research with the Brave Search MCP tools when facts are needed (npm
  package names, API formats, prices). Do not guess URLs.
- Docs: keep them short. The user said "dont overdo the docs".
- Be a "kernel developer" with C standard sanity: do not break mainline,
  add modules gracefully, keep layers separate.
- **Commits:** small, one logical change each, message in Romanian WITHOUT
  diacritics, first line under 72 characters, imperative. Check with
  `git log --format=%B | LC_ALL=C grep '[^ -~]'`. Add the
  `Assisted-by: Crush:<model>` trailer. Never amend or force-push.
- `data/cgtp.conf.example` has an **uncommitted edit by the user**
  (`model=claude-sonnet-5-5` instead of `claude-sonnet-4-5`). Do not commit
  that line. When you need to change the file, stage a copy with that line
  reverted (see how earlier commits did it with `git update-index
  --cacheinfo` and a temporary file), or ask.
- The first two commits of session one contain a `💘 Generated with Crush`
  line, so the ASCII check reports 1 hit. This is known; do not rewrite
  history for it.

### 2.2 Hard rules from AGENTS.md (short form)

- C99 (`c_std=c99`), C11 `<threads.h>` for concurrency, no pthreads.
- No POSIX in application code. The only exceptions are the platform layer
  (`src/process.c`, `src/sandbox.c`, built with `-D_XOPEN_SOURCE=700`) and
  the X11 modules. Everything else is ISO C plus allowed libraries
  (libltdl, ncursesw, sqlite3, libcurl, prettyprint; optional X11 libs and
  image libs). A new third-party library needs agreement first.
- Everything is dynamically linked. Libraries are `shared_library`, runtime
  modules are `shared_module` loaded through libltdl, never `dlopen`.
- The UI thread owns the terminal. Worker threads only push events.
- Explicit `cgtp_err` codes, every allocation checked, no swallowed errors,
  never crash on malformed provider data. Model text is untrusted.
- Storage changes are single SQLite transactions.
- Never hard-code or log secrets. Child processes get a reduced
  environment.
- Model-written code runs only through a launcher that passes
  `cgtp_sandbox_verify()` right before the run, after the user approved
  that exact code.
- Comments explain why, never what. No em dashes in source. Style: tabs,
  kernel-like braces, `cgtp_` prefix on exported symbols, `CGTP_API` on
  exports (`-fvisibility=hidden`).
- Warnings must stay at zero (`warning_level=3`), in the debug and the
  release build. `-Wformat-truncation` bites often: when a path may not fit,
  refuse the request instead of truncating (a cut path can name another
  file).

### 2.3 Build, test, run

```sh
meson setup builddir            # already configured in this checkout
ninja -C builddir
meson test -C builddir          # 11 suites, all passing at the end of session one
sh tools/check-dynamic.sh builddir
./builddir/src/cgtp --help
```

- Test names: `render`, `export`, `storage`, `process`, `tools`, `clip-x11`
  (needs Xvfb and xclip), `modules`, `core`, `dynamic-linking`, `sandbox`
  (needs bubblewrap for the positive cases), `network` (about 8 s, mostly
  deliberate retry back-off).
- Release check: `meson setup /tmp/cgtp-release --buildtype=release`, then
  `ninja -C /tmp/cgtp-release` and make sure it prints no warnings.
- Valgrind: `/opt/valgrind/bin/valgrind` with
  `VALGRIND_LIB=/opt/valgrind/libexec/valgrind`. ASan crashes on this kernel
  (riscv64); do not rely on sanitizers. In `-q` mode a clean run prints
  nothing.
- Interactive checks: the `terminal` tool can drive the TUI (start with
  `wait: false`, then `write` keys and `read`). `tools/mock-anthropic.py
  PORT` is a local fake API (point `ANTHROPIC_BASE_URL` at
  `http://127.0.0.1:PORT/v1/messages`). `tests/flaky_server.py` drops,
  cuts and stalls connections. Use `CGTP_CONFIG` and `CGTP_DB` to throw-away
  files; never use real keys.
- Xvfb is available (`xvfb-run -a`), plus `xwd`/`convert` for screenshots:
  the X11 front end was checked this way.
- Environment seen so far: libcurl from `/opt/curl8-quic`
  (`-Dcurl_prefix=`), Node 24 and `npx`, `wl-copy`, perl, python3,
  `libxaw3dxft` (not used; libXaw is), libpng, libjpeg, libwebp.

### 2.4 Architecture in one page

`MODULES.md` has the dependency graph. The essentials for stage 2:

- `src/main.c` creates the loader and opens module `app`. `src/app.c` is the
  controller (large; the main loop is `app_run`). It loads the front end,
  provider, optional clipboard module and `tool_modules`.
- `src/api.c`: one C11 worker thread. `cgtp_api_submit` copies a message
  list; `run_job` loops over provider turns (`MAX_TOOL_TURNS` is 12), runs
  tools between turns, and posts events (`TEXT`, `THINKING`, `NOTICE`,
  `APPROVAL`, `DONE`, `ERROR`) on a queue the UI thread drains
  (`drain_api`). **There is exactly one approval slot** (`api->answer`) and
  one request in flight (`CGTP_ERR_BUSY`). Both matter for `/fleet`.
- Token usage: the provider fills `cgtp_provider_result.input_tokens` and
  `output_tokens`. `run_job` sums them over the tool turns (each turn resends
  the whole context, so summing is the right basis for cost). The app shows
  them in the status line only; nothing is stored or priced yet. The
  Anthropic provider currently reads `input_tokens` from `message_start` and
  `output_tokens` from `message_delta`; it ignores the cache fields
  (`cache_creation_input_tokens`, `cache_read_input_tokens`), which cost
  differently.
- Providers (`providers/provider.h`, interface version 3): `create`,
  `send` (blocking, on the worker thread), `cancel`, `set_thinking`,
  `supports_tools`. `providers/http.c` is the shared libcurl POST.
  `anthropic` is the full implementation (tools, thinking, retries);
  `openai` is text only (OpenAI-compatible servers such as Ollama).
  Cancellation state lives in the caller (`callbacks->is_cancelled`); a
  provider must never latch it.
- Tools: `src/toolhost.h` defines `cgtp_tool_host` (`prepare`, `preview`,
  `call`) and the loadable `cgtp_toolset_iface` (version 2: `create`,
  `destroy`, optional `command` for `/<module>` commands). `src/tools.c`
  composes the built-in tools (Brave over MCP via `src/mcp.c`, sandboxed
  interpreters) and extra hosts added with `cgtp_tools_add_host`. Session
  tools (`src/session.c`: summary, alert, stop, suggest delete, subtask) are
  added first, so no module can take those names. A tool's `preview` returns
  text when the user must approve the call; `NULL` means no approval. If a
  tool needs approval but no preview is produced, `call` must refuse.
- Optional tool modules in `modules/`: `gpio` (plugins `pins`, `uart`,
  `bus`, `media`, `avr` behind a core in `gpio.c`), `console` (registered
  background processes, pump thread, pipes), `git` (shared files,
  optimistic version check, approved writes and commits), `ml`
  (`learn.c` is a plain library; `ml.c` is the module), `pictures` (image
  decoding for X11). Settings reach a module as `<module>.<key>=<value>`
  lines from the config.
- Front ends implement `tui/tui.h` (interface version 3): `poll` returns
  events (`SUBMIT`, `CANCEL`, `QUIT`, `NEW`, `SWITCH`, `DELETE`,
  `EDIT_BLOCK`, `APPROVAL`, `SAVE`, `SUSPEND`), plus message, notice,
  status, busy, conversation list, draft, view state, approval dialog and
  alert calls. `tui/tui.c` (ncurses, about 2300 lines) and `tui/x11.c`
  (Athena, UTF-8 through `*international`) both implement it. Add new
  front-end features to the interface and **both** implementations (X11 can
  start with a stub).
- Messages are split into blocks (`tui/blocks.c`) and rendered per block
  (`tui/render.c`, Markdown plus syntax highlighting; fenced ` ```diff `
  blocks already get added/removed colours via `highlight.c`).
  `tui/viewer.c` is the full-screen plain text window used for copy and for
  approvals; it sanitises control and bidi characters.
- Storage (`src/storage.c`, schema version **4**): tables `conversations`
  (title, model, timestamps, `draft`, `summary`, `summary_last_id`),
  `messages`, `settings` (key/value: `ui.sidebar`,
  `ui.last_conversation`, `scroll.<id>`). Migrations run in one
  transaction in `migrate()`; bump `CGTP_STORAGE_SCHEMA_VERSION` and add a
  `version < N` step. `test_storage.c` has migration tests.
- Config (`src/config.c`): flat `key=value`; unknown keys are errors;
  `<module>.<key>` is kept for modules; `policy.*` is applied once by
  `cgtp_config_apply_policy()` after the environment (restricted mode strips
  tools, subtasks and module settings; age rating prepends rules to the
  system prompt). New settings need a field in `cgtp_config`, a parse
  branch, an entry in `data/cgtp.conf.example` and a test in `test_core.c`.
- i18n: `T("text")` marks strings; catalogs are `.po` files in
  `data/locale/` (Romanian ships). A translation with different `printf`
  conversions is rejected. New user-visible strings should be wrapped in
  `T()` and added to `ro.po` (diacritics are fine in data files).
- Safety helpers (`src/sandbox.c`): `cgtp_sandbox_trusted_program`,
  `_trusted_dir`, `_file_in`, `_file_under`. Use these for every path the
  user configures and every path the model supplies. They resolve symlinks
  and require owner = you or root and no group/other write on the whole
  chain.

### 2.5 Pitfalls that cost time

- The test directories must be created with `umask 022`: `/tmp` default
  permissions make the directory group-writable and the trust checks then
  (correctly) refuse them. `tests/test_modules.sh` shows the pattern.
- `git status --short` does not take `--no-color`; set `color.ui=never`
  through `-c` instead (the git module does).
- ncurses names that are macros (`clear`, `move`, `scroll`, `border`,
  `flash`) must not be used as identifiers in `tui/`.
- `prettyprint` measures bytes; `render.c` lays out placeholder words of the
  right display width and maps back. Do not feed it raw UTF-8.
- The TUI uses `peek_key` to tell pasted text (Enter followed immediately by
  another key) from typing. Large pastes arrive as keystrokes, so any
  paste-block feature must hook there (or enable bracketed paste in the
  terminal and parse it), not in a clipboard API.
- Python reads its whole script from stdin before running it, so a
  sandboxed program cannot also use stdin as an interactive channel. That
  is why `ml_q_learning` learns from a model the program prints once.
- Sandboxed code cannot call tools; module tools are chained by the model
  across rounds, not by the sandbox. Say this plainly in docs.
- `cgtp_proc_run` with `require_isolation` kills the process tree if it is
  not isolated at first output; `cgtp_proc_isolated` reads `/proc` and is
  Linux only (fails closed).
- When a reply is resumed (Ctrl+R) the app pops the stored assistant
  message back into `app->pending`; keep that in mind when adding things
  that look at `conv->messages`.
- Summaries: the boundary is stored as a message id so deleting messages
  keeps it right. Any new "carried context" feature (pins!) should follow
  the same injection point in `start_request`/`start_summary`.

### 2.6 What exists vs what is missing (relevant to stage 2)

Exists and can be reused:
token counts per request, a status line, `/model`, `/think`, per-chat model
in storage, session `subtask` tool (single fresh request, no tools),
summary injection, approval dialog and single approval channel, `git`
module with `file_read`/`file_write`/`git_diff`/`git_status`, ` ```diff `
highlighting, the full-screen viewer, `:w` export, block selection, module
`command` hook, MCP stdio client (`src/mcp.c`), SQLite.

Missing: any price data or cost accounting, any budget or loop guard beyond
`MAX_TOOL_TURNS` and per-tool rate limits, multi-agent execution, any code
index, attachments and paste blocks, `@` expansion, pinned context,
modified-files tracking, X11 menus (the X11 front end has only buttons),
X11 drag and drop.

Known limits left from session one that touch stage 2: only one request at
a time; provider instances hold a single HTTP handle each; the OpenAI
provider has no tools; the X11 picture window was never opened under Xvfb
(decoders are tested); thinking is sent as `type=enabled` with
`budget_tokens`, which newer models may replace; there is no real
hardware or live Brave server test.

## 3. Plan and design notes per feature

Order suggestion: 5 (pins) and 6 (`@`) share the "carried context" and
attachment plumbing, so do storage and the injection point once. Then 1
(cost), because /fleet needs budgets. Then 3 (index), 2 (fleet), 7 (views),
4 (paste and D&D), and the pull request last.

### 3.1 Cost display and spending limits

- Pricing must be **configuration, not hard-coded facts**: prices change.
  Add settings such as `price.<model>=INPUT:OUTPUT` (currency per million
  tokens) with an optional cache-read and cache-write multiplier, and a
  `currency=` label. Ship a commented example, not authoritative numbers.
  If the model has no price entry, show tokens only and say so; never
  invent a number. Mark every figure as approximate.
- Extend `cgtp_provider_result` (this is a provider ABI change: bump
  `CGTP_PROVIDER_IFACE_VERSION`) with cache token counts, and have the
  Anthropic provider fill them. OpenAI-compatible servers report
  `prompt_tokens`/`completion_tokens`, already read.
- Account per request in `run_job` (it already sums over tool turns) and
  keep totals per conversation. Store them (new columns or a `usage`
  table, schema 5, with a migration test) so the cost survives restarts.
  Keep session, conversation and daily totals.
- Limits (settings under `budget.*`): maximum cost per request, per
  conversation, per day; maximum tool rounds per reply (replace the
  constant 12 with a setting); maximum fleet size and total fleet cost
  (see 3.2); maximum duration. Enforce **before** each provider turn in
  `run_job` (stop with a clear notice and a saved partial reply, using the
  existing cancel path) and **before** starting a new request in the app.
  A warning at a configurable percentage, a hard stop at the limit, and an
  explicit user override command (`/budget extend AMOUNT`). Runaway
  detection: the same tool call repeated with identical input several
  times, or no new text for N rounds, ends the reply.
- Terminal: `/cost` (session, conversation, per model, limits left);
  also put a compact figure in the status line. X11: add a **menu** (Athena
  `SimpleMenu` with a `MenuButton`) with "Cost...", "Budget...", plus the
  existing actions; a small dialog or the transcript pane can show the
  report. Use the interface: add `show_cost`/`set_cost_text` style calls
  to `tui.h` (bump the version) rather than formatting in the front end.
- Tests: pure functions for price arithmetic and limit decisions in a
  small library with unit tests (including missing price, zero tokens,
  rounding, overflow), a worker test with a fake provider that reports
  usage and trips a limit mid-loop, and a storage migration test.

### 3.2 /fleet (divide et impera)

- The request is "similar to a /fleet command" without more detail.
  **[assumption]** A coordinator model splits a large task into independent
  subtasks, a bounded number of worker agents run them (in parallel where
  they do not touch the same files), and the coordinator merges the
  results. The user sees a plan first and approves it (agent count, rough
  cost ceiling) before anything runs.
- Constraints from the current design: one `cgtp_api` worker and one
  in-flight request, a single approval slot, and one HTTP handle per
  provider. So a fleet needs its own runner: a `libcgtp_fleet` (or a
  toolset module) that creates **one provider instance per agent** with
  `provider_iface->create`, runs each in a C11 thread, collects results
  through a mutex-protected queue, and joins every thread on shutdown
  (no detached threads). Cancellation fans out to every agent.
- Workers get a restricted tool set by default (read-only file and index
  tools). Anything that changes the world still goes through the single
  approval channel, serialised: either route approvals through the
  coordinator one at a time, or forbid mutating tools for workers in v1.
  Prefer the second and say so in docs.
- Budgets (3.1) apply to the whole fleet; every agent checks the shared
  budget before each turn. Hard cap on agents (say 8) and depth (no agents
  spawning agents unless explicitly allowed; depth 1 in v1).
- Disabled under `policy.mode=restricted` (it already removes subtasks) and
  under any age rating that is not `none`, unless the user opts in.
- Commands: `/fleet PLAN-OR-GOAL`, `/fleet status`, `/fleet stop`,
  `/fleet report`. Results appear as one summary message plus a viewable
  per-agent report; each agent's output is untrusted model text.
- Tests: fake provider with scripted answers, deterministic merge, limit
  trip, cancellation with threads in flight, and a valgrind run (threads).

### 3.3 Indexing MCP for large codebases

- Decision to take with the user: **system tool or local Meson
  subproject**. Recommendation:
  1. Build the index as a library (`libcgtp_index`) using SQLite (allowed;
     FTS5 for text search) plus a small hand-written C/C++ symbol scanner
     (functions, types, macros, includes). Get the file list from
     `git ls-files` through `libcgtp_process` (no directory walking in
     application code, because directory APIs are POSIX).
  2. Expose it as a toolset module `tools_index` (reuses the existing
     contract) **and** optionally as a thin stdio MCP server executable
     (`cgtp-index-mcp`, a Meson target) so it is also usable by other MCP
     clients and exercises `src/mcp.c`.
  3. Alternatively wrap `universal-ctags` or `clangd` as a "system" backend
     behind the same tool names; the module can pick the backend by
     configuration. A tree-sitter dependency would be a new library and
     needs agreement first (AGENTS.md rule 3).
- Tools: `index_search(query)`, `index_symbols(path)`,
  `index_definition(name)`, `index_references(name)`, `index_outline(path)`,
  `index_files(glob)`, each returning capped, ranked results. The index
  database lives in a single file chosen by the user (the project forbids
  creating directories without POSIX); default next to the config.
- Safety: only index inside configured roots (`cgtp_sandbox_trusted_dir`);
  respect `.gitignore` (via `git ls-files`); cap file size, file count and
  result size; never follow symlinks out of the root; never index secrets
  (skip common secret file names and anything over the size cap); results
  are untrusted text that may contain prompt injection, so they pass
  through the same sanitising as other tool output.
- Incremental updates by content hash or mtime; rebuild command
  `/index rebuild`; status `/index`.
- Tests: scanner unit tests with tricky C (macros, comments, strings,
  nested braces), index build and query on a fixture tree, path escape
  refusal, and a stdio MCP round trip if the server is built.

### 3.4 Paste blocks and drag and drop

- **Paste blocks (`<paste #1.txt>`).** **[assumption]** When pasted text is
  larger than a threshold (setting, e.g. 2000 bytes or 40 lines), the input
  area shows a compact placeholder such as `<paste #1.txt, 312 lines>`
  and keeps the content as an attachment. On send, the request carries the
  content (inside a labelled fence), and the transcript shows the compact
  form with a way to open it in the viewer. Numbering is per conversation.
  Store attachments in storage (schema 5: `attachments` with conversation
  id, name, bytes, hash; cap total size) so history survives restarts.
- Terminal: detect pastes in `tui/tui.c` (see the `peek_key` note). Keep
  editing sane: the placeholder is one unit for backspace, cursor movement
  and rendering; widths come from `tui/text.c`.
- X11: optional **drag and drop** (`<D&D file>` blocks) through the XDND
  protocol (handle `XdndEnter`, `XdndPosition`, `XdndDrop`, ask for
  `text/uri-list` or `text/plain`, reply with `XdndStatus`/`XdndFinished`)
  from Xt event handlers in `tui/x11.c`. Dropped paths are references, not
  contents, until the user sends; they go through the same `@file` rules
  (3.5). Keep it optional at build time and at run time; without XDND
  support the front end must work as today.
- Sanitise everything that comes from a paste or a drop (control
  characters, bidi overrides, NUL, invalid UTF-8) with the existing
  helpers; refuse binary data.

### 3.5 `@file` and `@paste:file`

- **[assumption]** `@path` means "include this file's content in this
  message". `@paste:NAME` means "include the stored paste block or file as
  a paste block" (so `@paste:1.txt` refers to `<paste #1.txt>`, and
  `@paste:/path/file` imports a file as a paste block). Confirm.
- Expansion happens in the app at send time, before `cgtp_api_submit`, and
  the user's stored message keeps the `@` text (what you typed) while the
  request carries the expansion, so history stays readable and edits work.
  Show the user what was expanded (names and sizes) in a notice or a
  preview, with `Esc` to cancel before sending large expansions.
- Security is the main design point, because this reads local files into a
  third-party API:
  - Only paths under configured roots (`files.roots=...`), resolved through
    `cgtp_sandbox_file_under`; symlink escapes refused; no `..` tricks.
  - Size cap per file and per message (settings), text files only
    (reject binary and invalid UTF-8), refuse names that look like secrets
    (`.env`, key files, `.ssh`, `.git/config`) unless the user allows them
    explicitly.
  - Disabled in `policy.mode=restricted`.
  - Never let the **model** emit `@` expansions; expansion applies to user
    input only.
  - Completion in the terminal (Tab) is nice to have; do not add
    directory walking in application code, use the process module
    (`git ls-files`) or a platform-layer function.
- Tests: parser unit tests (escaped `\@`, email-like `a@b.c`, `@` at line
  end, quotes, spaces in names), root and symlink refusal, size caps.

### 3.6 Pinned context

- The model should be able to **pin** important lists and context so they
  stay in every request: initial requirements, current bugs, delayed work,
  code style, READMEs. Implement as session tools `pin_set(name, text,
  kind)`, `pin_get`, `pin_list`, `pin_remove`, plus user commands `/pin`,
  `/pin NAME`, `/unpin NAME`, `/pins`.
- Storage: schema 5 table `pins` (conversation id or a project scope,
  name, kind, text, updated, source `user|model`). Hard caps on count and
  bytes (a pin is prompt bloat that you pay for on every request; show the
  cost, see 3.1). Pins are injected like the summary: a fixed preamble
  message at the start of the request, in a stable order so provider-side
  prompt caching can work.
- The user must stay in control: model-created or model-changed pins are
  shown in the transcript, can be reverted, and the user can lock a pin.
  The model can never delete a user-created pin. Treat pin text as
  untrusted when rendering.
- Pins from files: `/pin @README.md` reuses the `@file` rules (3.5).
- Interaction with summaries: pins are not summarised away; the summary
  request should include them or state that they are carried separately.
- Tests: injection order, caps, revert, summary interaction, restart
  persistence.

### 3.7 Diff view and modified files view

- Diff view: reuse the viewer (`tui/viewer.c`) with a coloured renderer for
  unified diffs (the highlighter already has added/removed classes) or
  render through a ` ```diff ` block. Show diffs for: a proposed
  `file_write` (the git module already builds one for approval), the
  working tree (`git diff`), and block edits made in the UI.
- Modified files view: a list of files changed in this session. The source
  of truth is `git status --short` for the shared repository, plus files
  written by tools. Add an optional `changes` callback to the toolset
  interface (bump `CGTP_TOOLSET_IFACE_VERSION`) so the app can ask every
  module what it modified, and show it with `/changes` and a key in
  normal mode; Enter opens that file's diff. X11: a second window or a menu
  entry, same data. Never run git outside the git module (it applies the
  safety options: hooks off, no fsmonitor, no pager).
- Tests: diff colouring, status parsing, an end-to-end check with the
  fixture repository from `tests/test_modules.sh`.

### 3.8 The pull request

- Work on a branch, for example `stage-2` (check `git branch` and the
  current branch name first; session one committed straight to `main` in
  this checkout). Keep the same commit discipline (small commits, Romanian
  without diacritics). Do not include the user's uncommitted
  `data/cgtp.conf.example` model edit.
- Before pushing: `meson test -C builddir` all green, release build with
  zero warnings, new tests under valgrind, `git log --format=%B | LC_ALL=C
  grep '[^ -~]'` clean for the new commits, docs updated (README,
  MODULES.md, AGENTS.md layout table, TIMELINE.md phase 9).
- Check `git remote -v` and `gh auth status` first. If there is no remote or
  no authentication, stop and tell the user what is missing instead of
  improvising. Push the branch (`git push -u origin <branch>`), then
  `gh pr create` with a title and body that a newcomer can understand
  without reading the diff: what problem it solves, what the user sees,
  what is optional, how it was tested, known limits. Never force-push,
  never push to `main` directly, and do not merge.

## 4. Questions to ask first (do not guess these)

1. **Cost:** which providers and models matter first, and should prices be
   fetched from the user's config only (recommended) or also from a bundled
   example file?
2. **Fleet:** is the model "coordinator plus parallel workers with
   read-only tools" what was meant? Should workers be allowed to change
   files (needs a design for approvals)? Maximum agents and budget
   defaults?
3. **Index:** system backend (ctags or clangd), the own library with a
   Meson subproject and MCP server (recommended), or both? Which languages
   beyond C and C++?
4. **Paste and `@`:** confirm the meanings in 3.4 and 3.5, the size
   thresholds, and which directories are allowed roots by default.
5. **Pins:** per conversation or per project? May the model overwrite
   pins the user wrote (recommended: no)?
6. **PR:** target remote and branch name, and whether the work should be
   split into several pull requests (recommended if the diff is large).

## 5. Definition of done for stage 2

- Every feature has a short README section, a config example (commented
  out), and tests; the 11 existing suites plus the new ones pass.
- No new compiler warnings (debug and release); no new POSIX use outside
  the platform layer; no new third-party library without agreement.
- All new user-visible strings go through `T()`; Romanian catalog updated.
- `MODULES.md` and `AGENTS.md` describe new libraries, modules and the
  version bumps (provider, tui, toolset interfaces; storage schema).
- Restricted policy and age ratings were considered for every new tool.
- A pull request exists, described as in 3.8, and nothing was force-pushed.
