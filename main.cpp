#define VK_CHECK(call) \
    do { \
        VkResult result = call; \
        if (result != VK_SUCCESS) { \
            throw std::runtime_error("Vulkan error at " + std::string(__FILE__) + ":" + std::to_string(__LINE__)); \
        } \
    } while(0)

// Helper to deduce shaderc shader kind from file extension
shaderc_shader_kind getShaderKind(const std::string& extension)
{
  if (extension == ".vert") return shaderc_glsl_vertex_shader;
  if (extension == ".frag") return shaderc_glsl_fragment_shader;
  if (extension == ".comp") return shaderc_glsl_compute_shader;
  if (extension == ".geom") return shaderc_glsl_geometry_shader;
  if (extension == ".tesc") return shaderc_glsl_tess_control_shader;
  if (extension == ".tese") return shaderc_glsl_tess_evaluation_shader;
  throw std::runtime_error("Unknown shader file extension: " + extension);
}

/**
 * Loads, compiles, and creates a Vulkan shader module from a GLSL source file.
 *
 * @param device     The logical Vulkan device.
 * @param filePath   Path to the GLSL shader source file.
 * @return           The created VkShaderModule handle.
 */
VkShaderModule createShaderModuleFromFile(VkDevice device, const std::string& filePath, const std::vector<std::string>& defines = {})
{
  // 1. Read the GLSL file contents
  std::ifstream file(filePath, std::ios::ate | std::ios::binary);
  if (!file.is_open())
  {
    throw std::runtime_error("Failed to open shader file: " + filePath);
  }

  size_t fileSize = static_cast<size_t>(file.tellg());
  std::string sourceCode(fileSize, '\0');
  file.seekg(0);
  file.read(&sourceCode[0], fileSize);
  file.close();

  // 2. Extract extension to determine shader kind
  size_t lastDot = filePath.find_last_of('.');
  std::string extension = (lastDot == std::string::npos) ? "" : filePath.substr(lastDot);
  shaderc_shader_kind kind = getShaderKind(extension);

  // 3. Compile GLSL to SPIR-V using shaderc
  shaderc::Compiler compiler;
  shaderc::CompileOptions options;
  for (auto& d : defines)
  {
    size_t eq = d.find('=');
    if (eq == std::string::npos)
      options.AddMacroDefinition(d);
    else
      options.AddMacroDefinition(d.substr(0, eq), d.substr(eq + 1));
  }

  // Optional: Enable optimization or debugging symbols if needed
  // options.SetOptimizationLevel(shaderc_optimization_level_performance);

  shaderc::SpvCompilationResult moduleResult = compiler.CompileGlslToSpv(
    sourceCode, kind, filePath.c_str(), options
  );

  if (moduleResult.GetCompilationStatus() != shaderc_compilation_status_success)
  {
    throw std::runtime_error("Shader compilation error (" + filePath + "):\n" +
      moduleResult.GetErrorMessage());
  }

  // 4. Create the Vulkan shader module from the SPIR-V bytecode
  std::vector<uint32_t> spirv(moduleResult.cbegin(), moduleResult.cend());

  VkShaderModuleCreateInfo createInfo{};
  createInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
  createInfo.codeSize = spirv.size() * sizeof(uint32_t);
  createInfo.pCode = spirv.data();

  VkShaderModule shaderModule;
  VkResult result = vkCreateShaderModule(device, &createInfo, nullptr, &shaderModule);
  if (result != VK_SUCCESS)
  {
    throw std::runtime_error("Failed to create Vulkan shader module!");
  }

  return shaderModule;
}

uint32_t SelectQueue(VkPhysicalDevice device)
{
  uint32_t families = 0;
  vkGetPhysicalDeviceQueueFamilyProperties(device, &families, nullptr);
  std::vector<VkQueueFamilyProperties> familiesProps(families);
  vkGetPhysicalDeviceQueueFamilyProperties(device, &families, familiesProps.data());

  for (uint32_t index = 0; index < families; index++)
  {
    if (familiesProps[index].queueFlags & VK_QUEUE_GRAPHICS_BIT != 0)
    {
      return index;
    }
  }
  return -1;
}

struct Config
{
  bool dynamicRendering = false; // DYNREND=1: vkCmdBeginRendering instead of a render pass
  bool dynamicState = false;     // DYNSTATE=1: VK_EXT_attachment_feedback_loop_dynamic_state instead of the pipeline flag
  bool toggle = false;           // TOGGLE=1: disable/enable the feedback loop around the in-pass barrier (needs DYNSTATE=1)
  int barrierMode = 0;           // BARRIER: 0 = memory barrier, 1 = image barrier (GENERAL-like, same layout), 2 = none (negative control)
  int layers = 8;                // LAYERS: number of overlapping layers of 10x10 quads, one barrier after each layer
  int grid = 10;                 // GRID: quads per row/column in each layer (1 = a single quad per layer)
  int scalePct = 18;             // SCALE: quad edge length in percent of clip space (200 = full screen when GRID=1)
  int mix = 0;                   // MIX=1: odd layers use additive blending with the feedback loop disabled instead of reading in the shader
  int flBit = 1;                 // FLBIT=0: omit VK_DEPENDENCY_FEEDBACK_LOOP_BIT_EXT from the in-pass barrier (what Cemu does)
  int mrt = 0;                   // MRT=1: 4 colour attachments (write mask 0 on slot 2); MRT=2: Cemu capture layout, 8 slots [0,1,UNUSED,2,UNUSED,3,UNUSED,UNUSED] with the shader writing locations 0,1,3,5
  int depth = 0;                 // DEPTH=1: LESS_EQUAL depth test (no writes), DEPTH=2: same with a feedback loop depth layout
  int swz = 0;                   // SWZ=1: sample through an RG01 swizzled view (compare only R)
  int pointSampler = 0;          // SAMPLER=1: texture() with a NEAREST sampler instead of texelFetch
  int overlap = 1;               // OVERLAP=N: N fully overlapping instances inside each draw (intra-draw read-after-write; reference blends in order)
  int discardPx = 0;             // DISCARD=1: both shaders discard a varying pixel pattern after sampling (like the Kill() in the Cemu shader)
  int indexed = 0;               // INDEXED=1: vkCmdDrawIndexed
  int maskSlot = 2;              // MASKSLOT=n: colour write mask 0 on slot n (-1 = none), only with MRT=1
  int shiftX = 0;                // SHIFTX/SHIFTY: sample the pixel at (x+SHIFTX, y+SHIFTY) instead of the same pixel (needs GRID=1, MIX=0; reference is simulated on the CPU)
  int shiftY = 0;
  int halves = 0;                // HALVES=1 (GRID=1, MIX=0): even layers write the left half reading the right half (x+W/2), odd layers the reverse; no intra-draw race, CPU-simulated reference
  int rebind = 0;                // REBIND=1: rebind the (identical) descriptor set before every draw
  int cemuBarrier = 0;           // CEMUBAR=1: use the exact stage/access masks of the Cemu in-pass barrier (incl. depth + fragment tests)
  int frames = 0;                // FRAMES: exit after N frames (0 = run forever)
};

static int envInt(const char* name, int def)
{
  const char* v = getenv(name);
  return v ? atoi(v) : def;
}

static uint32_t findMemoryType(VkPhysicalDevice dev, uint32_t typeBits, VkMemoryPropertyFlags props)
{
  VkPhysicalDeviceMemoryProperties mp;
  vkGetPhysicalDeviceMemoryProperties(dev, &mp);
  for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
  {
    if ((typeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & props) == props)
      return i;
  }
  throw std::runtime_error("no suitable memory type");
}

static float halfToFloat(uint16_t h)
{
  uint32_t sign = (h >> 15) & 1, exp = (h >> 10) & 0x1f, man = h & 0x3ff;
  float v;
  if (exp == 0)
    v = std::ldexp((float)man, -24);
  else if (exp == 31)
    v = man ? NAN : INFINITY;
  else
    v = std::ldexp((float)(man | 0x400), (int)exp - 25);
  return sign ? -v : v;
}

constexpr VkFormat kBackingFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
int windowWidth = 512;
int windowHeight = 512;

int main()
{
  Config cfg;
  cfg.dynamicRendering = envInt("DYNREND", 0) != 0;
  cfg.dynamicState = envInt("DYNSTATE", 0) != 0;
  cfg.toggle = envInt("TOGGLE", 0) != 0;
  cfg.barrierMode = envInt("BARRIER", 0);
  cfg.layers = envInt("LAYERS", 8);
  cfg.frames = envInt("FRAMES", 0);
  cfg.flBit = envInt("FLBIT", 1);
  cfg.mix = envInt("MIX", 0);
  cfg.mrt = envInt("MRT", 0);
  cfg.depth = envInt("DEPTH", 0);
  cfg.swz = envInt("SWZ", 0);
  cfg.pointSampler = envInt("SAMPLER", 0);
  cfg.indexed = envInt("INDEXED", 0);
  cfg.rebind = envInt("REBIND", 0);
  cfg.maskSlot = envInt("MASKSLOT", 2);
  cfg.halves = envInt("HALVES", 0);
  cfg.overlap = std::max(1, envInt("OVERLAP", 1));
  cfg.discardPx = envInt("DISCARD", 0);
  cfg.shiftX = envInt("SHIFTX", 0);
  cfg.shiftY = envInt("SHIFTY", 0);
  cfg.cemuBarrier = envInt("CEMUBAR", 0);
  // SIZE=WxH (e.g. SIZE=1920x1080): larger render area so RADV's GFX9 binning splits the pass into multiple bins
  if (const char* sizeEnv = getenv("SIZE"))
    if (sscanf(sizeEnv, "%dx%d", &windowWidth, &windowHeight) != 2)
      fprintf(stderr, "ignoring malformed SIZE=%s\n", sizeEnv);
  cfg.grid = std::max(1, envInt("GRID", 10));
  cfg.scalePct = envInt("SCALE", 18);
  printf("config: DYNREND=%d DYNSTATE=%d TOGGLE=%d BARRIER=%d LAYERS=%d GRID=%d SCALE=%d MIX=%d FLBIT=%d MRT=%d DEPTH=%d SWZ=%d SAMPLER=%d INDEXED=%d REBIND=%d CEMUBAR=%d MASKSLOT=%d SHIFTX=%d SHIFTY=%d HALVES=%d OVERLAP=%d DISCARD=%d SIZE=%dx%d\n", cfg.dynamicRendering, cfg.dynamicState, cfg.toggle, cfg.barrierMode, cfg.layers, cfg.grid, cfg.scalePct, cfg.mix, cfg.flBit, cfg.mrt, cfg.depth, cfg.swz, cfg.pointSampler, cfg.indexed, cfg.rebind, cfg.cemuBarrier, cfg.maskSlot, cfg.shiftX, cfg.shiftY, cfg.halves, cfg.overlap, cfg.discardPx, windowWidth, windowHeight);

  SDL_Init(SDL_INIT_VIDEO);
  SDL_Window* win = SDL_CreateWindow("feedbackloop repro", windowWidth, windowHeight, SDL_WINDOW_VULKAN);
  assert(win);

  SDL_ShowWindow(win);

  Uint32 sdlExtensionCount = 0;
  const char* const* sdlExtensions = SDL_Vulkan_GetInstanceExtensions(&sdlExtensionCount);
  if (!sdlExtensions)
  {
    SDL_Log("SDL_Vulkan_GetInstanceExtensions failed: %s", SDL_GetError());
    return 1;
  }

  VkApplicationInfo appInfo = {
    .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
    .pApplicationName = "feedback loop bug repro sample",
    .applicationVersion = VK_MAKE_VERSION(1, 0, 0),
    .pEngineName = "",
    .engineVersion = VK_MAKE_VERSION(1, 0, 0),
    .apiVersion = VK_API_VERSION_1_3
  };

  VkInstanceCreateInfo createInfo = {
    .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
    .pApplicationInfo = &appInfo,
    .enabledExtensionCount = sdlExtensionCount,
    .ppEnabledExtensionNames = sdlExtensions,
  };

  VkInstance instance;
  if (vkCreateInstance(&createInfo, NULL, &instance) != VK_SUCCESS)
  {
    SDL_Log("Failed to create Vulkan instance");
    return 1;
  }

  VkSurfaceKHR surface;
  if (!SDL_Vulkan_CreateSurface(win, instance, NULL, &surface))
  {
    SDL_Log("SDL_Vulkan_CreateSurface failed: %s", SDL_GetError());
    return 1;
  }

  VkPhysicalDevice physDevice = VK_NULL_HANDLE;
  uint32_t devices = 1;
  vkEnumeratePhysicalDevices(instance, &devices, &physDevice);

  float queue_priority = 0.0f;
  uint32_t queueFamilyIndex = SelectQueue(physDevice);
  VkDeviceQueueCreateInfo queue_create_info = {
    .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
    .pNext = nullptr,
    .flags = 0,
    .queueFamilyIndex = queueFamilyIndex,
    .queueCount = 1,
    .pQueuePriorities = &queue_priority
  };


  std::vector<const char*> enabled_extensions = {};
  enabled_extensions.emplace_back("VK_KHR_swapchain");
  enabled_extensions.emplace_back("VK_EXT_attachment_feedback_loop_layout");
  if (cfg.dynamicState)
    enabled_extensions.emplace_back("VK_EXT_attachment_feedback_loop_dynamic_state");

  VkPhysicalDeviceFeatures physical_device_features =
  {
    .fillModeNonSolid = VK_TRUE
  };
  VkPhysicalDeviceAttachmentFeedbackLoopLayoutFeaturesEXT features = {
    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_FEATURES_EXT,
    .pNext = nullptr,
    .attachmentFeedbackLoopLayout = VK_TRUE
  };
  VkPhysicalDeviceAttachmentFeedbackLoopDynamicStateFeaturesEXT dynStateFeatures = {
    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ATTACHMENT_FEEDBACK_LOOP_DYNAMIC_STATE_FEATURES_EXT,
    .pNext = nullptr,
    .attachmentFeedbackLoopDynamicState = VK_TRUE
  };
  VkPhysicalDeviceVulkan13Features vk13Features = {
    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
    .pNext = cfg.dynamicState ? (void*)&dynStateFeatures : nullptr,
    .dynamicRendering = VK_TRUE
  };
  features.pNext = &vk13Features;
  VkDeviceCreateInfo device_create_info = {
    .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
    .pNext = &features,
    .flags = 0,
    .queueCreateInfoCount = 1,
    .pQueueCreateInfos = &queue_create_info,
    .enabledLayerCount = 0,
    .ppEnabledLayerNames = nullptr,
    .enabledExtensionCount = (uint32_t)enabled_extensions.size(),
    .ppEnabledExtensionNames = enabled_extensions.data(),
    .pEnabledFeatures = &physical_device_features
  };
  VkDevice device;
  VK_CHECK(vkCreateDevice(physDevice, &device_create_info, nullptr, &device));
  auto pfnSetFeedbackLoopEnable = (PFN_vkCmdSetAttachmentFeedbackLoopEnableEXT)vkGetDeviceProcAddr(device, "vkCmdSetAttachmentFeedbackLoopEnableEXT");
  if (cfg.dynamicState)
    assert(pfnSetFeedbackLoopEnable);

  VkQueue queue;
  vkGetDeviceQueue(device, queueFamilyIndex, 0, &queue);

  VkFence fence;
  VkFenceCreateInfo fence_create_info = {
    .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
    .pNext = nullptr,
    .flags = 0
  };
  VK_CHECK(vkCreateFence(device, &fence_create_info, nullptr, &fence));


  VkSemaphore semaphore = {};
  VkSemaphoreCreateInfo semaphore_create_info = {
    .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
    .pNext = nullptr,
    .flags = 0
  };
  VK_CHECK(vkCreateSemaphore(device, &semaphore_create_info, nullptr, &semaphore));


  VkSurfaceCapabilitiesKHR capabilities;
  vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physDevice, surface, &capabilities);

  uint32_t n_surface_format = 0;
  vkGetPhysicalDeviceSurfaceFormatsKHR(physDevice, surface, &n_surface_format, nullptr);
  std::vector<VkSurfaceFormatKHR> surface_formats(n_surface_format);
  vkGetPhysicalDeviceSurfaceFormatsKHR(physDevice, surface, &n_surface_format, surface_formats.data());


  VkSwapchainKHR swapchain;
  VkSwapchainCreateInfoKHR swapchainCreateInfo = {
    .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
    .pNext = NULL,
    .flags = 0,
    .surface = surface,
    .minImageCount = std::max(2u, capabilities.minImageCount),
    .imageFormat = VK_FORMAT_B8G8R8A8_SRGB,
    .imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,
    .imageExtent = {.width = windowWidth, .height = windowHeight},
    .imageArrayLayers = 1,
    .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
    .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
    .queueFamilyIndexCount = 0,
    .pQueueFamilyIndices = 0,
    .preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR,
    .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
    .presentMode = VK_PRESENT_MODE_FIFO_KHR,
    .clipped = VK_FALSE,
    .oldSwapchain = VK_NULL_HANDLE
  };
  VK_CHECK(vkCreateSwapchainKHR(device, &swapchainCreateInfo, nullptr, &swapchain));

  uint32_t n_swapchain_images = 0;
  vkGetSwapchainImagesKHR(device, swapchain, &n_swapchain_images, nullptr);
  std::vector<VkImage> swapchain_images(n_swapchain_images);
  vkGetSwapchainImagesKHR(device, swapchain, &n_swapchain_images, swapchain_images.data());


  VkCommandPool command_pool;
  VkCommandPoolCreateInfo commandPoolCreateInfo = {
    .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
    .pNext = nullptr,
    .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
    .queueFamilyIndex = queueFamilyIndex
  };
  VK_CHECK(vkCreateCommandPool(device, &commandPoolCreateInfo, nullptr, &command_pool));

  constexpr size_t nCommandBuf = 10;
  VkCommandBufferAllocateInfo command_buffer_allocate_info = {
    .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
    .pNext = nullptr,
    .commandPool = command_pool,
    .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
    .commandBufferCount = nCommandBuf
  };
  VkCommandBuffer cmdBuf;
  VK_CHECK(vkAllocateCommandBuffers(device, &command_buffer_allocate_info, &cmdBuf));


  VkImage backingImage = VK_NULL_HANDLE;
  VkImageCreateInfo image_create_info = {
    .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
    .pNext = nullptr,
    .flags = 0,
    .imageType = VK_IMAGE_TYPE_2D,
    .format = kBackingFormat,
    .extent = {windowWidth, windowHeight, 1},
    .mipLevels = 1,
    .arrayLayers = 1,
    .samples = VK_SAMPLE_COUNT_1_BIT,
    .tiling = VK_IMAGE_TILING_OPTIMAL,
    .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
    VK_IMAGE_USAGE_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
    .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    .queueFamilyIndexCount = 0,
    .pQueueFamilyIndices = nullptr,
    .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED
  };
  vkCreateImage(device, &image_create_info, nullptr, &backingImage);


  VkMemoryRequirements memory_requirements_info;
  vkGetImageMemoryRequirements(device, backingImage, &memory_requirements_info);


  VkDeviceMemory imageMemory;
  VkMemoryAllocateInfo memoryAllocateInfo = {
    .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
    .pNext = nullptr,
    .allocationSize = memory_requirements_info.size,
    .memoryTypeIndex = findMemoryType(physDevice, memory_requirements_info.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
  };
  VK_CHECK(vkAllocateMemory(device, &memoryAllocateInfo, nullptr, &imageMemory));

  vkBindImageMemory(device, backingImage, imageMemory, 0);

  VkImageView backingImageView = VK_NULL_HANDLE;
  VkImageViewCreateInfo image_view_create_info = {
    .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
    .pNext = nullptr,
    .flags = 0,
    .image = backingImage,
    .viewType = VK_IMAGE_VIEW_TYPE_2D,
    .format = kBackingFormat,
    .components = VK_COMPONENT_SWIZZLE_IDENTITY,
    .subresourceRange = VkImageSubresourceRange{
      .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
      .baseMipLevel = 0,
      .levelCount = 1,
      .baseArrayLayer = 0,
      .layerCount = 1
    }
  };
  vkCreateImageView(device, &image_view_create_info, nullptr, &backingImageView);

  // the reference image (additive blending, no feedback loop) used to detect lost writes
  VkImage truthImage = VK_NULL_HANDLE;
  VkImageCreateInfo truth_image_create_info = image_create_info;
  truth_image_create_info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
  VK_CHECK(vkCreateImage(device, &truth_image_create_info, nullptr, &truthImage));
  VkMemoryRequirements truth_reqs;
  vkGetImageMemoryRequirements(device, truthImage, &truth_reqs);
  VkMemoryAllocateInfo truth_alloc = memoryAllocateInfo;
  truth_alloc.allocationSize = truth_reqs.size;
  truth_alloc.memoryTypeIndex = findMemoryType(physDevice, truth_reqs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  VkDeviceMemory truthMemory;
  VK_CHECK(vkAllocateMemory(device, &truth_alloc, nullptr, &truthMemory));
  vkBindImageMemory(device, truthImage, truthMemory, 0);
  VkImageViewCreateInfo truth_view_create_info = image_view_create_info;
  truth_view_create_info.image = truthImage;
  VkImageView truthImageView;
  VK_CHECK(vkCreateImageView(device, &truth_view_create_info, nullptr, &truthImageView));

  const uint32_t nColor = cfg.mrt ? 4 : 1;
  const uint32_t nSlots = cfg.mrt == 2 ? 8 : nColor;
  const int slotAtt[8] = {0, 1, -1, 2, -1, 3, -1, -1};
  const bool hasDepth = cfg.depth > 0;
  const VkFormat kExtraColorFormat = VK_FORMAT_R8G8B8A8_UNORM;
  const VkFormat kDepthFormat = VK_FORMAT_D32_SFLOAT;
  const VkImageLayout depthLayout = cfg.depth == 2 ? VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
  auto makeAttachmentImage = [&](VkFormat fmt, VkImageUsageFlags usage, VkImageAspectFlags aspect, VkImageView& view)
  {
    VkImageCreateInfo ci = image_create_info;
    ci.format = fmt;
    ci.usage = usage;
    VkImage img;
    VK_CHECK(vkCreateImage(device, &ci, nullptr, &img));
    VkMemoryRequirements mr;
    vkGetImageMemoryRequirements(device, img, &mr);
    VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
      .memoryTypeIndex = findMemoryType(physDevice, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
    VkDeviceMemory mem;
    VK_CHECK(vkAllocateMemory(device, &mai, nullptr, &mem));
    vkBindImageMemory(device, img, mem, 0);
    VkImageViewCreateInfo vi = image_view_create_info;
    vi.image = img;
    vi.format = fmt;
    vi.subresourceRange.aspectMask = aspect;
    VK_CHECK(vkCreateImageView(device, &vi, nullptr, &view));
    return img;
  };
  VkImageView fbViews[5] = {backingImageView, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE};
  VkImage extraImg[4] = {};
  VkImage depthImg = VK_NULL_HANDLE;
  for (uint32_t i = 1; i < nColor; i++)
    extraImg[i] = makeAttachmentImage(kExtraColorFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT, fbViews[i]);
  if (hasDepth)
    depthImg = makeAttachmentImage(kDepthFormat, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT, VK_IMAGE_ASPECT_DEPTH_BIT, fbViews[nColor]);

  // sampled view with a non-identity swizzle: R, G, 0, 1
  VkImageView sampledView = backingImageView;
  if (cfg.swz)
  {
    VkImageViewCreateInfo sv = image_view_create_info;
    sv.components = {VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ONE};
    VK_CHECK(vkCreateImageView(device, &sv, nullptr, &sampledView));
  }

  // index buffer for INDEXED=1
  VkBuffer indexBuf;
  {
    VkBufferCreateInfo bci = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 16, .usage = VK_BUFFER_USAGE_INDEX_BUFFER_BIT, .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    VK_CHECK(vkCreateBuffer(device, &bci, nullptr, &indexBuf));
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(device, indexBuf, &mr);
    VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
      .memoryTypeIndex = findMemoryType(physDevice, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
    VkDeviceMemory mem;
    VK_CHECK(vkAllocateMemory(device, &mai, nullptr, &mem));
    vkBindBufferMemory(device, indexBuf, mem, 0);
    uint32_t* p;
    VK_CHECK(vkMapMemory(device, mem, 0, VK_WHOLE_SIZE, 0, (void**)&p));
    for (uint32_t i = 0; i < 4; i++)
      p[i] = i;
    vkUnmapMemory(device, mem);
  }

  // host readback buffers
  const VkDeviceSize readbackSize = (VkDeviceSize)windowWidth * windowHeight * 8;
  VkBuffer readbackBuf[2];
  VkDeviceMemory readbackMem[2];
  uint8_t* readbackPtr[2];
  for (int i = 0; i < 2; i++)
  {
    VkBufferCreateInfo bci = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = readbackSize, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT, .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    VK_CHECK(vkCreateBuffer(device, &bci, nullptr, &readbackBuf[i]));
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(device, readbackBuf[i], &mr);
    VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
      .memoryTypeIndex = findMemoryType(physDevice, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
    VK_CHECK(vkAllocateMemory(device, &mai, nullptr, &readbackMem[i]));
    vkBindBufferMemory(device, readbackBuf[i], readbackMem[i], 0);
    VK_CHECK(vkMapMemory(device, readbackMem[i], 0, VK_WHOLE_SIZE, 0, (void**)&readbackPtr[i]));
  }

  // readback of the extra colour attachments (each draw writes its layer index there)
  uint8_t* extraPtr[4] = {};
  VkBuffer extraBuf[4] = {};
  for (uint32_t i = 1; i < nColor; i++)
  {
    VkBufferCreateInfo bci = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = (VkDeviceSize)windowWidth * windowHeight * 4, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT, .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    VK_CHECK(vkCreateBuffer(device, &bci, nullptr, &extraBuf[i]));
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(device, extraBuf[i], &mr);
    VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
      .memoryTypeIndex = findMemoryType(physDevice, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
    VkDeviceMemory mem;
    VK_CHECK(vkAllocateMemory(device, &mai, nullptr, &mem));
    vkBindBufferMemory(device, extraBuf[i], mem, 0);
    VK_CHECK(vkMapMemory(device, mem, 0, VK_WHOLE_SIZE, 0, (void**)&extraPtr[i]));
  }

  VkRenderPass feedbackloopLayoutPass = VK_NULL_HANDLE;
  VkAttachmentDescription attachmentDescription = {
    .flags = 0,
    .format = kBackingFormat,
    .samples = VK_SAMPLE_COUNT_1_BIT,
    .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
    .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
    .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
    .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
    .initialLayout = VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT,
    .finalLayout = VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT
  };

  VkAttachmentReference backbuffer = {
    .attachment = 0,
    .layout = VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT
  };
  VkSubpassDescription feedback_subpass{
    .flags = 0,
    .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
    .inputAttachmentCount = 0,
    .pInputAttachments = nullptr,
    .colorAttachmentCount = 1,
    .pColorAttachments = &backbuffer,
    .pResolveAttachments = 0,
    .pDepthStencilAttachment = 0,
    .preserveAttachmentCount = 0,
    .pPreserveAttachments = 0
  };
  VkAttachmentDescription fbAtts[5];
  VkAttachmentReference fbRefs[8];
  VkAttachmentReference depthRef = {.attachment = nColor, .layout = depthLayout};
  for (uint32_t i = 0; i < nColor; i++)
  {
    fbAtts[i] = attachmentDescription;
    fbRefs[i] = backbuffer;
    fbRefs[i].attachment = i;
    if (i > 0)
    {
      fbAtts[i].format = kExtraColorFormat;
      fbAtts[i].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
      fbAtts[i].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    }
  }
  if (hasDepth)
  {
    fbAtts[nColor] = attachmentDescription;
    fbAtts[nColor].format = kDepthFormat;
    fbAtts[nColor].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    fbAtts[nColor].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    fbAtts[nColor].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    fbAtts[nColor].finalLayout = depthLayout;
  }
  if (cfg.mrt == 2)
    for (uint32_t i = 0; i < 8; i++)
      fbRefs[i] = slotAtt[i] < 0 ? VkAttachmentReference{VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_UNDEFINED} : VkAttachmentReference{(uint32_t)slotAtt[i], backbuffer.layout};
  feedback_subpass.colorAttachmentCount = nSlots;
  feedback_subpass.pColorAttachments = fbRefs;
  feedback_subpass.pDepthStencilAttachment = hasDepth ? &depthRef : nullptr;
  VkSubpassDependency subpassDependency{
    .srcSubpass = 0,
    .dstSubpass = 0,
    .srcStageMask = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
    .dstStageMask = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
    .srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
    .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_SHADER_READ_BIT,
    .dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT | VK_DEPENDENCY_FEEDBACK_LOOP_BIT_EXT
  };
  if (hasDepth)
  {
    subpassDependency.srcAccessMask |= VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    subpassDependency.dstAccessMask |= VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
  }
  VkRenderPassCreateInfo feedbackloopCreateInfo = {
    .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
    .pNext = nullptr,
    .flags = 0,
    .attachmentCount = nColor + (hasDepth ? 1u : 0u),
    .pAttachments = fbAtts,
    .subpassCount = 1,
    .pSubpasses = &feedback_subpass,
    .dependencyCount = 1,
    .pDependencies = &subpassDependency
  };
  vkCreateRenderPass(device, &feedbackloopCreateInfo, nullptr, &feedbackloopLayoutPass);
  assert(feedbackloopLayoutPass);

  VkFramebuffer framebuffer;

  VkFramebufferCreateInfo framebufferCreateInfo = {
    .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
    .pNext = nullptr,
    .flags = 0,
    .renderPass = feedbackloopLayoutPass,
    .attachmentCount = nColor + (hasDepth ? 1u : 0u),
    .pAttachments = fbViews,
    .width = windowWidth,
    .height = windowHeight,
    .layers = 1
  };
  VK_CHECK(vkCreateFramebuffer(device, &framebufferCreateInfo, nullptr, &framebuffer));



  VkShaderModule feedbackVert = createShaderModuleFromFile(device, "feedback.vert");
  VkShaderModule feedbackFrag = createShaderModuleFromFile(device, "feedback.frag", [&] {
    std::vector<std::string> d;
    if (cfg.pointSampler) d.push_back("USE_TEXTURE");
    if (cfg.mrt == 1) d.push_back("MRT");
    if (cfg.mrt == 2) d.push_back("MRT_CEMU");
    if (cfg.discardPx) d.push_back("DISCARD_PX");
    return d; }());
  VkShaderModule truthFrag = createShaderModuleFromFile(device, "truth.frag", cfg.discardPx ? std::vector<std::string>{"DISCARD_PX"} : std::vector<std::string>{});

  VkPipelineShaderStageCreateInfo shader_stage_create_info[2]{
    {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
      .pNext = nullptr,
      .flags = 0,
      .stage = VK_SHADER_STAGE_VERTEX_BIT,
      .module = feedbackVert,
      .pName = "main",
      .pSpecializationInfo = nullptr
    },
    {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
      .pNext = nullptr,
      .flags = 0,
      .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
      .module = feedbackFrag,
      .pName = "main",
      .pSpecializationInfo = nullptr
    }
  };

  VkPipelineVertexInputStateCreateInfo vertex_input_state_create_info = {
    .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
    .pNext = nullptr,
    .flags = 0,
    .vertexBindingDescriptionCount = 0,
    .pVertexBindingDescriptions = nullptr,
    .vertexAttributeDescriptionCount = 0,
    .pVertexAttributeDescriptions = nullptr
  };

  VkPipelineInputAssemblyStateCreateInfo assembly_state_create_info =
  {
    .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
    .pNext = nullptr,
    .flags = 0,
    .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,
    .primitiveRestartEnable = VK_FALSE
  };

  VkDescriptorSetLayoutBinding fb_sampler_binding = {
    .binding = 0,
    .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
    .descriptorCount = 1,
    .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT
  };
  VkDescriptorSetLayoutCreateInfo fb_set_layout_create = {
    .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
    .bindingCount = 1,
    .pBindings = &fb_sampler_binding
  };
  VkDescriptorSetLayout fb_set_layout;
  VK_CHECK(vkCreateDescriptorSetLayout(device, &fb_set_layout_create, nullptr, &fb_set_layout));

  VkPipelineLayout pipeline_layout;
  VkPushConstantRange push_constant_range =
  {
    .stageFlags = VK_SHADER_STAGE_VERTEX_BIT,
    .offset = 0,
    .size = 32
  };
  VkPipelineLayoutCreateInfo pipeline_layout_create_info = {
    .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
    .pNext = nullptr,
    .flags = 0,
    .setLayoutCount = 1,
    .pSetLayouts = &fb_set_layout,
    .pushConstantRangeCount = 1,
    .pPushConstantRanges = &push_constant_range
  };
  VK_CHECK(vkCreatePipelineLayout(device, &pipeline_layout_create_info, nullptr, &pipeline_layout));

  VkViewport viewport =
  {
    .x = 0,
    .y = 0,
    .width = windowWidth,
    .height = windowHeight,
    .minDepth = 0,
    .maxDepth = 0
  };
  VkRect2D scissor = {
    .offset = 0,
    .extent = {.width = windowWidth, .height = windowHeight}
  };
  VkPipelineViewportStateCreateInfo viewport_state_create_info = {
    .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
    .pNext = nullptr,
    .flags = 0,
    .viewportCount = 1,
    .pViewports = &viewport,
    .scissorCount = 1,
    .pScissors = &scissor
  };

  VkPipelineRasterizationStateCreateInfo rasterization_state_create_info =
  {
    .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
    .pNext = nullptr,
    .flags = 0,
    .depthClampEnable = VK_FALSE,
    .rasterizerDiscardEnable = VK_FALSE,
    .polygonMode = VK_POLYGON_MODE_FILL,
    .cullMode = VK_CULL_MODE_NONE,
    .frontFace = VK_FRONT_FACE_CLOCKWISE,
    .depthBiasEnable = VK_FALSE,
    .depthBiasConstantFactor = 0,
    .depthBiasClamp = 0,
    .depthBiasSlopeFactor = 0,
    .lineWidth = 1.0f
  };

  VkPipelineMultisampleStateCreateInfo multisample_state_create_info = {
    .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
    .pNext = nullptr,
    .flags = 0,
    .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
    .sampleShadingEnable = VK_FALSE,
    .minSampleShading = 0,
    .pSampleMask = nullptr,
    .alphaToCoverageEnable = VK_FALSE,
    .alphaToOneEnable = VK_FALSE
  };


  VkPipelineColorBlendAttachmentState color_blend_attachment_state =
  {
    .blendEnable = VK_FALSE,
    .srcColorBlendFactor = VK_BLEND_FACTOR_ONE,
    .dstColorBlendFactor = VK_BLEND_FACTOR_ZERO,
    .colorBlendOp = VK_BLEND_OP_ADD,
    .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
    .dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO,
    .alphaBlendOp = VK_BLEND_OP_ADD,
    .colorWriteMask = VK_COLOR_COMPONENT_R_BIT |
    VK_COLOR_COMPONENT_G_BIT |
    VK_COLOR_COMPONENT_B_BIT |
    VK_COLOR_COMPONENT_A_BIT
  };
  VkPipelineColorBlendStateCreateInfo color_blend_state_create_info = {
    .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
    .pNext = nullptr,
    .flags = 0,
    .logicOpEnable = VK_FALSE,
    .logicOp = VK_LOGIC_OP_COPY,
    .attachmentCount = 1,
    .pAttachments = &color_blend_attachment_state,
    .blendConstants = 0
  };

  VkGraphicsPipelineCreateInfo graphics_pipeline_create_info =
  {
    .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
    .pNext = nullptr,
    .flags = VK_PIPELINE_CREATE_COLOR_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT,
    .stageCount = 2,
    .pStages = shader_stage_create_info,
    .pVertexInputState = &vertex_input_state_create_info,
    .pInputAssemblyState = &assembly_state_create_info,
    .pTessellationState = nullptr,
    .pViewportState = &viewport_state_create_info,
    .pRasterizationState = &rasterization_state_create_info,
    .pMultisampleState = &multisample_state_create_info,
    .pDepthStencilState = nullptr,
    .pColorBlendState = &color_blend_state_create_info,
    .pDynamicState = nullptr,
    .layout = pipeline_layout,
    .renderPass = feedbackloopLayoutPass,
    .subpass = 0,
    .basePipelineHandle = VK_NULL_HANDLE,
    .basePipelineIndex = 0
  };
  VkDynamicState feedbackLoopDynState = VK_DYNAMIC_STATE_ATTACHMENT_FEEDBACK_LOOP_ENABLE_EXT;
  VkPipelineDynamicStateCreateInfo dynamic_state_create_info = {
    .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
    .dynamicStateCount = 1,
    .pDynamicStates = &feedbackLoopDynState
  };
  VkFormat rtFormats[8] = {kBackingFormat, kExtraColorFormat, kExtraColorFormat, kExtraColorFormat};
  if (cfg.mrt == 2)
    for (uint32_t i = 0; i < 8; i++)
      rtFormats[i] = slotAtt[i] < 0 ? VK_FORMAT_UNDEFINED : (slotAtt[i] == 0 ? kBackingFormat : kExtraColorFormat);
  VkPipelineRenderingCreateInfo rendering_create_info = {
    .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
    .colorAttachmentCount = nSlots,
    .pColorAttachmentFormats = rtFormats,
    .depthAttachmentFormat = hasDepth ? kDepthFormat : VK_FORMAT_UNDEFINED
  };
  VkPipelineColorBlendAttachmentState mrtBlend[8];
  VkPipelineColorBlendStateCreateInfo mrtBlendState;
  VkPipelineDepthStencilStateCreateInfo dsState = {
    .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
    .depthTestEnable = VK_TRUE,
    .depthWriteEnable = VK_FALSE,
    .depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL
  };
  // pipelines used inside the feedback pass get all attachments; the reference/copy pipelines keep the single-target state
  auto useFeedbackPassAttachments = [&](bool on)
  {
    if (on && (cfg.mrt || hasDepth))
    {
      for (uint32_t i = 0; i < nSlots; i++)
      {
        mrtBlend[i] = color_blend_attachment_state;
        if (cfg.mrt == 2 && slotAtt[i] < 0)
          mrtBlend[i].colorWriteMask = 0;
      }
      if (cfg.mrt != 2 && cfg.maskSlot >= 0 && (uint32_t)cfg.maskSlot < nColor)
        mrtBlend[cfg.maskSlot].colorWriteMask = 0;
      mrtBlendState = color_blend_state_create_info;
      mrtBlendState.attachmentCount = nSlots;
      mrtBlendState.pAttachments = mrtBlend;
      graphics_pipeline_create_info.pColorBlendState = &mrtBlendState;
      graphics_pipeline_create_info.pDepthStencilState = hasDepth ? &dsState : nullptr;
    }
    else
    {
      graphics_pipeline_create_info.pColorBlendState = &color_blend_state_create_info;
      graphics_pipeline_create_info.pDepthStencilState = nullptr;
    }
  };
  if (cfg.dynamicState)
  {
    graphics_pipeline_create_info.flags = 0;
    graphics_pipeline_create_info.pDynamicState = &dynamic_state_create_info;
  }
  if (cfg.dynamicRendering)
  {
    graphics_pipeline_create_info.pNext = &rendering_create_info;
    graphics_pipeline_create_info.renderPass = VK_NULL_HANDLE;
  }
  VkPipeline feedback_pipeline;
  useFeedbackPassAttachments(true);
  VK_CHECK(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &graphics_pipeline_create_info, nullptr, &feedback_pipeline));
  useFeedbackPassAttachments(false);
  graphics_pipeline_create_info.pNext = nullptr;
  graphics_pipeline_create_info.pDynamicState = nullptr;

  VkAttachmentDescription copy_attachment_description =
    {
    .flags = 0,
    .format = VK_FORMAT_B8G8R8A8_SRGB,
    .samples = VK_SAMPLE_COUNT_1_BIT,
    .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
    .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
    .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
    .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
    .initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
    .finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR
  };

  VkAttachmentReference copy_attachment_ref =
    {
    .attachment = 0,
    .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
  };

  VkSubpassDescription copy_subpass =
    {
    .flags = 0,
    .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
    .inputAttachmentCount = 0,
    .pInputAttachments = nullptr,
    .colorAttachmentCount = 1,
    .pColorAttachments = &copy_attachment_ref,
    .pResolveAttachments = nullptr,
    .pDepthStencilAttachment = nullptr,
    .preserveAttachmentCount = 0,
    .pPreserveAttachments = nullptr
  };

  VkRenderPassCreateInfo copy_pass_create_info = {
    .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
    .pNext = nullptr,
    .flags = 0,
    .attachmentCount = 1,
    .pAttachments = &copy_attachment_description,
    .subpassCount = 1,
    .pSubpasses = &copy_subpass,
    .dependencyCount = 0,
    .pDependencies = nullptr
  };
  VkRenderPass copy_pass;
  vkCreateRenderPass(device, &copy_pass_create_info, nullptr, &copy_pass);

  VkShaderModule copy_vert = createShaderModuleFromFile(device, "copy.vert");
  VkShaderModule copy_frag = createShaderModuleFromFile(device, "copy.frag");

  shader_stage_create_info[0].module = copy_vert;
  shader_stage_create_info[1].module = copy_frag;


  VkDescriptorSetLayoutBinding cpy_sampler_binding =
    {
    .binding = 0,
    .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
    .descriptorCount = 1,
    .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
    .pImmutableSamplers = nullptr
  };
  VkDescriptorSetLayoutCreateInfo copy_set_layout_create =
    {
    .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
    .pNext = nullptr,
    .flags = 0,
    .bindingCount = 1,
    .pBindings = &cpy_sampler_binding
  };
  VkDescriptorSetLayout cpy_set_layout;
  vkCreateDescriptorSetLayout(device, &copy_set_layout_create, nullptr, &cpy_set_layout);

  VkPipelineLayoutCreateInfo copy_layout_create_info =
    {
    .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
    .pNext = nullptr,
    .flags = 0,
    .setLayoutCount = 1,
    .pSetLayouts = &cpy_set_layout,
    .pushConstantRangeCount = 0,
    .pPushConstantRanges = nullptr
  };
  VkPipelineLayout copy_layout;
  vkCreatePipelineLayout(device, &copy_layout_create_info, nullptr, &copy_layout);

  graphics_pipeline_create_info.renderPass = copy_pass;
  graphics_pipeline_create_info.layout = copy_layout;
  graphics_pipeline_create_info.flags = 0;
  rasterization_state_create_info.polygonMode = VK_POLYGON_MODE_FILL;

  VkPipeline copy_pipeline;
  vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &graphics_pipeline_create_info, nullptr, &copy_pipeline);

  // reference pipeline: additive blending, plain color attachment layout
  VkAttachmentDescription truth_attachment = {
    .format = kBackingFormat,
    .samples = VK_SAMPLE_COUNT_1_BIT,
    .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
    .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
    .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
    .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
    .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL
  };
  VkAttachmentReference truth_ref = {.attachment = 0, .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
  VkSubpassDescription truth_subpass = {.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = 1, .pColorAttachments = &truth_ref};
  VkRenderPassCreateInfo truth_pass_create_info = {
    .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
    .attachmentCount = 1, .pAttachments = &truth_attachment,
    .subpassCount = 1, .pSubpasses = &truth_subpass
  };
  VkRenderPass truth_pass;
  VK_CHECK(vkCreateRenderPass(device, &truth_pass_create_info, nullptr, &truth_pass));
  VkFramebufferCreateInfo truth_fb_info = {
    .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
    .renderPass = truth_pass, .attachmentCount = 1, .pAttachments = &truthImageView,
    .width = windowWidth, .height = windowHeight, .layers = 1
  };
  VkFramebuffer truth_framebuffer;
  VK_CHECK(vkCreateFramebuffer(device, &truth_fb_info, nullptr, &truth_framebuffer));

  shader_stage_create_info[0].module = feedbackVert;
  shader_stage_create_info[1].module = truthFrag;
  color_blend_attachment_state.blendEnable = VK_TRUE;
  color_blend_attachment_state.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
  color_blend_attachment_state.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
  color_blend_attachment_state.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
  color_blend_attachment_state.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
  graphics_pipeline_create_info.renderPass = truth_pass;
  graphics_pipeline_create_info.layout = pipeline_layout;
  VkPipeline truth_pipeline;
  VK_CHECK(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &graphics_pipeline_create_info, nullptr, &truth_pipeline));

  // same blending shader, but usable inside the feedback pass (does not read the attachment in the shader)
  graphics_pipeline_create_info.renderPass = cfg.dynamicRendering ? VK_NULL_HANDLE : feedbackloopLayoutPass;
  graphics_pipeline_create_info.pNext = cfg.dynamicRendering ? (const void*)&rendering_create_info : nullptr;
  graphics_pipeline_create_info.pDynamicState = cfg.dynamicState ? &dynamic_state_create_info : nullptr;
  VkPipeline blend_in_feedback_pipeline;
  useFeedbackPassAttachments(true);
  VK_CHECK(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &graphics_pipeline_create_info, nullptr, &blend_in_feedback_pipeline));
  useFeedbackPassAttachments(false);
  graphics_pipeline_create_info.pNext = nullptr;
  graphics_pipeline_create_info.pDynamicState = nullptr;

  VkSamplerCreateInfo copy_sampler_create_info =
    {
    .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
    .pNext = nullptr,
    .flags = 0,
    .magFilter = VK_FILTER_LINEAR,
    .minFilter = VK_FILTER_LINEAR,
    .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
    .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
    .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
    .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
    .mipLodBias = 0,
    .anisotropyEnable = VK_FALSE,
    .maxAnisotropy = 0,
    .compareEnable = VK_FALSE,
    .compareOp = VK_COMPARE_OP_NEVER,
    .minLod = 0,
    .maxLod = 0,
    .borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK,
    .unnormalizedCoordinates = VK_FALSE
  };
  VkSampler copy_sampler;
  vkCreateSampler(device, &copy_sampler_create_info, nullptr, &copy_sampler);
  VkSampler fb_sampler = copy_sampler;
  if (cfg.pointSampler)
  {
    VkSamplerCreateInfo pointInfo = copy_sampler_create_info;
    pointInfo.magFilter = VK_FILTER_NEAREST;
    pointInfo.minFilter = VK_FILTER_NEAREST;
    VK_CHECK(vkCreateSampler(device, &pointInfo, nullptr, &fb_sampler));
  }

  VkDescriptorPoolSize descriptor_pool_size = {
    .type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
    .descriptorCount = 3
  };
  VkDescriptorPoolCreateInfo descriptor_pool_create_info =
    {
    .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
    .pNext = nullptr,
    .flags = 0,
    .maxSets = 3,
    .poolSizeCount = 1,
    .pPoolSizes = &descriptor_pool_size
  };
  VkDescriptorPool descriptor_pool;
  vkCreateDescriptorPool(device, &descriptor_pool_create_info, nullptr, &descriptor_pool);

  VkDescriptorSetAllocateInfo descriptor_set_alloc_info =
    {
    .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
    .pNext = nullptr,
    .descriptorPool = descriptor_pool,
    .descriptorSetCount = 1,
    .pSetLayouts = &cpy_set_layout
  };
  VkDescriptorSet descriptor_set;
  vkAllocateDescriptorSets(device, &descriptor_set_alloc_info, &descriptor_set);

  VkDescriptorImageInfo descriptor_image_info =
  {
    .sampler = copy_sampler,
    .imageView = backingImageView,
    .imageLayout = VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT
  };

  VkWriteDescriptorSet descriptor_write =
    {
    .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
    .pNext = nullptr,
    .dstSet = descriptor_set,
    .dstBinding = 0,
    .dstArrayElement = 0,
    .descriptorCount = 1,
    .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
    .pImageInfo = &descriptor_image_info,
    .pBufferInfo = nullptr,
    .pTexelBufferView = nullptr
  };
  vkUpdateDescriptorSets(device, 1, &descriptor_write, 0, nullptr);

  // second set (same image + sampler) bound while rendering in the feedback loop
  VkDescriptorSetAllocateInfo fb_set_alloc_info = descriptor_set_alloc_info;
  fb_set_alloc_info.pSetLayouts = &fb_set_layout;
  VkDescriptorSet fb_descriptor_set;
  VK_CHECK(vkAllocateDescriptorSets(device, &fb_set_alloc_info, &fb_descriptor_set));
  descriptor_write.dstSet = fb_descriptor_set;
  descriptor_image_info.sampler = fb_sampler;
  descriptor_image_info.imageView = sampledView;
  vkUpdateDescriptorSets(device, 1, &descriptor_write, 0, nullptr);
  VkDescriptorSet fb_descriptor_set2;
  VK_CHECK(vkAllocateDescriptorSets(device, &fb_set_alloc_info, &fb_descriptor_set2));
  descriptor_write.dstSet = fb_descriptor_set2;
  vkUpdateDescriptorSets(device, 1, &descriptor_write, 0, nullptr);


  image_view_create_info.format = VK_FORMAT_B8G8R8A8_SRGB;
  std::vector<VkImageView> swapchain_imageviews(n_swapchain_images);
  for (size_t i = 0; i < n_swapchain_images; i++)
  {
    image_view_create_info.image = swapchain_images[i];
    VK_CHECK(vkCreateImageView(device, &image_view_create_info, nullptr, &swapchain_imageviews[i]));
  }


  std::vector<VkFramebuffer> swapchain_framebuffers(n_swapchain_images);
  for (size_t i = 0; i < n_swapchain_images; i++)
  {
    framebufferCreateInfo.pAttachments = &swapchain_imageviews[i];
    framebufferCreateInfo.renderPass = copy_pass;
    VK_CHECK(vkCreateFramebuffer(device,&framebufferCreateInfo, nullptr, &swapchain_framebuffers[i]));
  }


  bool running = true;
  SDL_Event event;
  while (running)
  {
    while (SDL_PollEvent(&event))
    {
      if (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
      {
        running = false;
      }
    }

    uint32_t swapchain_image_index = 0;
    vkAcquireNextImageKHR(device, swapchain, UINT64_MAX, semaphore, fence, &swapchain_image_index);
    vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX);
    vkResetFences(device, 1, &fence);

    VkCommandBufferBeginInfo command_buffer_begin_info =
    {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .pNext = nullptr,
      .flags = 0,
      .pInheritanceInfo = nullptr
    };
    vkBeginCommandBuffer(cmdBuf, &command_buffer_begin_info);

    VkImageMemoryBarrier image_memory_barrier =
    {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
      .pNext = nullptr,
      .srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
      .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
      .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
      .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .image = backingImage,
      .subresourceRange = {
        .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .baseMipLevel = 0, .levelCount = 1, .baseArrayLayer = 0,
        .layerCount = 1
      }
    };
    vkCmdPipelineBarrier(cmdBuf, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &image_memory_barrier);

    VkClearColorValue color = {};
    VkImageSubresourceRange subresource_range = {
      .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
      .baseMipLevel = 0,
      .levelCount = 1,
      .baseArrayLayer = 0,
      .layerCount = 1
    };
    vkCmdClearColorImage(cmdBuf, backingImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1, &subresource_range);

    image_memory_barrier =
    {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
      .pNext = nullptr,
      .srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
      .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
      .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      .newLayout = VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .image = backingImage,
      .subresourceRange = {
        .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .baseMipLevel = 0, .levelCount = 1, .baseArrayLayer = 0,
        .layerCount = 1
      }
    };
    vkCmdPipelineBarrier(cmdBuf, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &image_memory_barrier);

    VkRect2D fullArea = {.offset = {0, 0}, .extent = {windowWidth, windowHeight}};
    VkClearValue clearZero = {};

    // records layers x (10x10 non-overlapping quads); consecutive layers overlap, so every layer depends on the previous one
    auto recordLayers = [&](bool feedback)
    {
      const int gridSize = cfg.grid;
      const float cellSize = 2.0f / gridSize;
      int drawNo = 0;
      if (cfg.indexed)
        vkCmdBindIndexBuffer(cmdBuf, indexBuf, 0, VK_INDEX_TYPE_UINT32);
      for (int layer = 0; layer < cfg.layers; layer++)
      {
        if (feedback && cfg.mix)
        {
          const bool blendLayer = layer & 1;
          vkCmdBindPipeline(cmdBuf, VK_PIPELINE_BIND_POINT_GRAPHICS, blendLayer ? blend_in_feedback_pipeline : feedback_pipeline);
          if (cfg.dynamicState)
            pfnSetFeedbackLoopEnable(cmdBuf, blendLayer ? 0 : VK_IMAGE_ASPECT_COLOR_BIT);
        }
        for (int row = 0; row < gridSize; ++row)
        {
          for (int col = 0; col < gridSize; ++col)
          {
            struct { float ox, oy, sx, sy; int shx, shy; int layer, pad; } pc = {
              -1.0f + col * cellSize + cellSize * 0.5f + (layer % 4) * 0.023f,
              -1.0f + row * cellSize + cellSize * 0.5f + (layer / 4) * 0.017f,
              cfg.scalePct / 100.0f, cfg.scalePct / 100.0f, cfg.shiftX, cfg.shiftY, layer, 0
            };
            if (cfg.halves)
              pc = {(layer & 1) ? 0.5f : -0.5f, 0.0f, 1.0f, 2.0f, (layer & 1) ? -windowWidth / 2 : windowWidth / 2, 0, layer, 0};
            if (feedback && cfg.rebind)
            {
              VkDescriptorSet ds = (drawNo++ & 1) ? fb_descriptor_set2 : fb_descriptor_set;
              vkCmdBindDescriptorSets(cmdBuf, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout, 0, 1, &ds, 0, nullptr);
            }
            vkCmdPushConstants(cmdBuf, pipeline_layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(pc), &pc);
            if (cfg.indexed)
              vkCmdDrawIndexed(cmdBuf, 4, cfg.overlap, 0, 0, 0);
            else
              vkCmdDraw(cmdBuf, 4, cfg.overlap, 0, 0);
          }
        }
        if (!feedback || layer == cfg.layers - 1)
          continue;

        if (cfg.toggle)
          pfnSetFeedbackLoopEnable(cmdBuf, 0);
        // the barrier between layers; the same masks Cemu uses inside a feedback loop render pass
        VkAccessFlags srcAccess = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        VkPipelineStageFlags srcStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkAccessFlags dstAccess = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
        VkPipelineStageFlags dstStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        if (cfg.cemuBarrier)
        {
          srcStage |= VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
          srcAccess |= VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
          dstStage |= VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
          dstAccess |= VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        }
        const VkDependencyFlags depFlags = VK_DEPENDENCY_BY_REGION_BIT | (cfg.flBit ? VK_DEPENDENCY_FEEDBACK_LOOP_BIT_EXT : 0);
        if (cfg.barrierMode == 0)
        {
          VkMemoryBarrier mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = srcAccess, .dstAccessMask = dstAccess};
          vkCmdPipelineBarrier(cmdBuf, srcStage, dstStage, depFlags, 1, &mb, 0, nullptr, 0, nullptr);
        }
        else if (cfg.barrierMode == 1)
        {
          VkImageMemoryBarrier ib = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = srcAccess,
            .dstAccessMask = dstAccess,
            .oldLayout = VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT,
            .newLayout = VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = backingImage,
            .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}
          };
          vkCmdPipelineBarrier(cmdBuf, srcStage, dstStage, depFlags, 0, nullptr, 0, nullptr, 1, &ib);
        }
        if (cfg.toggle)
          pfnSetFeedbackLoopEnable(cmdBuf, VK_IMAGE_ASPECT_COLOR_BIT);
      }
    };

    // extra attachments start undefined every frame (needed for dynamic rendering, harmless otherwise)
    {
      VkImageMemoryBarrier pre[5];
      uint32_t n = 0;
      for (uint32_t i = 1; i < nColor; i++)
        pre[n++] = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
          .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = extraImg[i], .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
      if (hasDepth)
        pre[n++] = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
          .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = depthLayout,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = depthImg, .subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1}};
      if (n)
        vkCmdPipelineBarrier(cmdBuf, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, n, pre);
    }

    // ---- feedback loop pass
    VkRenderPassBeginInfo render_pass_begin_info =
    {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
      .pNext = nullptr,
      .renderPass = feedbackloopLayoutPass,
      .framebuffer = framebuffer,
      .renderArea = fullArea,
      .clearValueCount = 0,
      .pClearValues = nullptr
    };
    VkClearValue fbClears[5] = {};
    fbClears[nColor].depthStencil = {1.0f, 0};
    if (hasDepth || nColor > 1)
    {
      render_pass_begin_info.clearValueCount = nColor + (hasDepth ? 1 : 0);
      render_pass_begin_info.pClearValues = fbClears;
    }
    if (cfg.dynamicRendering)
    {
      VkRenderingAttachmentInfo colorAtt[8];
      for (uint32_t i = 0; i < nSlots; i++)
      {
        const int a = cfg.mrt == 2 ? slotAtt[i] : (int)i;
        colorAtt[i] = {
          .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
          .imageView = a < 0 ? VK_NULL_HANDLE : fbViews[a],
          .imageLayout = a < 0 ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT,
          .loadOp = a <= 0 ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR,
          .storeOp = VK_ATTACHMENT_STORE_OP_STORE
        };
      }
      VkRenderingAttachmentInfo depthAtt = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = fbViews[nColor],
        .imageLayout = depthLayout,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .clearValue = fbClears[nColor]
      };
      VkRenderingInfo ri = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .renderArea = fullArea,
        .layerCount = 1,
        .colorAttachmentCount = nSlots,
        .pColorAttachments = colorAtt,
        .pDepthAttachment = hasDepth ? &depthAtt : nullptr
      };
      vkCmdBeginRendering(cmdBuf, &ri);
    }
    else
      vkCmdBeginRenderPass(cmdBuf, &render_pass_begin_info, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cmdBuf, VK_PIPELINE_BIND_POINT_GRAPHICS, feedback_pipeline);
    vkCmdBindDescriptorSets(cmdBuf, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout, 0, 1, &fb_descriptor_set, 0, nullptr);
    if (cfg.dynamicState)
      pfnSetFeedbackLoopEnable(cmdBuf, VK_IMAGE_ASPECT_COLOR_BIT);
    recordLayers(true);
    if (cfg.dynamicRendering)
      vkCmdEndRendering(cmdBuf);
    else
      vkCmdEndRenderPass(cmdBuf);
    render_pass_begin_info.clearValueCount = 0;
    render_pass_begin_info.pClearValues = nullptr;

    // feedback image -> host
    VkImageMemoryBarrier toTransfer = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
      .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
      .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
      .oldLayout = VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT,
      .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .image = backingImage,
      .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}
    };
    vkCmdPipelineBarrier(cmdBuf, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &toTransfer);
    VkBufferImageCopy copyRegion = {
      .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
      .imageExtent = {windowWidth, windowHeight, 1}
    };
    vkCmdCopyImageToBuffer(cmdBuf, backingImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readbackBuf[0], 1, &copyRegion);
    for (uint32_t i = 1; i < nColor; i++)
    {
      VkImageMemoryBarrier eb = toTransfer;
      eb.image = extraImg[i];
      vkCmdPipelineBarrier(cmdBuf, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &eb);
      vkCmdCopyImageToBuffer(cmdBuf, extraImg[i], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, extraBuf[i], 1, &copyRegion);
    }
    VkImageMemoryBarrier backToSampled = toTransfer;
    backToSampled.srcAccessMask = 0;
    backToSampled.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    backToSampled.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    backToSampled.newLayout = VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT;
    vkCmdPipelineBarrier(cmdBuf, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &backToSampled);

    // ---- reference pass (additive blending)
    render_pass_begin_info.renderPass = truth_pass;
    render_pass_begin_info.framebuffer = truth_framebuffer;
    render_pass_begin_info.clearValueCount = 1;
    render_pass_begin_info.pClearValues = &clearZero;
    vkCmdBeginRenderPass(cmdBuf, &render_pass_begin_info, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cmdBuf, VK_PIPELINE_BIND_POINT_GRAPHICS, truth_pipeline);
    recordLayers(false);
    vkCmdEndRenderPass(cmdBuf);
    render_pass_begin_info.clearValueCount = 0;
    render_pass_begin_info.pClearValues = nullptr;

    VkMemoryBarrier truthDone = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT};
    vkCmdPipelineBarrier(cmdBuf, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &truthDone, 0, nullptr, 0, nullptr);
    vkCmdCopyImageToBuffer(cmdBuf, truthImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readbackBuf[1], 1, &copyRegion);
    VkMemoryBarrier hostRead = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(cmdBuf, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &hostRead, 0, nullptr, 0, nullptr);


    image_memory_barrier =
    {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
      .pNext = nullptr,
      .srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
      .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
      .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
      .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .image = swapchain_images[swapchain_image_index],
      .subresourceRange = {
        .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .baseMipLevel = 0, .levelCount = 1, .baseArrayLayer = 0,
        .layerCount = 1
      }
    };

    vkCmdPipelineBarrier(cmdBuf, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &image_memory_barrier);



    // TODO: copy to swapchain with pipeline and draw call
    render_pass_begin_info.renderPass = copy_pass;
    render_pass_begin_info.framebuffer = swapchain_framebuffers[swapchain_image_index];
    vkCmdBeginRenderPass(cmdBuf, &render_pass_begin_info, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cmdBuf, VK_PIPELINE_BIND_POINT_GRAPHICS, copy_pipeline);
    vkCmdBindDescriptorSets(cmdBuf, VK_PIPELINE_BIND_POINT_GRAPHICS, copy_layout,
      0, 1, &descriptor_set, 0, nullptr);

    vkCmdDraw(cmdBuf, 4, 1, 0, 0);

    vkCmdEndRenderPass(cmdBuf);


    vkEndCommandBuffer(cmdBuf);

    VkPipelineStageFlags waitStages = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
    VkSubmitInfo submitInfo = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .pNext = nullptr,
      .waitSemaphoreCount = 1,
      .pWaitSemaphores = &semaphore,
      .pWaitDstStageMask = &waitStages,
      .commandBufferCount = 1,
      .pCommandBuffers = &cmdBuf,
      .signalSemaphoreCount = 0,
      .pSignalSemaphores = nullptr
    };
    vkQueueSubmit(queue, 1, &submitInfo, fence);

    vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX);

    vkResetFences(device, 1, &fence);
    vkResetCommandBuffer(cmdBuf, 0);

    {
      static int frameNo = 0;
      const uint16_t* a = (const uint16_t*)readbackPtr[0];
      const uint16_t* b = (const uint16_t*)readbackPtr[1];
      static std::vector<float> sim;
      const bool useSim = (cfg.shiftX || cfg.shiftY || cfg.halves) && cfg.grid == 1 && !cfg.mix;
      if (useSim && sim.empty())
      {
        sim.assign((size_t)windowWidth * windowHeight, 0.0f);
        std::vector<float> old;
        for (int layer = 0; layer < cfg.layers; layer++)
        {
          float cx = 0.0f + (layer % 4) * 0.023f, cy = 0.0f + (layer / 4) * 0.017f, hx = cfg.scalePct / 100.0f * 0.5f, hy = hx;
          int shx = cfg.shiftX, shy = cfg.shiftY;
          if (cfg.halves)
          {
            cx = (layer & 1) ? 0.5f : -0.5f; cy = 0.0f; hx = 0.5f; hy = 1.0f;
            shx = (layer & 1) ? -windowWidth / 2 : windowWidth / 2; shy = 0;
          }
          old = sim;
          for (int y = 0; y < windowHeight; y++)
            for (int x = 0; x < windowWidth; x++)
            {
              float px = x + 0.5f, py = y + 0.5f;
              if (px < (cx - hx + 1) * 0.5f * windowWidth || px >= (cx + hx + 1) * 0.5f * windowWidth) continue;
              if (py < (cy - hy + 1) * 0.5f * windowHeight || py >= (cy + hy + 1) * 0.5f * windowHeight) continue;
              int sx = std::clamp(x + shx, 0, windowWidth - 1), sy = std::clamp(y + shy, 0, windowHeight - 1);
              sim[(size_t)y * windowWidth + x] = old[(size_t)sy * windowWidth + sx] + 1.0f;
            }
        }
      }
      // extra attachments: each pixel must hold the index of the last layer that covered it
      static std::vector<int> lastLayer;
      if (nColor > 1 && lastLayer.empty())
      {
        lastLayer.assign((size_t)windowWidth * windowHeight, -1);
        const float cell = 2.0f / cfg.grid;
        for (int layer = 0; layer < cfg.layers; layer++)
          for (int row = 0; row < cfg.grid; row++)
            for (int col = 0; col < cfg.grid; col++)
            {
              float cx = -1.0f + col * cell + cell * 0.5f + (layer % 4) * 0.023f, cy = -1.0f + row * cell + cell * 0.5f + (layer / 4) * 0.017f;
              float hx = cfg.scalePct / 100.0f * 0.5f, hy = hx;
              if (cfg.halves)
              {
                cx = (layer & 1) ? 0.5f : -0.5f; cy = 0.0f; hx = 0.5f; hy = 1.0f;
              }
              int x0 = std::max(0, (int)std::floor((cx - hx + 1) * 0.5f * windowWidth - 0.5f)), x1 = std::min(windowWidth - 1, (int)std::ceil((cx + hx + 1) * 0.5f * windowWidth));
              int y0 = std::max(0, (int)std::floor((cy - hy + 1) * 0.5f * windowHeight - 0.5f)), y1 = std::min(windowHeight - 1, (int)std::ceil((cy + hy + 1) * 0.5f * windowHeight));
              for (int y = y0; y <= y1; y++)
                for (int x = x0; x <= x1; x++)
                {
                  float px = x + 0.5f, py = y + 0.5f;
                  if (px >= (cx - hx + 1) * 0.5f * windowWidth && px < (cx + hx + 1) * 0.5f * windowWidth && py >= (cy - hy + 1) * 0.5f * windowHeight && py < (cy + hy + 1) * 0.5f * windowHeight)
                  {
                    if (cfg.discardPx && (x * 7 + y * 13 + layer * 5) % 11 == 0)
                      continue;
                    lastLayer[(size_t)y * windowWidth + x] = layer;
                  }
                }
            }
      }
      for (uint32_t att = 1; att < nColor; att++)
      {
        if (cfg.mrt == 1 && (int)att == cfg.maskSlot)
          continue; // write mask 0, never written
        size_t bad = 0;
        int bx = -1, by = -1, got = 0, want = 0;
        for (int y = 0; y < windowHeight; y++)
          for (int x = 0; x < windowWidth; x++)
          {
            int ll = lastLayer[(size_t)y * windowWidth + x];
            int expect = ll < 0 ? 0 : ll % 250 + 1;
            int actual = extraPtr[att][((size_t)y * windowWidth + x) * 4];
            if (actual != expect)
            {
              if (!bad++) { bx = x; by = y; got = actual; want = expect; }
            }
          }
        if (bad)
          printf("frame %d: ATTACHMENT %u MISMATCH wrong=%zu, first at (%d,%d): got layer-code %d expected %d\n", frameNo, att, bad, bx, by, got, want);
      }
      size_t lost = 0, extra = 0;
      int firstX = -1, firstY = -1;
      float firstA = 0, firstB = 0;
      for (int y = 0; y < windowHeight; y++)
      {
        for (int x = 0; x < windowWidth; x++)
        {
          float va = halfToFloat(a[(y * windowWidth + x) * 4]);
          float vb = useSim ? sim[(size_t)y * windowWidth + x] : halfToFloat(b[(y * windowWidth + x) * 4]);
          if (va == vb)
            continue;
          (va < vb ? lost : extra)++;
          if (firstX < 0)
          {
            firstX = x; firstY = y; firstA = va; firstB = vb;
          }
        }
      }
      if (lost || extra)
        printf("frame %d: MISMATCH lost=%zu (feedback<reference) extra=%zu, first at (%d,%d): feedback=%g reference=%g\n", frameNo, lost, extra, firstX, firstY, firstA, firstB);
      else if (frameNo % 120 == 0)
        printf("frame %d: ok\n", frameNo);
      if (cfg.frames && ++frameNo >= cfg.frames)
        running = false;
      else if (!cfg.frames)
        frameNo++;
    }


    VkPresentInfoKHR present_info = {
      .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
      .pNext = nullptr,
      .waitSemaphoreCount = 0,
      .pWaitSemaphores = nullptr,
      .swapchainCount = 1,
      .pSwapchains = &swapchain,
      .pImageIndices = &swapchain_image_index,
      .pResults = nullptr
    };
    vkQueuePresentKHR(queue, &present_info);
  }

  vkDeviceWaitIdle(device);

  vkDestroyShaderModule(device, truthFrag, nullptr);
  vkDestroyShaderModule(device, copy_vert, nullptr);
  vkDestroyShaderModule(device, copy_frag, nullptr);
  vkDestroyShaderModule(device, feedbackFrag, nullptr);
  vkDestroyShaderModule(device, feedbackVert, nullptr);
  vkDestroyPipeline(device, feedback_pipeline, nullptr);
  vkDestroyPipeline(device, copy_pipeline, nullptr);
  vkDestroyPipelineLayout(device, pipeline_layout, nullptr);
  vkDestroyPipelineLayout(device, copy_layout, nullptr);
  vkDestroyDescriptorPool(device, descriptor_pool, nullptr);
  vkDestroyDescriptorSetLayout(device, cpy_set_layout, nullptr);
  vkDestroyRenderPass(device, feedbackloopLayoutPass, nullptr);
  vkDestroyRenderPass(device, copy_pass, nullptr);
  vkDestroyCommandPool(device, command_pool, nullptr);
  vkDestroySampler(device, copy_sampler, nullptr);
  vkDestroyImageView(device, backingImageView, nullptr);
  vkDestroyImage(device, backingImage, nullptr);
  vkFreeMemory(device, imageMemory, nullptr);
  vkDestroyFramebuffer(device, framebuffer, nullptr);
  vkDestroyFence(device, fence, nullptr);
  vkDestroySemaphore(device, semaphore, nullptr);

  for (auto& i : swapchain_imageviews)
    vkDestroyImageView(device, i, nullptr);
  for (auto& i : swapchain_framebuffers)
    vkDestroyFramebuffer(device, i, nullptr);


  vkDestroySwapchainKHR(device, swapchain, nullptr);
  SDL_Vulkan_DestroySurface(instance, surface, nullptr);
  vkDestroyDevice(device, nullptr);
  vkDestroyInstance(instance, nullptr);
  SDL_DestroyWindow(win);
  SDL_Quit();

  return 0;
}
