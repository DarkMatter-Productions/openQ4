// Copyright (C) 2026 DarkMatter Productions

#if defined( OPENQ4_APPLE_MOBILE )
// MoltenVK exports Vulkan functions in the executable. Keep volk's identically
// named function pointers in its C++ namespace, including the definitions.
#define VOLK_IMPLEMENTATION
#include "volk.h"

namespace MoltenVK {
extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr( VkInstance instance, const char *name );
}

bool VK_Device_InitLoader( void ) {
	// Bind directly so the linker retains the same entry point SDL looks up.
	volkInitializeCustom( MoltenVK::vkGetInstanceProcAddr );
	return vkCreateInstance != nullptr;
}
#endif
