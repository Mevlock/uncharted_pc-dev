// bbport: the game window. Created by the VideoOut driver on first open; the
// event pump runs on the port's window thread (see window.cpp).
#pragma once
#include <atomic>
#include <mutex>
#include <string>
#include "common/types.h"

struct SDL_Window;

namespace Frontend {

enum class WindowSystemType : u8 { Headless, Windows, X11, Wayland, Metal };

struct WindowSystemInfo {
    void* display_connection = nullptr;
    void* render_surface = nullptr;
    float render_surface_scale = 1.0f;
    WindowSystemType type = WindowSystemType::Headless;
};

class WindowSDL {
public:
    WindowSDL(s32 width, s32 height, const char* title);
    ~WindowSDL();
    s32 GetWidth() const { return width.load(std::memory_order_relaxed); }
    s32 GetHeight() const { return height.load(std::memory_order_relaxed); }
    /// bbport: the size the picture is made at (the presenter's frames; gpu/shim/bbport_sizes.h): the window's pixels,
    /// or in fullscreen the Fullscreen resolution (BB_FULLSCREEN_RES) when one below the screen's is chosen. The
    /// swapchain stays at the window's size and the presenter scales the picture into it (borderless only).
    s32 GetOutputWidth() const { return output_width.load(std::memory_order_relaxed); }
    s32 GetOutputHeight() const { return output_height.load(std::memory_order_relaxed); }
    /// bbport: the window's pixels and the output size as one snapshot: the window thread publishes them together
    /// after a change (review 2026-11-27b window M3: read one by one, a frame between the two stores saw a new
    /// output with the old window size and was shown scaled and offset).
    struct Sizes {
        s32 width, height, output_width, output_height;
    };
    Sizes GetSizes() const {
        const u64 v = sizes.load(std::memory_order_acquire);
        return {s32(v & 0xffff), s32((v >> 16) & 0xffff), s32((v >> 32) & 0xffff), s32(v >> 48)};
    }
    /// bbport: the presenter's first picture is on the swapchain: the window, created hidden at its final size and
    /// mode, is shown (the window thread; no empty window or resize before the first picture).
    void NotePresented() { presented.store(true, std::memory_order_release); }
    SDL_Window* GetSDLWindow() const { return window; }
    WindowSystemInfo GetWindowInfo() const { return window_info; }
    bool IsOpen() const { return is_open.load(std::memory_order_relaxed); }
    /// Processes pending window events. Returns false once the user closed the window.
    bool PollEvents();
    /// Keyboard text entry for the system IME dialog; typed text shows in the title bar.
    void BeginTextInput(const std::string& initial, const std::string& prompt);
    /// 0 while typing, 1 confirmed (Enter), 2 cancelled (Escape); text is UTF-8.
    int PollTextInput(std::string& text);

private:
    std::atomic<s32> width, height;
    std::atomic<s32> output_width{0}, output_height{0};
    std::atomic<u64> sizes{0}; ///< GetSizes: width, height, output_width, output_height, 16 bits each
    /// Window thread: GetSizes' snapshot from the four values above, once they are all set.
    void PublishSizes();
    std::atomic<bool> presented{false};
    bool shown{false};
    u64 created_ns{0};
    /// Window thread: output_width / output_height from the window's size and mode (logged when they change).
    void UpdateOutputSize();
    /// Window thread: shows the hidden window once the first picture is presented (or after 10 s without one).
    void ShowWhenPresented();
    std::atomic<bool> is_open{true};
    std::mutex text_mutex;
    bool text_requested{}, text_active{};
    int text_state{};
    std::string text, text_prompt, base_title;
    void UpdateTextTitle();
    SDL_Window* window{};
    WindowSystemInfo window_info{};
};

} // namespace Frontend
