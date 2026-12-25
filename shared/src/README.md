# Shared code

Everything the clients have in common: the menu (`ui`), the module and settings framework (`modules`), the config
files (`core`), the frosted backdrop (`gfx`) and the modules that need nothing special from the game. Every
build compiles these folders together with its own `src` (`1.1.5\Dll\src`, or `gdk\Dll\src` for all GDK versions); headers are included by name.

What that `src` must provide: `core/version.h`, `core/paths.h`, `ui/theme.h`, `gfx/world.h`, `gfx/doll.h`,
`modules/camera.h`, `modules/common.h` and the `Modules::Engine...` functions declared in `modules/modules.h` (registry.cpp).
Offsets, hooks and rendering (D3D11 in 1.1.5, D3D12 in the GDK versions) stay there.
