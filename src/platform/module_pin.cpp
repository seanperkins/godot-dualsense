#include "module_pin.h"

#if defined(_WIN32)
#include <windows.h>
#elif defined(__APPLE__)
#include <dlfcn.h>
#endif

namespace godot_dualsense::platform {

bool pin_current_module() {
#if defined(__linux__)
    return true;
#elif defined(_WIN32)
    HMODULE module = nullptr;
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                             reinterpret_cast<LPCWSTR>(&pin_current_module), &module) != 0;
#elif defined(__APPLE__)
    Dl_info info{};
    if (dladdr(reinterpret_cast<const void *>(&pin_current_module), &info) == 0 || !info.dli_fname) {
        return false;
    }
    return dlopen(info.dli_fname, RTLD_NOLOAD | RTLD_NODELETE) != nullptr;
#else
    return false;
#endif
}

} // namespace godot_dualsense::platform
