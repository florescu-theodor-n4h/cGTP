# cgtp

A minimal native terminal client for the Claude API, written in C.

cgtp is a chat client first: streamed replies, readable Markdown, syntax
highlighted code blocks and conversations that survive restarts. Tools are
off by default. When you configure them, the model can search the web
through the Brave Search MCP server, or run Python, Perl or shell code, but
only inside a sandbox you provide, only after cgtp has verified it, and only
when you approve each run. There is no file or shell access outside that.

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
  to switch between and delete them; each chat keeps its own model and its
  half-written prompt
- Block navigation: select, pin, edit, delete and copy single paragraphs or
  code blocks; pinned blocks become the context of your next question
- A clean full-screen view for copying, `:` commands and `/` search
- Clipboard through OSC 52, xterm, `wl-copy` or an X11 selection module
- Optional tools: Brave Search (MCP) and sandboxed Python/Perl/shell
- Optional providers: OpenAI-compatible servers (OpenAI, Ollama, ...)
- Optional Athena (X11) front end with a TempleOS look, and a web front end
  in the same style on the loopback interface
- Easy commands (`/delete @a`, `/tp 3`), live highlighted search, pins,
  `@file` inclusion, cost and runaway limits, activity view
- `/ide` development tools and `/fleet` parallel workers, both opt in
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
cgtp [--config FILE] [--noclobber] [--help] [--version]
```

`--noclobber` never writes to or deletes a stored chat: what you continue is
saved as a new one.

### Keys

| Key | Action |
| --- | --- |
| Enter | send the message |
| Alt+Enter, Ctrl+J | new line (pasted text keeps its line breaks) |
| Ctrl+C | stop the running reply, otherwise quit |
| Esc | select blocks (normal mode); it does not stop a reply while you are in the prompt |
| F1 (also `?` in normal mode) | help window: keys and commands, type to filter, Enter puts a command in the prompt |
| Home / End, Ctrl+Home / Ctrl+End | top / bottom of the chat (plain Home and End when the prompt is empty) |
| Ctrl+Up / Ctrl+Down | previous / next message |
| Ctrl+N | new conversation |
| Ctrl+B | show/focus the conversation panel (again: hide it) |
| Ctrl+L | redraw the screen |
| PgUp / PgDn | scroll history |
| Ctrl+Y | copy the last code block (or reply) to the clipboard |
| Ctrl+R | retry after an error, or resume a reply that was cut off |
| Ctrl+A / Ctrl+E / Ctrl+U / Ctrl+K / Ctrl+W | line editing |

Shift+Enter is not distinguishable from Enter in most terminals, so Alt+Enter
and Ctrl+J insert newlines instead.

Editing the prompt and finding commands:

| Key | Action |
| --- | --- |
| Ctrl+Left / Right | jump by word |
| Ctrl+Backspace (or Alt+Backspace), Ctrl+Delete | delete a word left / right |
| Shift+arrows, Ctrl+Shift+arrows | select; typing replaces the selection |
| Ctrl+C or Ctrl+Insert, Ctrl+X | copy, cut the selection |
| Ctrl+G | clear the prompt (Ctrl+_ brings it back) |
| Up / Down on the first / last line | prompt history |
| Tab | complete a command or its argument |
| Ctrl+P | command palette with suggestions |
| Alt+Esc | fullscreen (xterm needs `allowWindowOps`) |

In the copy view, drag with the mouse or select with `v` / `V` and press `y`
to append ranges to the clipboard (`z` forgets them). `i a o O x D dd cc u`
edit the snippet, `s` or `:w FILE` saves it, `:wp FILE` saves the collected
ranges. `selection=primary|clipboard|both` chooses where copies go.

A line starting with `/` that is no command (a path, an error message) is
not lost: cgtp asks whether to send it as a message.

A pasted Enter is a new line, not a send: besides bracketed paste, an Enter
that arrives faster than typing is treated as part of a paste.

### Shell commands

As in gdb, `!command` runs a command in your shell with the terminal handed
over to it (`!` alone opens a shell); the chat records the command and its
exit status, and the model does not see it. API keys are not passed on. It
is off with an age rating or `policy.mode=restricted`, and in the web front
end. The X11 front end shows the output and cannot run interactive programs.

Normal mode (after Esc) works on blocks: a block is a paragraph, a list or
a fenced code block. Keys are vim-inspired:

| Key | Action |
| --- | --- |
| `j` / `k`, arrows | next / previous block (tall blocks scroll first) |
| `g` / `G` | first / last block |
| `Space` or `v` | pin or unpin the block (pinned blocks are marked with a dot) |
| `V`, Shift+Up/Down, mouse drag | select several blocks; then `y` copies, `d` (or `dd`) deletes, Esc cancels |
| `Enter` | show the block, or all pinned blocks, in a clean window for copying |
| `y` | copy the block (pinned blocks if any; code without its fences) |
| `e` | edit the block in the input area: Enter saves, Esc cancels |
| `dd` | delete the block (a message without blocks is removed) |
| `:` | command line: `:q`, `:y`, `:e`, `:d`, `:view`, `:noh`, or any `/command` without the slash, e.g. `:model NAME` |
| `:w FILE` | save the pinned or current blocks (a single code block is saved as plain code); `:wr FILE` the last reply, `:wa FILE` the whole chat; `.md` keeps Markdown, `.rtf` writes a small RTF document, anything else plain text; `:w!` overwrites |
| `/` | search blocks; `n` / `N` repeat |
| `[` / `]` | previous / next conversation |
| `i`, `a`, Backspace | back to the input |
| any other key | goes straight into the input |

When you send a message while blocks are pinned, the request contains only
those blocks and your question, not the whole history. The pins are then
cleared. The stored conversation is unaffected.

In the panel (Ctrl+B): `j`/`k` or arrows move, Enter opens the chat and
returns to typing, `dd` deletes, `n` starts a new chat, Tab or typing goes
back to the input.

The unsent prompt is saved with its chat every few seconds, on switching
and on quit, and comes back when you open the chat again. `/model NAME`
changes the model of the current chat only.

### Bad networks

Your message is saved before it is sent. If the connection fails before
the reply starts, cgtp retries on its own with growing pauses. If it fails
in the middle, the partial reply is kept and saved. Ctrl+R (or `/retry`)
then lets the model continue exactly where it stopped, in the same message.
`/continue` extends a reply that finished normally.

### Long conversations, thinking and session tools

`/summarize` condenses everything so far into a summary stored with the
chat. The older messages stay visible, but requests carry the summary
instead, so long chats stay focused and cheap. cgtp suggests this when a
request gets large.

`thinking_budget=N` (or `/think on [N]`, `/think off`) turns on extended
thinking; it appears as a dim "Thinking" block. If the model or account
rejects it, cgtp switches it off, says so, and sends the message anyway.
Thinking blocks, redacted ones included, are returned unchanged with their
signatures between tool rounds; stored chats keep only the text, so they
stay valid when the model, prompt or tools change.

`/fork` continues in a copy of the chat, `/fork summary` in a new chat that
starts from a summary. Past about `compact.tokens` (default 100000, 0 turns
it off) older messages are summarised before the next request by
`models.compact`, else the cheapest priced model of `models.list` whose
provider has a key.

### Several providers and the built-in instructions

Name a model `provider:model` (`/model openai:llama3.2`) to use another
provider module; give it `provider.openai.base_url` and
`provider.openai.api_key` (or `OPENAI_API_KEY`). `/models` lists the
configured and the server's models.

Every request carries short rules on safety, coding, preferring tools over
shells and searching for current facts; past `prompt.preferred_tokens`
(default 50000) it asks the model to search only when needed.
`prompt.guidance=false` leaves them out.

### Agents and rubber duck

The model can hand work to named helpers that run in the background, each
with its own model and history and no tools. It can check, wait for, steer,
restart and stop them; so can you with `/agents`. `/rubber-duck question`
(and the model's `rubber_duck` tool) asks a different model for a critique.
Claude never reviews Claude, so set `duck.model` or `models.list` to
something else. Settings: `agents.enabled`, `agents.max`, `agents.max_turns`,
`agents.model`, `agents.token_budget`. Agents are off with an age rating or
restricted mode, and their cost is counted.

With a provider that supports tools, the model also gets a few session
tools (`session_tools=false` removes them):

| Tool | What happens |
| --- | --- |
| `request_summary` | a summary is made when the reply ends |
| `alert_user` | info or warning notice, or a full-screen emergency you must acknowledge, with a preset message (break, safety, hardware, privacy, crisis) and a sound (bell, chime, alarm) |
| `request_stop` | the current reply ends |
| `suggest_delete` | you are told why; only `/delete` deletes |
| `subtask` | a self-contained question goes to a fresh request without history or tools |

Alerts and subtasks are rate limited per reply.

### Commands

`/help` lists them all, `/help NAME` explains one, and a mistyped command
suggests the right one. Selectors work like in Minecraft: `@s` this chat,
`@a` all, `@o` others, `@e` empty chats.

| Command | Effect |
| --- | --- |
| `/list`, `/tp N` or `/tp pattern` | numbered chats, go to one |
| `/delete [@s\|@a\|@o\|@e\|N\|pattern]` | delete; anything but this chat needs `/confirm` |
| `/find pattern`, `/grep pattern`, `/noh` | highlight here, search all chats, stop |
| `/cost`, `/budget` | tokens and approximate cost, limits (`/budget extend N`) |
| `/stats [pattern]`, `/changes`, `/diff` | what was used, files changed, uncommitted changes |
| `/pin NAME text`, `/pin @file`, `/pin @p NAME text`, `/pins`, `/unpin NAME\|@a`, `/pin undo` | notes sent with every request |
| `/ide on\|off`, `/set NAME VALUE`, `/fleet goal\|status\|stop` | see below |

Also `/new`, `/clear`, `/title TEXT`, `/retry`, `/continue`, `/summarize`,
`/think on|off`, `/save FILE`, `/model [NAME]`, `/quit`.

### Search patterns

Plain text finds itself. `*` anything on the line, `?` one character, `#` a
number, `@` a word, `a|b` either, `^`/`$` line start and end, `\` literal.
Lower case ignores case, no input is an error, and matches appear while you
type (Ctrl+F, or `/` in normal mode; `F3` or `n`/`N` to move).

### Including files and large pastes

`@src/main.c` (or `@"with space.txt"`) puts the file's text into your
message, so the model needs no extra step. Only text files below
`files.roots` (default the current folder), at most 256 KiB each, never
things that look like secrets (`.env`, keys, `.ssh`, `.git`). A large paste
becomes `@paste:N.txt` and is sent in full. `\@` writes a plain `@`. In X11
you can drop files on the window. Disabled by `policy.mode=restricted`.

`%path` also sends the file and lets the model rewrite (or create) it for
that message, inside the current folder, each change approved as a diff:
`fix the bug in %merge.c, read @README.md and write the notes to %NOTES.md`.

### Cost and runaway limits

Set `price.<model>=INPUT:OUTPUT` to see approximate money, and `budget.*` to
stop: per reply, chat and day, plus tool rounds and seconds per reply. The
same tool call repeated three times is refused. Money limits need a price.

If more than 100 (in your price currency) is spent without any input from
you, cgtp warns loudly; it does not stop. `enterprise=true` turns the
warning off.

### Pins

Pins are included with every request (and cost tokens every time). The model
may keep its own; it cannot overwrite yours, and may remove one only when a
second model (`pins.duck_model`) judges it dangerous. `/pin undo` reverts
the model's last change.

### Keys and mouse

Besides the tables above: `Ctrl+O` or right click opens the prompt menu
(copy, copy and clear, clear, command), the wheel scrolls, a click selects a
block or chat. `Pause` or `F8` stops a reply and resumes it; `F9` (in X11
also ScrollLock) keeps the view still. Terminals send no ScrollLock and
only the Linux console sends Pause.

### /ide

`/ide on` offers development tools for the current folder (which must be
owned by you and not writable by others): read, write (you approve a
coloured unified diff), search,
file list and symbol outline, standard commands (meson, make, cmake, npm,
mvn, javac, java, python), project scripts, virtual display screenshots and
image viewing. Programs run only in the registered build root
(`ide.container=bwrap` with `ide.root=`; `docker` with `ide.image=` is
implemented but not yet tested), with the project at `/work`, `.git` read
only and no network unless `ide.network=true`. A command template is
approved once per session, a script once per version. Steps have
prerequisites (setup, compile, test; `ide.after.NODE=` adds yours). In IDE
mode `/set` stores `model`, `thinking_budget` and `budget.*` in
`.cgtp-ide.db`; project limits can only tighten yours, and policy wins.

`/ide` also loads two more tool sets:

- file and text tools modelled on coreutils and moreutils (list, tree, find,
  stat, partial reads, hashes, PCRE2 search, sort, cut, wc, diff, comm, and
  approved replace, rewrite, mkdir, copy, move, delete and chmod), confined
  to the project, without recursive delete or shell (`coreutils.timeout`);
- clangd: diagnostics, definitions, references, hover and symbols, using
  `compile_commands.json` from `builddir/` or `build/` (`lsp.clangd`,
  `lsp.timeout`). **clangd runs on the host, not in the build container**,
  and follows includes that point outside the project.

### /fleet

In IDE mode, `/fleet goal` asks a coordinator for tasks with exclusive write
scopes, shows the plan and cost ceiling (`fleet.budget`), and after your
approval runs up to `fleet.agents` (default 4, at most 8) workers. Workers
read project files and write only inside their scope, without further
questions; they run nothing and start no agents. The report shows each
worker's changes as diffs. Disabled by any policy
restriction.

### /debug

Without `policy.age_rating` and restricted mode you can see and adjust what
is sent. `/debug last` shows the last request and response (keys are
redacted), `/debug header NAME VALUE` and `/debug body FIELD JSON` add or
replace a header or top level field, `/debug unset header|body NAME` removes
one. After an API error a fix is suggested when one is known (`/debug fix`);
`/debug save` appends the working overrides to the config file as
`debug.header.*` and `debug.body.*`. Credentials cannot be set this way, nor
can `model`, `system`, `messages`, `stream` or server side tools.

### Web front end

`frontend=web` prints a `http://127.0.0.1:PORT/?t=TOKEN` address. It listens
on the loopback interface only, and every request needs the token.

### Configuration

Settings live in `~/.cgtp.conf` (or the file named by `CGTP_CONFIG` or
`--config`); see `data/cgtp.conf.example`. Environment variables override the
file:

| Variable | Setting |
| --- | --- |
| `ANTHROPIC_API_KEY`, `ANTHROPIC_BASE_URL` | key and endpoint (provider `anthropic` only) |
| `OPENAI_API_KEY`, `OPENAI_BASE_URL` | key and endpoint (provider `openai` only) |
| `CGTP_PROVIDER`, `CGTP_MODEL`, `CGTP_MAX_TOKENS` | provider, default model, output limit |
| `CGTP_THEME`, `CGTP_STREAMING`, `CGTP_FRONTEND` | `dark`/`light`, `true`/`false`, `tui`/`x11` |
| `CGTP_DB` | database file (default `~/.cgtp.db`) |
| `BRAVE_API_KEY` | key for the Brave Search MCP server |

A provider's key is only applied when that provider is selected, so a key
never reaches a server it was not issued for.

The config and database live directly in the home directory because creating
directories would require POSIX calls; the application code only uses ISO C
and the libraries listed above.

### Language

`language=auto` (the default) translates the interface when a catalog for
`LC_ALL`/`LANG` exists; `language=ro` picks one, `language=en` turns it off.
Catalogs are small gettext `.po` files in `<prefix>/share/cgtp/locale` or
`$CGTP_LOCALE_DIR`; Romanian ships with cgtp. An entry whose `printf`
conversions differ from the original is ignored, so a broken catalog cannot
crash the program.

### Policy

For shared or family machines, `policy.*` settings in the config file fix
what the assistant may do. They are applied once at startup, after the
environment, so they cannot be undone from inside the program:

| Setting | Effect |
| --- | --- |
| `policy.mode=restricted` | removes interpreters, MCP servers, tool modules and subtasks; notices and alerts stay |
| `policy.age_rating=all\|13\|16\|18` | puts content rules before the system prompt, so a custom prompt cannot override them |
| `policy.lock_model=true` | the configured model is used for every chat; `/model` is refused |
| `policy.lock_thinking=true` | `/think` is refused |

Protect the config file itself (owner and permissions) if the policy
matters; cgtp cannot stop someone who can edit it.

### Clipboard

`clipboard=` selects the backend; `auto` (the default) tries them in order:

1. `wayland`: `wl-copy` from wl-clipboard, when `$WAYLAND_DISPLAY` is set.
   It is optional; cgtp starts it with `posix_spawn`, no shell, a reduced
   environment and a time limit.
2. `x11`: the optional `cgtp_clip_x11` module, when `$DISPLAY` is set. It
   owns CLIPBOARD and PRIMARY and serves them from its own thread. The
   contents last while cgtp runs, unless a clipboard manager keeps them.
3. `xterm`: OSC 52 for both selections, when `$XTERM_VERSION` is set (xterm
   needs `allowWindowOps`).
4. `osc52`: the OSC 52 terminal sequence (kitty, WezTerm, iTerm2, foot,
   Alacritty; in tmux `set -g set-clipboard on`).

### Providers

`provider=anthropic` is the main implementation. `provider=openai` speaks
the OpenAI chat completions format, for OpenAI itself
(`base_url=https://api.openai.com/v1/chat/completions`) or local servers such
as Ollama (the default `http://localhost:11434/v1/chat/completions`). Set
`model=` to a model the server has. It is text-only: tools are not offered
to it.

### X11 front end

`frontend=x11` (or `CGTP_FRONTEND=x11`) opens a small Athena window instead
of the terminal UI: white paper, blue fixed font, yellow buttons. Text is
UTF-8 through Athena's international mode, so use a UTF-8 locale. Enter
sends, Shift+Enter adds a line, Esc stops; the buttons do the rest. It is
built when libXaw is found (`-Dx11=enabled` to require it).

## Tools (optional)

Tools are off until configured. The model can only use this closed set:

| Tool | Enabled by |
| --- | --- |
| Brave Search (`brave_*`) | `mcp_brave=true` and `BRAVE_API_KEY` |
| `run_python` | `tool_interp_python=/path/to/jail/python` |
| `run_perl` | `tool_interp_perl=/path/to/jail/perl` |
| `run_shell` | `tool_shell=/path/to/jail/sh` |

**Brave Search** runs `npx -y @brave/brave-search-mcp-server --transport
stdio` (override with `npx_path=` and `mcp_brave_package=`). Only tools named
in `mcp_brave_tools=` are offered; anything else the server advertises is
ignored and refused. The server gets a minimal environment: `PATH`, `HOME`,
locale, proxy settings and the key. With `mcp_require_sandbox=true` it must
run isolated, for instance when `npx_path` points into a jail.

**Interpreters** run model-written code only through a launcher you provide.
cgtp checks it again before **every** run and refuses it unless all of
these hold:

1. The launcher is an absolute path, and it and a file named `sandbox` lie
   directly in the same directory after resolving symlinks (no `..`, no
   escaping links). The directory, the two files and the parent directories
   are owned by you or root and writable by nobody else.
2. Executed with `$0` set to `__sandbox__`, `sandbox` prints a line starting
   with `Sandbox enabled w/ ` that names a known mechanism: namespaces,
   chroot, bwrap/bubblewrap, firejail, nsjail, minijail, seccomp,
   systemd-nspawn, podman, docker, gVisor/runsc or firecracker.
3. **Escape canary**: a test program runs through the launcher. It must not
   be able to read a random secret cgtp just wrote into `$HOME`, nor create
   a file in the launcher's directory.
4. **Isolation check**: when the program first prints anything, cgtp
   inspects every process it started via `/proc`. Each must differ from cgtp
   in mount or PID namespace, root directory or seccomp mode. Otherwise the
   whole process tree is killed and its output discarded. Daemonising does
   not escape this check.

The code goes to the launcher on standard input. Before each run cgtp shows
it to you full screen with the launcher path, and runs it only after you
press `y` (typed-ahead keys are discarded, and a short delay guards against
accidental presses). Runs have a time limit (`tool_timeout=`, seconds), an
output limit and a reduced environment. A reply may contain at most 12 tool
rounds.

An example jail directory using bubblewrap:

```sh
# /opt/jail/sandbox
#!/bin/sh
[ "$0" = __sandbox__ ] && echo "Sandbox enabled w/ namespaces (bwrap)"

# /opt/jail/python
#!/bin/sh
exec bwrap --unshare-all --die-with-parent --new-session \
  --ro-bind /usr /usr --symlink usr/bin /bin --symlink usr/lib /lib \
  --symlink usr/lib64 /lib64 --proc /proc --dev /dev --tmpfs /tmp \
  /usr/bin/python3
```

### Fetch, remote targets and GDB

`tool_modules=fetch` adds `web_fetch`: public http(s) pages as text, with
private and local addresses refused (`fetch.allow_hosts`, `fetch.timeout`,
`fetch.max_bytes`).

`tool_modules=remote` reaches boards you register, by name only:
`remote.host.NAME=user@addr[:port]` (ssh, strict host keys),
`remote.telnet_host.NAME=addr[:port]`, `remote.service.NAME=PROGRAM ARGS`
(run with `start|stop|status|send`) and `remote.lookup.NAME=NETBIOSNAME`
(needs `remote.nmblookup`). Every call that runs a program asks first.
`/remote` shows the registry.

`tool_modules=gdb` inspects programs and cores below `gdb.root` and debugs
remote targets (`gdb.target.NAME=host:port` or a serial device). Nothing is
executed on this machine apart from GDB itself; connecting and resuming ask
first, and expressions may not call or assign.

### Tool modules

Optional modules add more tools: `tool_modules=gpio,console,git,ml`, each
with `<module>.<key>=<value>` settings (a setting for a module that is not
listed is an error). `/<module>` shows its state. Every program a module
starts must be absolute and owned by you or root, in directories nobody else
can write to.

**gpio**: hardware through your helper program (`gpio.helper`), which
cgtp runs as `helper OPERATION ARGS...`. Nothing is sent unless
`gpio.armed=true`, everything that changes the world needs approval and is
rate limited (`gpio.max_writes_per_minute`, default 20).

| Plugin | Settings | Tools |
| --- | --- | --- |
| pins | `read_pins=17,27`, `write_pins=22:0-1`, `safe_state=22:0` | `gpio_read`, `gpio_write` |
| uart | `serial_ports=uno`, `serial_max=64` | `serial_send`, `serial_read` |
| bus | `i2c_devices=1:0x48`, `i3c_devices=0:0x08` | `i2c_transfer`, `i3c_transfer` (32 bytes, writes approved) |
| media | `i2s_devices=mic0`, `cameras=cam0`, `camera_formats=jpeg,png`, `capture_dir=DIR` | `i2s_capture`, `camera_capture` (file names chosen by cgtp) |
| avr | `flasher=/usr/bin/avrdude`, `firmware_dir=DIR`, `avr_boards=uno:atmega328p:/dev/ttyACM0[:baud[:programmer]]` | `avr_flash`: Intel HEX checked record by record, flash memory only, never fuses |

**console**: background processes you register, e.g.
`console.uart0=/opt/hw/uart-bridge uno 115200`. The model can start them,
read their console, write lines and `pipe` one into another (no loops).
`console.require_isolation=true` kills a process that is not sandboxed.

**git**: `git.repo=DIR`. You share files with `/git share FILE`; the model
reads them with a version, and a write is refused if you changed the file
since. Writes show a diff for approval; commits include only shared files.
Hooks, fsmonitor, external diff and pagers are disabled.

**ml**: `ml_linear_fit` (ridge regression) and `ml_q_learning`, which
runs an environment program in your sandbox and learns from the model it
prints (`start S`, `T s a p s2 r done`).

**doldoc**: TempleOS DolDoc documents below `doldoc.root`: `doldoc_read`,
`doldoc_view` (a rendered 640x480 picture) and `doldoc_write` (approved as a
diff; documents holding pictures are not replaced). `/doldoc FILE` shows the
source, `/doldoc png FILE OUT.png` renders it. It is built when `doldoc.h`
and `libdoldoc.so.1.0.0` (GPL-3.0-or-later, not shipped here) are in the
source root or in `-Ddoldoc_dir=`.

## Architecture

See [MODULES.md](MODULES.md) for the dependency graphs, contracts and
threads. In short:

```
cgtp (thin executable)
 └─ libcgtp_module.so   loader and module ABI (libltdl)
     └─ cgtp_app.so     controller, loaded at runtime
         ├─ cgtp_tui.so | cgtp_tui_x11.so     front end, by `frontend=`
         ├─ cgtp_provider_<name>.so           by `provider=`
         ├─ cgtp_clip_x11.so                  optional X11 selection owner
         └─ libcgtp_{api,config,conversation,message,storage,stream,tools,...}.so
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

`meson test -C build` runs: rendering, block splitting and input editing,
message JSON round-trips, SSE parsing with every chunking of a sample
stream, the queue, the provider interface, the request worker and its tool
loop with approval, configuration parsing, SQLite persistence with forced
transaction rollback, schema migration, per-chat model and draft, block
edits, child processes (environment filter, limits, timeout), the MCP client
against a fake server, the sandbox verifier against real escape attempts
(liars, symlinks, loose permissions, a jail that can read `$HOME`; the
accepting cases need bubblewrap), the X11 clipboard read back by `xclip`
under Xvfb, and the dynamic-linking check. Run them under `/opt/valgrind` if
available; they are clean.

`tools/mock-anthropic.py` is a local stand-in for the API for manual smoke
tests.

## Security notes

Model output is stripped of control characters before it reaches the
terminal, so replies cannot inject escape sequences. The review window also
replaces bidirectional override characters, so code cannot look different
from what runs. API keys are only taken from the environment or the config
file, never logged, and passed to child processes only where needed (the
Brave key to its server). See "Tools" for the sandbox rules.
