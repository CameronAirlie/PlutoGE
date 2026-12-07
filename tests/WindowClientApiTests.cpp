#include "PlutoGE/platform/RelativeMouseInput.h"
#include "PlutoGE/platform/Window.h"

#include <GLFW/glfw3.h>
#include <string_view>

int main(int argc, char **argv)
{
    using namespace PlutoGE::platform;

    Window window;
    if (!window.Create({.title = "PlutoGE no-client-API test",
                        .width = 64,
                        .height = 64,
                        .resizable = false,
                        .visible = false}))
        return 1;

    // Windows never carry an OpenGL context: Vulkan presents through its own swapchain.
    if (glfwGetWindowAttrib(static_cast<GLFWwindow *>(window.GetWindow()), GLFW_CLIENT_API) != GLFW_NO_API)
        return 3;
    if (glfwGetCurrentContext() != nullptr)
        return 5;

    auto *native = static_cast<GLFWwindow *>(window.GetWindow());
    // Probe (and release) the platform's relative mouse source before the window creates its own on first lock.
    const bool hasRelativeMouseSource = RelativeMouseInput::Create() != nullptr;
    // Exercise coordinate changes deterministically through the installed
    // callback, without requiring physical mouse input or a focused window.
    const auto cursorCallback = glfwSetCursorPosCallback(native, nullptr);
    glfwSetCursorPosCallback(native, cursorCallback);
    auto &mouse = window.GetInputState().mouseState;
    cursorCallback(native, 10000.0, -10000.0);
    window.SetCursorLocked(true);
    double baselineX, baselineY;
    glfwGetCursorPos(native, &baselineX, &baselineY);
    if (mouse.x != baselineX || mouse.y != baselineY || mouse.deltaX != 0.0 || mouse.deltaY != 0.0) return 24;
    if (glfwGetInputMode(native, GLFW_CURSOR) != GLFW_CURSOR_DISABLED) return 25;
    // Locked motion is unaccelerated: a relative mouse source reads the raw reports off the event queue, and GLFW's
    // raw motion (which would take the process's raw mouse registration from it) is used only without one.
    if (glfwRawMouseMotionSupported() &&
        glfwGetInputMode(native, GLFW_RAW_MOUSE_MOTION) != (hasRelativeMouseSource ? GLFW_FALSE : GLFW_TRUE))
        return 26;
    cursorCallback(native, baselineX + 3.0, baselineY - 2.0);
    window.SetCursorLocked(true); // Repeated gameplay requests must preserve motion.
    if (mouse.deltaX != 3.0 || mouse.deltaY != -2.0) return 27;
    window.SetCursorLockOverride(true);
    glfwGetCursorPos(native, &baselineX, &baselineY);
    if (mouse.x != baselineX || mouse.y != baselineY || mouse.deltaX != 0.0 || mouse.deltaY != 0.0) return 28;
    if (glfwGetInputMode(native, GLFW_CURSOR) != GLFW_CURSOR_NORMAL) return 29;
    window.SetCursorLocked(false);
    window.SetCursorLockOverride(false);
    int resizeCount = 0, resizedWidth = 0, resizedHeight = 0;
    window.SetResizeCallback([&](int width, int height)
    {
        ++resizeCount;
        resizedWidth = width;
        resizedHeight = height;
    });
    window.PollEvents();
    resizeCount = 0;
    glfwSetWindowSize(native, 320, 240);
    glfwSetWindowSize(native, 400, 280);
    glfwSetWindowSize(native, 480, 320);
    if (resizeCount != 0) return 19;
    window.PollEvents();
    const auto coalescedExtent = window.GetExtents();
    if (resizeCount != 1 || resizedWidth != coalescedExtent.width || resizedHeight != coalescedExtent.height) return 20;
    window.PollEvents();
    if (resizeCount != 1) return 21;
    // Native integrations may replace the GLFW callback. Presentation must
    // still recover the actual framebuffer extent on the next event poll.
    const auto resizeCallback = glfwSetFramebufferSizeCallback(native, nullptr);
    glfwSetWindowSize(native, 120, 90);
    window.PollEvents();
    const auto actualExtent = window.GetExtents();
    if (resizeCount != 2 || resizedWidth != actualExtent.width || resizedHeight != actualExtent.height)
        return 22;
    window.PollEvents();
    if (resizeCount != 2) return 23;
    glfwSetFramebufferSizeCallback(native, resizeCallback);
    window.SetResizeCallback(nullptr);
    if (argc > 1 && std::string_view(argv[1]) == "--resize-only")
    {
        window.Close();
        return 0;
    }
    const auto limit = window.GetWindowedSizeLimit();
    if (limit.width <= 0 || limit.height <= 0) return 14;
    if (window.SetWindowedSize(0, 720) || window.SetWindowedSize(limit.width + 1, 540)) return 15;
    if (!window.SetWindowedSize(640, 480)) return 16;
    int x, y, width, height;
    glfwGetWindowPos(native, &x, &y);
    glfwGetWindowSize(native, &width, &height);
    window.SetFullscreen(true);
    if (!window.IsFullscreen() || glfwGetWindowMonitor(native) != nullptr) return 6;
    if (glfwGetWindowAttrib(native, GLFW_DECORATED)) return 7;
    window.SetFullscreen(true); // Idempotence must not overwrite the restore rectangle.
    window.SetFullscreen(false);
    int restoredX, restoredY, restoredWidth, restoredHeight;
    glfwGetWindowPos(native, &restoredX, &restoredY);
    glfwGetWindowSize(native, &restoredWidth, &restoredHeight);
    if (window.IsFullscreen() || !glfwGetWindowAttrib(native, GLFW_DECORATED)) return 8;
    if (x != restoredX || y != restoredY || width != restoredWidth || height != restoredHeight) return 9;
    if (glfwGetWindowAttrib(native, GLFW_CLIENT_API) != GLFW_NO_API) return 10;
    window.SetFullscreen(true);
    if (!window.SetWindowedSize(800, 500) || window.GetWindowedSize().width != 800) return 17;
    window.SetFullscreen(false);
    if (window.GetWindowedSize().width != 800 || window.GetWindowedSize().height != 500) return 18;
    window.Close();
    if (!window.Create({.title = "PlutoGE borderless startup test", .width = 640, .height = 480,
                        .visible = false, .fullscreen = true})) return 11;
    native = static_cast<GLFWwindow *>(window.GetWindow());
    if (!window.IsFullscreen() || glfwGetWindowMonitor(native) || glfwGetWindowAttrib(native, GLFW_DECORATED)) return 12;
    window.SetFullscreen(false);
    glfwGetWindowSize(native, &restoredWidth, &restoredHeight);
    if (restoredWidth != 640 || restoredHeight != 480) return 13;
    window.Close();
    return 0;
}
