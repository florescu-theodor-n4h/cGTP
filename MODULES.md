# Modules

cgtp is a thin executable plus shared libraries and runtime-loaded modules.
This page shows who depends on whom and why. If a change needs a new arrow
here, update this file in the same commit.

## Two kinds of building blocks

- **Libraries** (`libcgtp_*.so`) are linked normally. They hold reusable
  logic with plain C functions.
- **Modules** (`cgtp_*.so`, no `lib` prefix) are loaded at runtime through
  libltdl (`src/module.c`). Each one exports `cgtp_module_entry()`, which
  returns a versioned descriptor and one interface table (vtable). Nothing
  links a module, so you can swap or leave out a module without relinking.

## Link graph

An arrow means "links against".

```
cgtp (executable) ──> libcgtp_module ──> libltdl

cgtp_app (module) ──> libcgtp_api ─────────> libcgtp_stream ──> libcgtp_message
                 ├──> libcgtp_storage ─────> libcgtp_conversation ──> libcgtp_message
                 │                     └───> sqlite3
                 ├──> libcgtp_config
                 ├──> libcgtp_export ──────> libcgtp_conversation
                 ├──> libcgtp_session        (session tools, action queue)
                 ├──> libcgtp_i18n           (message catalogs)
                 └──> libcgtp_tools ───────> libcgtp_sandbox ──> libcgtp_process
                                     └─────> libcgtp_process

cgtp_tui (module) ──────> libcgtp_process (wl-copy, Ctrl+Z), libcgtp_i18n, ncursesw, prettyprint
cgtp_tui_x11 (module) ──> Xaw, Xt, X11                         [optional]
cgtp_clip_x11 (module) ─> X11                                  [optional]
cgtp_pictures (module) ─> libpng, libjpeg, libwebp (each optional)

cgtp_provider_anthropic (module) ──> libcgtp_http ──> libcurl
cgtp_provider_openai (module) ─────> libcgtp_http     [secondary]
        both ──> libcgtp_stream (SSE), libcgtp_message (JSON)

cgtp_tools_gpio (module) ────> libcgtp_sandbox, libcgtp_process   [optional]
cgtp_tools_console (module) ─> libcgtp_sandbox, libcgtp_process   [optional]
cgtp_tools_git (module) ─────> libcgtp_sandbox, libcgtp_process   [optional]
cgtp_tools_ml (module) ──────> libcgtp_mlcore, libcgtp_sandbox    [optional]
cgtp_tools_ide (module) ─────> libcgtp_expand, libcgtp_depgraph,
                               libcgtp_sandbox, libcgtp_process   [/ide]
cgtp_tools_index (module) ───> libcgtp_expand, libcgtp_match,
                               libcgtp_process                    [/ide]
cgtp_tools_doldoc (module) ──> libdoldoc (prebuilt), libcgtp_expand,
                               libcgtp_sandbox                    [optional]
cgtp_tui_web (module) ───────> libbittyhttp (subproject)          [optional]

libcgtp_debug (request overrides, redaction, fixes; uses
libcgtp_message) is linked by cgtp_app and both providers.
libcgtp_agents (sub-agents, rubber duck; uses libcgtp_message and the
provider contract) is linked by cgtp_app.

cgtp_tools_coreutils ──> libcgtp_expand, libcgtp_sandbox,
                         libcgtp_process, libpcre2-8        [/ide]
cgtp_tools_lsp ────────> libcgtp_expand, libcgtp_sandbox,
                         libcgtp_process                    [/ide]
cgtp_tools_fetch ──────> libcurl                            [optional]
cgtp_tools_remote ─────> libcgtp_sandbox, libcgtp_process   [optional]
cgtp_tools_gdb ────────> libcgtp_sandbox, libcgtp_process   [optional]
cgtp_provider_* ───────> also libcgtp_http for model lists

cgtp_app also links libcgtp_match, libcgtp_usage and libcgtp_expand
(which holds project.c and uses libcgtp_sandbox); libcgtp_api links
libcgtp_usage for spending limits; the terminal and X11 front ends link
libcgtp_match for highlighting.
```

Every library and module also links `libcgtp_module` for `cgtp_strerror`
and the export macros. `libcgtp_message` contains the JSON code and
`cgtp_buf`, which almost everything uses.

## Runtime graph

`cgtp_app` loads the front end, the provider, the clipboard module and the
tool modules; the X11 front end loads the picture decoder itself, on first
use:

| Module | Loaded when | Interface (header) |
| --- | --- | --- |
| `cgtp_tui`, `cgtp_tui_x11` or `cgtp_tui_web` | always, by `frontend=` | `tui/tui.h` (version 5) |
| `cgtp_provider_<name>` | always, by `provider=` | `providers/provider.h` (version 5) |
| `cgtp_clip_x11` | `clipboard=x11`, or `auto` with `$DISPLAY`, terminal UI only | `tui/clipsink.h` |
| `cgtp_tools_<name>` | listed in `tool_modules=`; `ide`, `index`, `lsp` and `coreutils` on `/ide on` | `src/toolhost.h` (toolset) |
| `cgtp_pictures` | the Pictures button of the X11 front end | `tui/pictures.h` |

The app passes the clipboard interface to the terminal UI in
`cgtp_tui_options`. Neither front end knows the other exists.

## Contracts (header-only)

These headers define the boundaries. They contain types and vtables, no code.

| Header | Implemented by | Used by |
| --- | --- | --- |
| `providers/provider.h` | provider modules | `libcgtp_api` (and the app, for setup) |
| `src/toolhost.h` | `libcgtp_tools`, `libcgtp_session`, tool modules | `libcgtp_api`, `provider.h` (tool definitions), the app (toolsets) |
| `tui/tui.h` | both front ends | `cgtp_app` |
| `tui/clipsink.h` | `cgtp_clip_x11` | `cgtp_tui` through the app |
| `tui/pictures.h` | `cgtp_pictures` | `cgtp_tui_x11` |

`toolhost.h` is why the request worker and the tools never link each other.
The worker sees only a `cgtp_tool_host` vtable, and `libcgtp_tools` does not
know providers or the configuration format: the app copies the settings it
needs into `cgtp_tools_options`. Tool modules add their hosts with
`cgtp_tools_add_host()`; built-in names cannot be shadowed. A module gets its
own `<name>.<key>` settings and may answer `/<name>` commands.

Inside `cgtp_tools_gpio`, plugins (`pins`, `uart`, `bus`, `media`, `avr`)
only check a request and translate it; the module core applies approval,
arming and the rate limit to all of them alike (`gpio_internal.h`).

## Responsibilities

| Unit | Owns | Must not |
| --- | --- | --- |
| `libcgtp_process` | `posix_spawn`, pipes, process groups, isolation probe | know what it runs |
| `libcgtp_sandbox` | deciding whether a launcher is trusted | run model code itself |
| `libcgtp_tools` | the closed set of tools, MCP client, approval previews | touch the terminal or storage |
| `libcgtp_api` | the worker thread, tool loop, approvals as events | render, store, read config |
| `libcgtp_http` | one cancellable POST on libcurl | know any API format |
| providers | request/response format of one API | touch the terminal, storage or tools |
| front ends | all user interaction, the clipboard | call providers or storage |
| `cgtp_app` | wiring, conversations, storage, configuration | parse API formats |

## Platform layer

Only `libcgtp_process` and `libcgtp_sandbox` compile against POSIX
(`-D_XOPEN_SOURCE=700`), plus the BittyHTTP sockets subproject. The X11 modules use Xlib's own threading. All other
code stays ISO C with C11 threads. If you need a new OS facility, add it to
the platform layer behind a small portable function; do not call it
directly from application code.

## Threads

| Thread | Runs | Talks through |
| --- | --- | --- |
| UI (main) | app, front end, storage | API event queue, `cgtp_api_answer` |
| API worker (one per loaded provider) | provider `send`, tool calls, MCP server I/O | event queue (text, notices, tool calls, approvals) |
| sub-agents | one thread per agent, joined on shutdown | `libcgtp_agents` lock; usage polled by the UI thread |
| web server | BittyHTTP ticks and request handlers (`frontend=web`) | one mutex shared with the UI thread, never held while writing to a socket |
| fleet workers | one API worker and provider instance per `/fleet` task | their own event queues, drained by the UI thread |
| X11 clipboard watch | answers selection requests | its own display connection, a mutex |
| console pump | moves process output into buffers and pipes | a mutex shared with tool calls |

The worker never touches the front end. An approval is an event; the worker
blocks on a condition variable until the UI answers or the request is
cancelled. Session tools queue actions that the UI thread carries out.
