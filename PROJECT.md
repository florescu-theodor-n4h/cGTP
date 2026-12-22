Project: Minimal Native C Terminal Client for Claude API

You are an autonomous software engineer tasked with building a small, native terminal-based LLM chat client written in C.

The goal is to create something resembling a minimal terminal version of ChatGPT: a pleasant interactive chat interface, streaming responses, readable Markdown, syntax-highlighted code blocks, and persistent conversations.

This is NOT a coding agent, IDE, or autonomous assistant framework.

Prioritize fast development, simplicity, maintainability, and a working application over architectural sophistication.

1. Development philosophy
Prioritize working software over extensive planning.
Implement incrementally.
Avoid overengineering and unnecessary abstractions.
Keep dependencies minimal.
Do not implement features that are not explicitly requested.
Prefer straightforward C over complicated frameworks.
Do not spend excessive time writing tests or documentation.
Implement minimal but meaningful tests for critical functionality.
Compile and run the application frequently.
Fix compiler warnings and errors as they appear.
Do not leave placeholder implementations for core functionality.
Never claim something works without verifying it.

Make reasonable technical decisions independently. Do not stop to ask questions unless genuinely blocked.

2. Language and platform requirements
C99 as the primary language standard.
C11 threads (<threads.h>) for concurrency.
No POSIX APIs.
No pthreads.
No shelling out to external utilities for application functionality.
No C++.
No Rust.
No Python runtime.
No Node.js.
No Electron.
No scripting-language runtime dependencies.

Use portable standard C wherever possible.

The application should target Linux initially, with an architecture that does not unnecessarily prevent future Windows and macOS support.

For networking, terminal interaction, and other OS-dependent functionality, use dynamically linked libraries rather than implementing platform-specific POSIX code.

If C11 threads are unavailable on a target compiler, fail clearly rather than silently introducing pthread dependencies.

3. Linking and module architecture

This requirement is strict.

Absolutely no static linking.

All dependencies must be dynamically linked.

This includes:

System libraries.
Third-party libraries.
Internal application modules.
Provider implementations.
TUI functionality.

Do not use static archives (.a) or static libraries.

Application modules

Organize the project as follows:

text
project/
├── meson.build
├── meson_options.txt
├── README.md
├── LICENSE
├── src/
│   ├── main.c
│   ├── app.c
│   ├── app.h
│   ├── config.c
│   ├── config.h
│   ├── conversation.c
│   ├── conversation.h
│   ├── message.c
│   ├── message.h
│   ├── api.c
│   ├── api.h
│   ├── storage.c
│   ├── storage.h
│   ├── stream.c
│   ├── stream.h
│   ├── module.c
│   └── module.h
├── tui/
│   ├── tui.h
│   ├── tui.c
│   ├── input.c
│   ├── input.h
│   ├── render.c
│   └── render.h
├── providers/
│   ├── provider.h
│   └── anthropic/
│       ├── meson.build
│       ├── anthropic.c
│       └── anthropic.h
├── tests/
│   ├── meson.build
│   └── test_core.c
└── data/


Adjust the exact number of files when appropriate, but preserve the architectural separation.

Dynamic modules
Every application module under src/ must be built as a dynamically linked shared library.
Every provider under providers/ must be built as a dynamically loadable C module.
All TUI functionality must live in a dynamically linked library.
The main executable should be a thin application bootstrap and module loader.
Load modules at runtime.
Use compiler-generated shared objects.
Use runtime module loading through an appropriate dynamically linked portability library.
Do not link module implementations statically into the executable.
Define clean C interfaces between modules.
Avoid circular dependencies.
Define module ownership and initialization/cleanup responsibilities explicitly.

Use libltdl or another suitable dynamically linked module-loading library. Do not use direct POSIX dlopen().

For internal modules, use a small stable C ABI with explicit initialization, shutdown, and interface versioning.

4. Build system

Use Meson exclusively.

Requirements:

Meson build definitions.
Ninja backend.
Shared libraries only.
No static library targets.
No static dependency fallback.
Explicit dynamic dependency checks.
Compiler warnings enabled.
Debug and release configurations.
Install targets for the executable and shared modules.
Runtime module discovery relative to the installed application location.

Verify the resulting executable and modules do not contain unintended static dependencies.

Use compiler flags appropriate for C99, while enabling C11 threads support.

Do not force a global C11 language standard merely to use threads if the compiler supports the required C11 threading functionality as an extension.

5. Application functionality

Build a minimal terminal chat application.

Core interface

The UI should resemble a traditional terminal chat application.

Layout:

Main conversation area.
Message input area at the bottom.
Optional compact status bar.
Optional conversation navigation panel.

Features:

Streaming assistant responses.
Scrollable conversation history.
Multiline input.
Message submission.
Interrupt/cancel generation.
Clear conversation.
New conversation.
Switch between saved conversations.
Display errors without crashing.

Keyboard shortcuts:

Enter: submit message.
Shift+Enter: newline, if supported by terminal input handling.
Ctrl+C: interrupt generation or exit.
Ctrl+N: new conversation.
Ctrl+L: clear/redraw screen.
PageUp/PageDown: scroll history.
Escape: cancel current operation.

Use Vim-inspired navigation where practical, but do not sacrifice development speed.

6. TUI rendering

All terminal interaction and rendering functionality must be contained in the dynamically linked TUI library.

The application core must not directly manipulate terminal state.

The TUI should support:

Unicode.
Terminal resizing.
Colors.
Scrollable output.
Markdown rendering.
Code blocks.
Syntax highlighting.
Distinct styling for user and assistant messages.
Clear visual separation between messages.

Code blocks should have:

Language labels when available.
Syntax highlighting.
Readable indentation.
Copy-to-clipboard support if reasonably portable.

Avoid attempting to implement a complete browser-grade Markdown renderer.

Support a practical Markdown subset:

Headings.
Bold and italic.
Inline code.
Fenced code blocks.
Lists.
Blockquotes.
Links.
Tables if development effort permits.

Use an existing dynamically linked Markdown or syntax-highlighting library where practical.

7. Provider architecture

Providers must be dynamically loaded modules.

Define a provider interface in providers/provider.h.

The interface should support:

Provider initialization.
Provider cleanup.
Authentication configuration.
Model selection.
Message submission.
Streaming response callbacks.
Cancellation.
Error reporting.

Implement Anthropic as the initial provider.

Anthropic API

Use the official Anthropic Messages API.

Requirements:

API key authentication through environment variable or configuration.
Support ANTHROPIC_API_KEY.
Configurable model.
Configurable maximum output tokens.
Streaming through Server-Sent Events.
Correct handling of partial network reads.
Correct handling of SSE event boundaries.
Handle API errors.
Handle rate limiting.
Handle interrupted connections.
Support system prompts.
Maintain conversation context.

Do not hardcode API keys.

Do not implement agent tools, function calling, MCP, shell execution, file access, or autonomous workflows.

The application is strictly a conversational client.

8. Concurrency

Use C11 threads.

The UI must remain responsive while network requests are running.

Use a background worker for API requests.

Requirements:

Thread-safe message/event communication.
Correct synchronization.
No concurrent unsynchronized access to shared state.
Safe cancellation.
Safe shutdown.
No detached threads with uncontrolled lifetimes.

Keep concurrency simple. Prefer a mutex-protected queue and condition variable over an elaborate event system.

The TUI thread owns terminal rendering.

Background threads must never directly render to the terminal.

9. Storage

Persist conversations locally.

Use a simple, robust storage format.

Requirements:

Conversations survive application restarts.
Preserve message order.
Store timestamps.
Store conversation metadata.
Avoid corrupting existing conversations on interrupted writes.

Use SQLite through its dynamically linked library, or another practical dynamically linked storage solution.

ACID principles

Treat storage as transactional.

Atomicity: a conversation update either commits completely or does not.
Consistency: enforce valid message and conversation structures.
Isolation: concurrent operations must not expose partially updated state.
Durability: committed conversations survive application termination and restart.

Use transactions for logical conversation updates.

Do not silently discard failed writes.

10. Configuration

Support a simple configuration file.

Example:

ini
provider=anthropic
model=claude-sonnet-4-5
max_tokens=4096
theme=dark
streaming=true


Allow environment variables to override sensitive settings.

Keep configuration straightforward.

11. Error handling

Use explicit error codes and error messages.

Do not:

Ignore allocation failures.
Ignore network errors.
Ignore failed writes.
Continue with invalid module interfaces.
Silently swallow API errors.
Crash on malformed API responses.

Ensure cleanup happens on all normal error paths.

Avoid unnecessary defensive-programming frameworks.

12. Testing strategy

Testing is intentionally lightweight.

Prioritize application development.

Implement only meaningful tests for:

Message serialization/deserialization.
Conversation storage and transaction rollback.
Provider interface initialization.
SSE parsing, including split network chunks.
Basic configuration parsing.

Do not create extensive mocks or elaborate test infrastructure.

Perform manual smoke testing of:

Application startup.
API connection.
Streaming.
Conversation persistence.
Terminal resizing.
Clean shutdown.
13. Git workflow and commit conventions

Use Git throughout development.

Make frequent, small, logically separated commits.

All commit messages MUST be written in Romanian without diacritics.

Examples:

text
Adauga structura initiala a proiectului
Configureaza sistemul de build Meson
Implementeaza interfata pentru provideri
Adauga suport pentru API-ul Anthropic
Implementeaza raspunsurile in streaming
Adauga persistenta conversatiilor
Imbunatateste randarea codului
Corecteaza gestionarea erorilor de retea


Rules:

Romanian only.
No Romanian diacritics.
Use imperative phrasing.
Keep commits concise.
One logical change per commit.
Never commit broken intermediate states.
Do not amend existing commits unless explicitly necessary.
Do not force-push.
Do not commit API keys, credentials, or personal configuration.
14. Development order

Work in this order to minimize wasted effort.

Phase 1: Foundation
Initialize Git.
Create Meson project.
Configure compiler and dependencies.
Establish dynamic module architecture.
Create thin executable.
Verify runtime module loading.

Commit.

Phase 2: TUI
Implement dynamic TUI library.
Basic layout.
Input handling.
Scrolling.
Basic message rendering.

Commit.

Phase 3: Provider
Define provider ABI.
Implement Anthropic provider.
Implement HTTP requests.
Implement streaming SSE parser.
Add background worker.

Commit.

Phase 4: Chat
Connect UI, application core, and provider.
Implement conversation handling.
Add cancellation.
Handle errors.

Commit.

Phase 5: Persistence
Implement conversation storage.
Add SQLite transactions.
Add conversation navigation.

Commit.

Phase 6: Polish
Markdown.
Syntax highlighting.
Themes.
Keyboard shortcuts.
Smoke tests.
README.

Commit.

15. Definition of done

The project is complete when:

It builds with Meson.
It uses C99 as the primary language baseline.
It uses C11 threads.
It has no POSIX API dependencies in application code.
It uses no static linking.
Core application modules are dynamically linked.
Providers are dynamically loaded modules.
All TUI functions live in a dynamic library.
Anthropic API integration works.
Responses stream into the terminal.
Markdown and code blocks render legibly.
Conversations persist across restarts.
Storage updates use ACID transactions.
No agent or tool-execution functionality exists.
The application can exit cleanly.
Final instructions

Start implementing immediately.

Do not spend time producing a lengthy architectural proposal before writing code.

First inspect the repository and available compiler/dependency environment.

Then establish the build system and dynamic module architecture.

Work incrementally, compile frequently, and commit every coherent milestone using Romanian commit messages without diacritics.

The priority is a small, fast, native C terminal chat client that does one thing exceptionally well: chatting with Claude.
