// heapray-view: Vulkan and window plumbing for Dear ImGui. Two modes:
//   - windowed: a GLFW window and a swapchain (the normal viewer);
//   - headless: no window, frames rendered into an image and saved as PNG (screenshots, tests).
#pragma once

#include <functional>
#include <string>

struct GLFWwindow;

namespace viewer {

struct GfxOptions {
    int width = 1600, height = 1000;
    std::string title = "heapRay";
    bool headless = false;
};

class Gfx {
public:
    ~Gfx();
    // Creates the ImGui context too. False, with a message, if Vulkan or the window fails.
    bool init(const GfxOptions& o, std::string* error);
    // Windowed: runs until the window closes, calling `frame` between ImGui::NewFrame and Render.
    // `may_close`, if given, is asked when the user closes the window: false keeps it open.
    void run(const std::function<void()>& frame, const std::function<bool()>& may_close = {});
    void request_close();   // windowed: as if the user closed the window
    // Headless: renders `frames` frames and saves the last one ("": saves nothing).
    bool screenshot(const std::function<void()>& frame, int frames, const std::string& png, std::string* error);
    float scale() const { return scale_; }
    const std::string& device_name() const { return device_name_; }

private:
    bool headless_ = false;
    float scale_ = 1;
    std::string device_name_;
    GLFWwindow* window_ = nullptr;
    bool initialized_ = false;
};

// Writes an RGBA image as an uncompressed PNG.
bool write_png(const std::string& path, int w, int h, const unsigned char* rgba);

}  // namespace viewer
