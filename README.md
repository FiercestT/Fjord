# Fjord

A small C17 library for native windows, input, clipboard access and software rendering on Windows, Linux (X11 and Wayland) and macOS.

Include [fjord.h](include/fjord.h) and compile the platform sources into your app. Draw into `fj_frame()` and pass the changed rectangles to `fj_present()`.

On Linux, enable `FJ_HAS_X11` or `FJ_HAS_WAYLAND` (or both). Wayland uses `wayland-scanner` to generate the protocol files. Use `FJ_MEMORY_ONLY` for headless builds.

[Hello](examples/hello.c) opens a window. [Paint](examples/paint.c) shows partial redraws and pointer capture.
