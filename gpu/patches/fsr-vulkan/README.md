# Local changes to gpu/third_party/fsr-vulkan

The submodule points at upstream FireBurn/FSR-Vulkan (`c64f093`). `build.sh` applies the
patches here to its working tree when they are not applied yet:

- `0001-...`: `BB_FSR4_PROFILE` (GPU time per FSR 4 pass) and `BB_FSR4_STATS` (driver
  statistics of each pass) in the FSR 4 v07 provider.
- `0002-...`: `#include <mutex>` in the FFX Vulkan backend; libc++ (the Windows MSYS2 CLANG64
  build) does not include it transitively.
- `0003-...`: FSR 3.1 frame generation tells the bridge its frame and retires it, so the
  constant buffers and descriptor sets allocated per dispatch are freed (they leaked ~2-3 MB of
  video memory a frame until the GPU ran out, in all three games).
- `0004-...`: the FFX Vulkan backend never picks a protected memory type unless asked for one
  (from Uncharted-Universal, iannitram). RADV lists device-local protected types after the plain
  ones on some GPUs (Ryzen Z1 Extreme / Phoenix) and the type search kept the last match: FSR 3.1's
  resources landed in protected memory, full-screen colour noise.
- `0005-...`: FSR 4 v07: the backend context destroy waits for no device (`vkDeviceWaitIdle`
  needs every queue of the device externally synchronized, and the port's other threads submit
  and present meanwhile: the Alt+Enter device-lost class). The port destroys a context only once
  the GPU has run its frames (`vk_fsr4.cpp`).

The patches have the checkout's line endings, like the submodule's files (LF on Linux, CRLF with
Windows' core.autocrlf): no `.gitattributes` rule makes them LF, since an LF patch does not apply
to a CRLF submodule checkout (the 0.3.6.59 CI build failed that way).
- `0006-...`: FSR 3.1 frame generation with HDR10 output: the frames are `A2B10G10R10` (FFX
  `R10G10B10A2_UNORM`), a format neither the frame generation wrapper nor the bridge mapped, so
  the context was refused ("FSR 3.1 frame generation context creation failed") and FSR 3 frame
  generation stayed off whenever HDR was on. The PQ transfer function was already passed.
