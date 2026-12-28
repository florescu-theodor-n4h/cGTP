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
                 └──> libcgtp_tools ───────> libcgtp_sandbox ──> libcgtp_process
                                     └─────> libcgtp_process

cgtp_tui (module) ──────> libcgtp_process (wl-copy), ncursesw, prettyprint
cgtp_tui_x11 (module) ──> Xaw, Xt, X11                         [optional]
cgtp_clip_x11 (module) ─> X11                                  [optional]

cgtp_provider_anthropic (module) ──> libcgtp_http ──> libcurl
cgtp_provider_openai (module) ─────> libcgtp_http     [secondary]
        both ──> libcgtp_stream (SSE), libcgtp_message (JSON)
```

Every library and module also links `libcgtp_module` for `cgtp_strerror`
and the export macros. `libcgtp_message` contains the JSON code and
`cgtp_buf`, which almost everything uses.

## Runtime graph

`cgtp_app` is the only module that loads others:

| Module | Loaded when | Interface (header) |
| --- | --- | --- |
| `cgtp_tui` or `cgtp_tui_x11` | always, by `frontend=` | `tui/tui.h` |
| `cgtp_provider_<name>` | always, by `provider=` | `providers/provider.h` |
| `cgtp_clip_x11` | `clipboard=x11`, or `auto` with `$DISPLAY`, terminal UI only | `tui/clipsink.h` |

The app passes the clipboard interface to the terminal UI in
`cgtp_tui_options`. Neither front end knows the other exists.

## Contracts (header-only)

These headers define the boundaries. They contain types and vtables, no code.

| Header | Implemented by | Used by |
| --- | --- | --- |
| `providers/provider.h` | provider modules | `libcgtp_api` (and the app, for setup) |
| `src/toolhost.h` | `libcgtp_tools` | `libcgtp_api`, `provider.h` (tool definitions) |
| `tui/tui.h` | both front ends | `cgtp_app` |
| `tui/clipsink.h` | `cgtp_clip_x11` | `cgtp_tui` through the app |

`toolhost.h` is why the request worker and the tools never link each other.
The worker sees only a `cgtp_tool_host` vtable, and `libcgtp_tools` does not
know providers or the configuration format: the app copies the settings it
needs into `cgtp_tools_options`.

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
(`-D_XOPEN_SOURCE=700`). The X11 modules use Xlib's own threading. All other
code stays ISO C with C11 threads. If you need a new OS facility, add it to
the platform layer behind a small portable function; do not call it
directly from application code.

## Threads

| Thread | Runs | Talks through |
| --- | --- | --- |
| UI (main) | app, front end, storage | API event queue, `cgtp_api_answer` |
| API worker | provider `send`, tool calls, MCP server I/O | event queue (text, notices, approvals) |
| X11 clipboard watch | answers selection requests | its own display connection, a mutex |

The worker never touches the front end. An approval is an event; the worker
blocks on a condition variable until the UI answers or the request is
cancelled.
