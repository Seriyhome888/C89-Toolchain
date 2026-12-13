# C89 Win32 Toolchain — Microsoft Visual Studio 2026 Solution

This solution (`C89Toolchain.sln`) packages all four components of the Win32 C89 compiler, assembler, debugger, and desktop IDE as standalone Visual Studio 2026 (`v145` toolset) C projects supporting both `Win32` (`x86`) and `x64` host builds.

## Solution Structure

- `C89Compiler/` (`c89cc.exe`) — Preprocessor, lexer, recursive-descent C89 parser, AST semantic analyzer, x86 code generator, peephole optimizer, COFF emitter, PE32 linker, and `.c89dbg` source-map generator. Copies bundled C89 headers from `include/` to `$(OutDir)include\`.
- `X86Assembler/` (`x86asm.exe`) — Two-pass Intel-syntax x86 assembler targeting Win32 COFF `.obj`.
- `Win32Debugger/` (`win32dbg.exe`) — Standalone Win32/WOW64 CLI debugger using the Win32 Debug API, DbgHelp, hardware DR0 watchpoints, and `.c89dbg` symbols.
- `ToolchainIDE/` (`ToolchainIDE.exe`) — Native Win32 desktop IDE with RichEdit syntax highlighting, clickable breakpoint gutter, register/stack/locals/memory views, and integrated debug loop.
- `shared/c89dbg_reader.h` — Shared `.c89dbg` sidecar reader used by both `Win32Debugger` and `ToolchainIDE`.
- `include/` — Bundled C89 standard headers (`stdio.h`, `stdlib.h`, `string.h`, `stdint.h`, `stddef.h`, `stdarg.h`, `ctype.h`, `math.h`, `limits.h`, `stdbool.h`).

## Building in Visual Studio 2026

1. Open `C89Toolchain.sln` in Microsoft Visual Studio 2026.
2. Select `Debug` or `Release` and `x64` or `Win32`.
3. Build Solution (`Ctrl+Shift+B`). All binaries (`c89cc.exe`, `x86asm.exe`, `win32dbg.exe`, `ToolchainIDE.exe`) and `include\` headers are placed together in `bin\$(Platform)\$(Configuration)\`.
4. Launch `ToolchainIDE.exe` (or set `ToolchainIDE` as Startup Project and press `F5`).
