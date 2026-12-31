# How it hooks

A throwaway Direct3D 9 device gives the address of `Present` (in exclusive
fullscreen the HAL device fails with `D3DERR_DEVICELOST`; the null-reference
device works). That function is hot-patched (its `mov edi, edi` and the five
bytes of padding before it) so the game's own device calls the hook; if the
prologue is already taken, the vtable entry is replaced instead. The hook
saves the device's state in a state block, draws pre-transformed triangles to
the back buffer, and restores everything before calling the real `Present`.
Unloading restores all seven bytes and waits for calls in flight.

Tried on 2026-12-07 with the game in 2560×1440 exclusive fullscreen.
