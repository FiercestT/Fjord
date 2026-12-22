# Fjord

A small C library for native windows, input, clipboard access and software rendering on Windows, Linux (X11 and Wayland) and macOS. 

Fjord powers [Torden](https://github.com/FiercestT/Torden), making it the fastest, least resource intensive terminal out there.

See the examples [Hello](examples/hello.c) and [Paint](examples/paint.c).

Include [fjord.h](include/fjord.h) and compile the platform sources into your app.

On Linux, enable `FJ_HAS_X11` or `FJ_HAS_WAYLAND` (or both). Wayland uses `wayland-scanner` to generate the protocol files. Use `FJ_MEMORY_ONLY` for headless builds.

