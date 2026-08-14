#include "platform/egl_headless.hpp"

#include <EGL/egl.h>
#include <EGL/eglext.h>

#include <string_view>

#include "render/gl.hpp"
#include "util/log.hpp"

namespace slop {
namespace {

bool has_extension(const char* extensions, std::string_view wanted) {
    if (extensions == nullptr) return false;
    for (std::string_view rest(extensions); !rest.empty();) {
        const auto space = rest.find(' ');
        const auto token = rest.substr(0, space);
        if (token == wanted) return true;
        if (space == std::string_view::npos) break;
        rest.remove_prefix(space + 1);
    }
    return false;
}

Result<EGLDisplay> open_display() {
    const char* client_extensions = eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS);

    if (has_extension(client_extensions, "EGL_MESA_platform_surfaceless")) {
        auto get_platform_display = reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(
            eglGetProcAddress("eglGetPlatformDisplayEXT"));
        if (get_platform_display != nullptr) {
            EGLDisplay display =
                get_platform_display(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, nullptr);
            if (display != EGL_NO_DISPLAY) return display;
        }
        log::warn("EGL_MESA_platform_surfaceless advertised but unusable; falling back");
    }

    // Works when EGL_DEFAULT_DISPLAY resolves without a display server, e.g.
    // when the loader picks a device platform on its own.
    EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (display == EGL_NO_DISPLAY)
        return fail(
            "no usable EGL display: surfaceless EGL needs Mesa (libegl-mesa0) and a driver "
            "such as llvmpipe (libgl1-mesa-dri)");
    return display;
}

}  // namespace

EglHeadless::~EglHeadless() {
    auto display = static_cast<EGLDisplay>(display_);
    if (display == nullptr) return;
    eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (context_ != nullptr) eglDestroyContext(display, static_cast<EGLContext>(context_));
    eglTerminate(display);
}

Status EglHeadless::init() {
    auto display = open_display();
    if (!display) return std::unexpected(display.error());
    display_ = *display;

    EGLint major = 0;
    EGLint minor = 0;
    if (eglInitialize(*display, &major, &minor) != EGL_TRUE) {
        display_ = nullptr;  // nothing to terminate
        return fail("eglInitialize failed (0x{:x})", static_cast<unsigned>(eglGetError()));
    }
    log::info("EGL {}.{} | {}", major, minor, eglQueryString(*display, EGL_VENDOR));

    if (eglBindAPI(EGL_OPENGL_API) != EGL_TRUE)
        return fail("this EGL has no desktop OpenGL support (eglBindAPI failed)");

    // No surface is ever created, but a config is still needed for the context.
    const EGLint config_attrs[] = {EGL_SURFACE_TYPE,    EGL_PBUFFER_BIT,
                                   EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
                                   EGL_RED_SIZE,        8,
                                   EGL_GREEN_SIZE,      8,
                                   EGL_BLUE_SIZE,       8,
                                   EGL_ALPHA_SIZE,      8,
                                   EGL_NONE};
    EGLConfig config = nullptr;
    EGLint config_count = 0;
    if (eglChooseConfig(*display, config_attrs, &config, 1, &config_count) != EGL_TRUE ||
        config_count == 0)
        return fail("no EGL config with desktop OpenGL support");

    const EGLint context_attrs[] = {EGL_CONTEXT_MAJOR_VERSION,
                                    3,
                                    EGL_CONTEXT_MINOR_VERSION,
                                    3,
                                    EGL_CONTEXT_OPENGL_PROFILE_MASK,
                                    EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT,
                                    EGL_NONE};
    EGLContext context = eglCreateContext(*display, config, EGL_NO_CONTEXT, context_attrs);
    if (context == EGL_NO_CONTEXT)
        return fail("eglCreateContext for GL 3.3 core failed (0x{:x})",
                    static_cast<unsigned>(eglGetError()));
    context_ = context;

    if (eglMakeCurrent(*display, EGL_NO_SURFACE, EGL_NO_SURFACE, context) != EGL_TRUE)
        return fail("eglMakeCurrent without a surface failed (0x{:x})",
                    static_cast<unsigned>(eglGetError()));

    return gl::load(reinterpret_cast<GLADloadfunc>(eglGetProcAddress));
}

}  // namespace slop
