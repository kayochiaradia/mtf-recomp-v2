# runtime/gfx/temporal

Renderer-independent code for temporal graphics: no Vulkan, no NVN. Its reference is
`docs/dev/reference/vk-backend.md#object-history`.

| File | Contents |
|---|---|
| `object_history.c/.h` | Keeps the previous frame's bytes of each object's position banks, per view, in two fixed arenas; counts every miss by reason (one replay-thread owner per view, no locks) |
