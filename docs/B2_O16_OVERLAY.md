# B2-O16 Legacy LiveView overlay

The overlay is a passive presentation consumer of `smoothaf_af_overlay_snapshot`.
It does not call any autofocus, authorization, episode, lens, or STOP operation.
The persistent `smoothaf.overlay_enabled` preference defaults to `0` and is
registered as the 31st module configuration entry.

## Legacy integration

The implementation uses only APIs present in the pinned Legacy Lua Fix tree:

- `lv`, `lv_paused`, `liveview_display_idle()`, `get_global_draw()`;
- `gui_menu_shown()` and `menu_active_and_not_hidden()`;
- `bmp_vram()`, `BMP_LOCK`, `bmp_fill()`, `bmp_draw_rect()`, `bmp_printf()`,
  and `redraw()`. A null `bmp_vram()` result is treated as an invalid buffer;
  this pinned tree exposes no usable `bmp_enabled` symbol for module linkage.

The panel is 248x88 pixels at `(464, 8)` in the safe 720x480 bitmap coordinate
space. It is deliberately placed in the upper-right, away from the usual
left-side Magic Lantern zoom region. Text is fixed-size and bounded; drawing
performs no dynamic allocation and never holds the SmoothAF semaphore.

Drawing requires the preference, non-paused LiveView, `liveview_display_idle()`,
`get_global_draw()`, no visible menu, and a non-null bitmap pointer; shutdown
and deinitialization also suppress drawing. Updates are limited to 200 ms unless
the snapshot or preference changes. The producer publishes an odd/even
sequence-wrapped snapshot, and the renderer copies it with a bounded retry
before drawing.

## Ownership and cleanup limitation

SmoothAF owns only the panel rectangle while it is drawing. It never clears the
whole bitmap. Legacy does not provide a region-owned restore operation, so
hiding or disabling the panel requests the official asynchronous `redraw()`
path; the Canon/ML renderer owns the resulting repaint. The panel is also
suppressed whenever the menu or display-idle gate is unsafe.

The module callback is cooperative: deinitialization marks the overlay inactive,
waits for an in-flight overlay callback for the normal deinit window, then
returns failure if that callback does not quiesce. The Legacy loader provides no
general callback/task join guarantee after unregister/unload; therefore a
non-quiescent callback remains an unload hazard and the module refuses normal
removal in that case. Physical camera validation is still required.
