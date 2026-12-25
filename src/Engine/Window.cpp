#include "Window.hpp"
#include "GameStateManager.hpp"
#include <cstdlib>
#include <stb_image_write.h>
#include <string_view>
#ifdef EMSCRIPTEN
#include <emscripten/html5.h>
#endif
// #define _DEBUG_ 1

#ifndef EMSCRIPTEN
void GLAPIENTRY
MessageCallback(GLenum /* source */,
                GLenum type,
                GLuint /* id */,
                GLenum severity,
                GLsizei /* length */,
                const GLchar* message,
                const void* /* userParam */)
{
  std::string msg("[OPENGL DEBUG MESSAGE] ");

  // print error severity
  switch (severity) {
    case GL_DEBUG_SEVERITY_LOW:
      msg.append("\u001b[32m<Low severity> \u001b[0m");

      break;
    case GL_DEBUG_SEVERITY_MEDIUM:
      msg.append("\u001b[33m<Medium severity> \u001b[0m");
      break;
    case GL_DEBUG_SEVERITY_HIGH:
      msg.append("\u001b[31m<High severity> \u001b[0m");
      break;
  }

  // append message to output
  msg.append(message);

  // print message
  switch (type) {
    case GL_DEBUG_TYPE_ERROR:
    case GL_DEBUG_TYPE_UNDEFINED_BEHAVIOR:
      printf("Error: %s\n", msg.c_str());
      break;
    case GL_DEBUG_TYPE_PERFORMANCE:
      printf("Performance issue: %s\n", msg.c_str());
      break;
    default: // Portability, Deprecated, Other
      break;
  }
}
#endif

void
glfw_error(int /* error */, const char* description)
{
  std::cout << description << std::endl;
}

bool
Window::start()
{
  std::cout << "[window] Start" << std::endl;

#ifndef EMSCRIPTEN
  glfwSetErrorCallback(glfw_error);
  // GLFW picks Wayland or X11 from the session by itself.
  // HASTUR_PLATFORM=x11 or =wayland forces one (RenderDoc only captures X11).
  const char* forced = std::getenv("HASTUR_PLATFORM");
  const std::string_view platform = forced ? forced : "";
  if (platform == "x11") {
    glfwInitHint(GLFW_PLATFORM, GLFW_PLATFORM_X11);
  } else if (platform == "wayland") {
    glfwInitHint(GLFW_PLATFORM, GLFW_PLATFORM_WAYLAND);
  }
  bool initialized = glfwInit() == GLFW_TRUE;
  if (!initialized && platform.empty() &&
      glfwPlatformSupported(GLFW_PLATFORM_X11) == GLFW_TRUE) {
    // A Wayland session whose Wayland libraries can't be loaded makes GLFW
    // give up rather than try X11, so try XWayland explicitly.
    std::cout << "[window] Falling back to X11" << std::endl;
    glfwInitHint(GLFW_PLATFORM, GLFW_PLATFORM_X11);
    initialized = glfwInit() == GLFW_TRUE;
  }
  if (initialized) {
    std::cout << "[window] Platform: "
              << (glfwGetPlatform() == GLFW_PLATFORM_WAYLAND ? "Wayland"
                                                             : "X11")
              << std::endl;
  }
#else
  const bool initialized = glfwInit() == GLFW_TRUE;
#endif

  if (initialized) {
#ifdef _DEBUG_
    std::cout << "DEBUG MODE" << std::endl;
    glfwWindowHint(GLFW_OPENGL_DEBUG_CONTEXT, GL_TRUE);
#endif
    // Request desktop OpenGL 3.3 Core profile for RmlUi compatibility
    glfwWindowHint(GLFW_CLIENT_API, GLFW_OPENGL_API);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GL_TRUE);
    // glfwWindowHint(GLFW_SAMPLES, 4);

    return true;
  }

  std::cout << "[window] Failed to init glfw!" << std::endl;
  return false;
}

bool
Window::open()
{

  std::cout << "[window] Open" << std::endl;
  m_window = glfwCreateWindow(m_width, m_height, "Hastur", NULL, NULL);
  if (m_window == NULL) {
    std::cout << "Failed to create GLFW window" << std::endl;
    glfwTerminate();
    return false;
  }
  glfwMakeContextCurrent(m_window);
  glfwSwapInterval(0);

#ifndef EMSCRIPTEN
  if (!gladLoadGLLoader((GLADloadproc)glfwGetProcAddress)) {
    std::cout << "Failed to initialize GLAD" << std::endl;
    return false;
  }
#endif

#ifndef NDEBUG
  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  (void)io;
  io.IniFilename = NULL;

  // Setup Dear ImGui style
  ImGui::StyleColorsDark();

  // Setup Platform/Renderer backends
  ImGui_ImplGlfw_InitForOpenGL(m_window, true);
#ifdef __EMSCRIPTEN__
  ImGui_ImplGlfw_InstallEmscriptenCallbacks(m_window, "#canvas");
#endif
  ImGui_ImplOpenGL3_Init("#version 300 es");
#endif

#ifdef _DEBUG_
  glEnable(GL_DEBUG_OUTPUT);
  glDebugMessageCallback(MessageCallback, 0);
#endif

  return true;
}

bool
Window::closed()
{
  return glfwWindowShouldClose(m_window);
}

bool
Window::close()
{
  std::cout << "[window] Close" << std::endl;
  glfwSetWindowShouldClose(m_window, true);
  return true;
}

void
Window::swap()
{
#ifndef NDEBUG
  ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
#endif
  if (!m_screenshotPath.empty()) {
    writeScreenshot();
  }
  glfwSwapBuffers(m_window);
}

void
Window::writeScreenshot()
{
  i32 width = 0;
  i32 height = 0;
  glfwGetFramebufferSize(m_window, &width, &height);
  if (width > 0 && height > 0) {
    std::vector<u8> pixels(static_cast<size_t>(width) * height * 4);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    // The default framebuffer's alpha is meaningless once UI has blended over
    // it; force opaque so image viewers don't show a washed-out frame.
    for (size_t i = 3; i < pixels.size(); i += 4) {
      pixels[i] = 255;
    }

    // GL rows start at the bottom; a negative stride writes them top-down.
    const i32 stride = width * 4;
    const u8* lastRow =
      pixels.data() + static_cast<size_t>(stride) * (height - 1);
    if (stbi_write_png(
          m_screenshotPath.c_str(), width, height, 4, lastRow, -stride)) {
      std::cout << "[window] Saved screenshot " << m_screenshotPath
                << std::endl;
    } else {
      std::cerr << "[window] Failed to write screenshot " << m_screenshotPath
                << std::endl;
    }
  }
  m_screenshotPath.clear();
}

void
Window::setCursorPosCallback(void (*callback)(GLFWwindow* window,
                                              double xpos,
                                              double ypos))
{
  glfwSetCursorPosCallback(m_window, callback);
}
void
Window::setMouseButtonCallback(
  void (*callback)(GLFWwindow* win, i32 button, i32 action, i32 mods))
{
  glfwSetMouseButtonCallback(m_window, callback);
}
void
Window::setKeyCallback(void (
  *callback)(GLFWwindow* win, i32 key, i32 scancode, i32 action, i32 mods))
{
  glfwSetKeyCallback(m_window, callback);
}

void
Window::setFramebufferSizeCallback(void (*callback)(GLFWwindow* window,
                                                    i32 width,
                                                    i32 height))
{
  glfwSetFramebufferSizeCallback(m_window, callback);
}

#ifdef EMSCRIPTEN
namespace {

// Whether the game wants pointer lock, to tell a lock the browser released
// (Esc, focus loss) from one the game released.
bool g_wantPointerLock = false;

EM_BOOL
onPointerLockChange(int /*eventType*/,
                    const EmscriptenPointerlockChangeEvent* event,
                    void* /*userData*/)
{
  if (!event->isActive && g_wantPointerLock) {
    // Released by the browser: pause, which shows the menu.
    GameStateManager::getInstance().pauseGame();
  }
  return EM_FALSE;
}

} // namespace
#endif

extern "C"
{
  void SetCursorMode(int mode)
  {
    GLFWwindow* window = Window::getInstance().getWindow();
#ifdef EMSCRIPTEN
    static bool listening = false;
    if (!listening) {
      emscripten_set_pointerlockchange_callback(
        EMSCRIPTEN_EVENT_TARGET_DOCUMENT,
        nullptr,
        EM_FALSE,
        onPointerLockChange);
      listening = true;
    }
    g_wantPointerLock = mode == GLFW_CURSOR_DISABLED;
    // Browsers only grant the lock on a click or key press, so hide the
    // cursor over the canvas until then.
    EM_ASM(
      {
        var canvas = Module['canvas'];
        if (canvas) {
          canvas.style.cursor = $0 ? 'none' : '';
        }
      },
      g_wantPointerLock ? 1 : 0);
#endif
    glfwSetInputMode(window, GLFW_CURSOR, mode);
#ifndef EMSCRIPTEN
    // Raw motion avoids pointer warping, which is unreliable on XWayland.
    if (glfwRawMouseMotionSupported() != 0) {
      glfwSetInputMode(window,
                       GLFW_RAW_MOUSE_MOTION,
                       mode == GLFW_CURSOR_DISABLED ? GLFW_TRUE : GLFW_FALSE);
    }
#endif
  }

  void SaveScreenshot(const char* path)
  {
    if (!path) {
      return;
    }
    Window::getInstance().requestScreenshot(path);
  }

  void GetWindowSize(int* outWidth, int* outHeight)
  {
    glfwGetWindowSize(Window::getInstance().getWindow(), outWidth, outHeight);
  }
}
