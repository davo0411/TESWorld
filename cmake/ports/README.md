Overlay ports, for tesworld built on its own (`vcpkg-configuration.json`). vcpkg doesn't take a dependency's overlays, so
a project that includes tesworld with `TESWORLD_WITH_GPU` needs this port among its own.

`directx-headers` is the 1.722.0 preview's headers, because BasicRHI uses ray tracing types that the pinned baseline's
1.619.4 lacks. It only copies the headers. Remove it once `builtin-baseline` has a release that carries them.
