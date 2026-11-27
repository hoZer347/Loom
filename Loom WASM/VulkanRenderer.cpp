#ifndef __EMSCRIPTEN__

#include "Engine.h"
#include "GlslCompiler.h"
#include "Profiler.h"
#include "Renderer.h"

#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>

#include "imgui.h"
#include "imgui_impl_glfw.h"
#include "imgui_impl_vulkan.h"


#include "glm/gtc/type_ptr.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <vector>


namespace Loom
{
	namespace
	{
		#pragma region Settings

		constexpr uint32_t API_VERSION = VK_API_VERSION_1_3;
		constexpr uint32_t FRAMES_IN_FLIGHT = 2;

		constexpr size_t RGBA = 4;

		#pragma endregion

		#pragma region Pipeline Keys

		// Key layout: topology low byte, then colour format, depth, flip, colour write, vertex format.
		constexpr int FORMAT_SHIFT = 8;
		constexpr int DEPTH_SHIFT = 40;
		constexpr int FLIP_SHIFT = 41;
		constexpr int COLOR_WRITE_SHIFT = 42;
		constexpr int VERTEX_FORMAT_SHIFT = 43;

		// The state as above, the stride, then each UV slot's offset and word count, or 0.
		struct PipelineKey
		{
			uint64_t state = 0;
			uint32_t stride = 0;
			std::array<uint32_t, Renderer::UVLayerLocations> slots{ };

			bool operator==(const PipelineKey&) const = default;
		};

		constexpr int SLOT_WORDS_BITS = 3;

		static_assert(Renderer::WordsPerUVLocation < 1 << SLOT_WORDS_BITS);
		static_assert(std::has_unique_object_representations_v<PipelineKey>);

		struct PipelineKeyHash
		{
			size_t operator()(const PipelineKey& key) const
			{
				return std::hash<std::string_view>{ }(std::string_view((const char*)&key, sizeof(key)));
			};
		};

		#pragma endregion

		#pragma region Resources

		constexpr VkFormat COLOR_TARGET_FORMAT = VK_FORMAT_R8G8B8A8_UNORM;

		// Every device draws into and samples it, though none need blend or filter it.
		constexpr VkFormat DATA_TARGET_FORMAT = VK_FORMAT_R32G32B32A32_SFLOAT;
		constexpr VkFormat DEPTH_FORMAT = VK_FORMAT_D32_SFLOAT;

		// Host-visible chunks, reused once their frame finishes on the GPU.
		constexpr VkDeviceSize CHUNK_SIZE = 4 * 1024 * 1024;

		constexpr uint32_t IMGUI_DESCRIPTORS = 1024;

		// What a buffer-to-image copy's offset must be a multiple of for RGBA32F.
		constexpr VkDeviceSize TEXEL_ALIGNMENT = 16;

		constexpr float NO_TEXEL[RGBA] = { 0.0f, 0.0f, 0.0f, 0.0f };

		#pragma endregion

		#pragma region Vertex Passes

		constexpr uint32_t PASS_GROUP_SIZE = 64;

		// Past the uniform block, so no sampler is numbered onto it.
		constexpr uint32_t PASS_VERTICES_BINDING = Glsl::DEFAULT_BLOCK_BINDING + 1;

		// What a pass is handed as push constants; the wrapper's block below matches.
		struct PassConstants
		{
			uint32_t count;
			uint32_t strideWords;
			uint32_t positionWord;
			uint32_t layerWord;
			uint32_t layerWords;
		};

		// The kept vertices as words, and the stage's one entry. Thread 0 also writes the
		// repeat of the first vertex that closes a line loop.
		const char* const PASS_PRELUDE =
			"layout(local_size_x = 64) in;\n"
			"layout(std430, binding = 17) buffer loom_Vertices { uint loom_words[]; };\n"
			"layout(push_constant) uniform loom_Constants\n"
			"{\n"
			"	uint count;\n"
			"	uint strideWords;\n"
			"	uint positionWord;\n"
			"	uint layerWord;\n"
			"	uint layerWords;\n"
			"} loom_pass;\n"
			"#line 1\n";

		const char* const PASS_ENTRY =
			"\nvoid main()\n"
			"{\n"
			"	uint loom_index = gl_GlobalInvocationID.x;\n"
			"	if (loom_index >= loom_pass.count)\n"
			"		return;\n"
			"	uint loom_first = loom_index * loom_pass.strideWords;\n"
			"	uint loom_at = loom_first + loom_pass.positionWord;\n"
			"	vec3 loom_position = vec3(uintBitsToFloat(loom_words[loom_at]), uintBitsToFloat(loom_words[loom_at + 1u]), uintBitsToFloat(loom_words[loom_at + 2u]));\n"
			"	uvec4 loom_in = uvec4(0u);\n"
			"	for (uint i = 0u; i < loom_pass.layerWords; i++)\n"
			"		loom_in[i] = loom_words[loom_first + loom_pass.layerWord + i];\n"
			"	uvec4 loom_out = VertexPass(loom_position, loom_in);\n"
			"	for (uint i = 0u; i < loom_pass.layerWords; i++)\n"
			"		loom_words[loom_first + loom_pass.layerWord + i] = loom_out[i];\n"
			"	if (loom_index == 0u)\n"
			"		for (uint i = 0u; i < loom_pass.layerWords; i++)\n"
			"			loom_words[loom_pass.count * loom_pass.strideWords + loom_pass.layerWord + i] = loom_out[i];\n"
			"}\n";

		#pragma endregion

		#pragma region Vertex Layout

		constexpr uint32_t POSITION_LOCATION = 0;
		constexpr uint32_t UV_LOCATION = 1;
		constexpr uint32_t NORMAL_LOCATION = 2;
		constexpr uint32_t COLOR_LOCATION = 3;
		constexpr uint32_t POSITION_COMPONENTS = 3;
		constexpr uint32_t UV_COMPONENTS = 2;
		constexpr uint32_t NORMAL_COMPONENTS = 3;
		constexpr uint32_t COLOR_COMPONENTS = 4;
		constexpr uint32_t UV_OFFSET = POSITION_COMPONENTS * sizeof(float);
		constexpr uint32_t NORMAL_OFFSET = (POSITION_COMPONENTS + UV_COMPONENTS) * sizeof(float);
		constexpr uint32_t NORMAL_SIZE = NORMAL_COMPONENTS * sizeof(float);
		constexpr uint32_t COLOR_OFFSET = NORMAL_OFFSET + NORMAL_SIZE;
		constexpr uint32_t COLOR_SIZE = COLOR_COMPONENTS * sizeof(float);
		constexpr float NO_COLOR[COLOR_COMPONENTS] = { 1.0f, 1.0f, 1.0f, 1.0f };

		// Vertex, zero normal, instance, white colour and zero UV bindings.
		constexpr uint32_t VERTEX_BINDING = 0;
		constexpr uint32_t NO_NORMAL_BINDING = 1;
		constexpr uint32_t INSTANCE_BINDING = 2;
		constexpr uint32_t NO_COLOR_BINDING = 3;
		constexpr uint32_t NO_UV_BINDING = 4;
		constexpr uint32_t UV_SLOT_SIZE = Renderer::WordsPerUVLocation * sizeof(uint32_t);

		// A UV layer slot's format, by how many words of it the vertices hold.
		constexpr VkFormat UV_SLOT_FORMATS[Renderer::WordsPerUVLocation + 1] = {
			VK_FORMAT_UNDEFINED,
			VK_FORMAT_R32_UINT,
			VK_FORMAT_R32G32_UINT,
			VK_FORMAT_R32G32B32_UINT,
			VK_FORMAT_R32G32B32A32_UINT };
		constexpr uint32_t INSTANCE_SIZE = Renderer::FloatsPerInstance * sizeof(float);
		constexpr uint32_t INSTANCE_COLUMNS = 4;
		constexpr uint32_t INSTANCE_COLUMN_SIZE = INSTANCE_COLUMNS * sizeof(float);

		constexpr float FAR_DEPTH = 1.0f;
		constexpr uint8_t WHITE = 0xFF;

		bool HasNormals(VertexFormat format)
		{
			return format == VertexFormat::PositionUVNormal || format == VertexFormat::PositionUVNormalColor;
		};

		#pragma endregion

		#pragma region Lookups

		// The GL primitives Mesh serialises.
		enum GLPrimitive : uint32_t
		{
			GL_POINTS_ = 0x0000,
			GL_LINES_ = 0x0001,
			GL_LINE_LOOP_ = 0x0002,
			GL_LINE_STRIP_ = 0x0003,
			GL_TRIANGLES_ = 0x0004,
			GL_TRIANGLE_STRIP_ = 0x0005,
			GL_TRIANGLE_FAN_ = 0x0006,
		};

		// The GL usage hint for vertices set once and drawn many times.
		constexpr uint32_t GL_STATIC_DRAW_ = 0x88E4;

		// Looked up by the const char* a caller has, without building a string.
		struct NameHash
		{
			using is_transparent = void;

			size_t operator()(std::string_view name) const { return std::hash<std::string_view>{ }(name); };
		};

		template<typename Value>
		using ByName = std::unordered_map<std::string, Value, NameHash, std::equal_to<>>;

		VkPrimitiveTopology Topology(uint32_t primitive)
		{
			switch (primitive)
			{
			case GL_POINTS_:			return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
			case GL_LINES_:				return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
			// Vulkan has no loop: Draw closes it into a strip.
			case GL_LINE_LOOP_:
			case GL_LINE_STRIP_:		return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
			case GL_TRIANGLE_STRIP_:	return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
			case GL_TRIANGLE_FAN_:		return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
			default:					return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
			};
		};

		#pragma endregion

		#pragma region Diagnostics

		bool Succeeded(VkResult result, const char* what)
		{
			if (result == VK_SUCCESS)
				return true;

			std::cerr << "Vulkan: " << what << " failed (" << result << ')' << std::endl;
			return false;
		};

		VKAPI_ATTR VkBool32 VKAPI_CALL OnDebugMessage(
			VkDebugUtilsMessageSeverityFlagBitsEXT,
			VkDebugUtilsMessageTypeFlagsEXT,
			const VkDebugUtilsMessengerCallbackDataEXT* data,
			void*)
		{
			std::cerr << "Vulkan Debug: " << data->pMessage << std::endl;
			return VK_FALSE;
		};

		#pragma endregion

		#pragma region Device Support

#ifndef NDEBUG
		bool HasLayer(const char* name)
		{
			uint32_t count = 0;
			vkEnumerateInstanceLayerProperties(&count, nullptr);

			std::vector<VkLayerProperties> layers(count);
			vkEnumerateInstanceLayerProperties(&count, layers.data());

			return std::any_of(layers.begin(), layers.end(),
				[name](const VkLayerProperties& layer) { return strcmp(layer.layerName, name) == 0; });
		};
#endif

		bool HasExtension(VkPhysicalDevice device, const char* name)
		{
			uint32_t count = 0;
			vkEnumerateDeviceExtensionProperties(device, nullptr, &count, nullptr);

			std::vector<VkExtensionProperties> extensions(count);
			vkEnumerateDeviceExtensionProperties(device, nullptr, &count, extensions.data());

			return std::any_of(extensions.begin(), extensions.end(),
				[name](const VkExtensionProperties& extension) { return strcmp(extension.extensionName, name) == 0; });
		};

		const std::array<const char*, 4> DEVICE_EXTENSIONS =
		{
			VK_KHR_SWAPCHAIN_EXTENSION_NAME,
			VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME,
			// Core in 1.3, but ImGui's backend looks it up by its KHR name.
			VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME,
			// GL's -1 to 1 clip space depth, so shaders and projections carry over.
			VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME,
		};

		#pragma endregion
	};

	struct VulkanRenderer final : Renderer
	{
		#pragma region Lifetime

		VulkanRenderer()
		{
			glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
		};

		~VulkanRenderer() override
		{
			if (m_device)
			{
				vkDeviceWaitIdle(m_device);

				for (Frame& frame : m_frames)
					RunDeletions(frame);

				for (auto& [handle, program] : m_programs)
					DestroyProgram(program);

				for (auto& [handle, texture] : m_textures)
					DestroyTextureNow(texture);

				for (auto& [handle, kept] : m_kept)
					DestroyBuffer(kept.buffer, kept.memory);

				for (auto& [handle, storage] : m_buffers)
					DestroyBuffer(storage.buffer, storage.memory);

				for (Read& read : m_reads)
					DestroyBuffer(read.buffer, read.memory);

				for (Frame& frame : m_frames)
				{
					for (Chunk& chunk : frame.chunks)
						DestroyBuffer(chunk.buffer, chunk.memory);

					vkDestroyFence(m_device, frame.fence, nullptr);
					vkDestroySemaphore(m_device, frame.acquired, nullptr);
					vkDestroyCommandPool(m_device, frame.pool, nullptr);
				};

				DestroySwapchain();

				vkDestroyCommandPool(m_device, m_immediatePool, nullptr);
				vkDestroyDescriptorPool(m_device, m_imguiPool, nullptr);
				vkDestroySampler(m_device, m_nearestSampler, nullptr);
				vkDestroyDevice(m_device, nullptr);
			};

			if (m_surface)		vkDestroySurfaceKHR(m_instance, m_surface, nullptr);
			if (m_messenger)	DestroyMessenger();
			if (m_instance)		vkDestroyInstance(m_instance, nullptr);
		};

		#pragma endregion

		#pragma region Window

		Backend GetBackend() const override
		{
			return Backend::Vulkan;
		};

		bool Attach(GLFWwindow* window) override
		{
			m_window = window;

			// Asked first, so a machine without a Vulkan driver never needs the loader.
			if (!glfwVulkanSupported())
				return false;

			if (!CreateInstance()
				|| !Succeeded(glfwCreateWindowSurface(m_instance, window, nullptr, &m_surface), "creating the window surface")
				|| !PickDevice()
				|| !CreateDevice()
				|| !CreateFrames()
				|| !CreateSwapchain())
				return false;

			glfwSetFramebufferSizeCallback(
				window,
				[](GLFWwindow*, int, int)
				{
					if (VulkanRenderer* renderer = (VulkanRenderer*)Renderer::Get())
						renderer->m_swapchainDirty = true;
				});

			const uint8_t white[] = { WHITE, WHITE, WHITE, WHITE };
			m_fallbackColor = CreateTexture(1, 1, white);
			m_fallbackDepth = CreateDepthTarget(1);

			VkPhysicalDeviceProperties properties;
			vkGetPhysicalDeviceProperties(m_physicalDevice, &properties);
			m_uniformAlignment = properties.limits.minUniformBufferOffsetAlignment;
			m_maxTextureSize = (int)properties.limits.maxImageDimension2D;

			return m_fallbackColor && m_fallbackDepth;
		};

		#pragma endregion

		#pragma region ImGui

		void InitImGui(GLFWwindow* window) override
		{
			const VkDescriptorPoolSize size = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, IMGUI_DESCRIPTORS };

			VkDescriptorPoolCreateInfo pool{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
			pool.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
			pool.maxSets = IMGUI_DESCRIPTORS;
			pool.poolSizeCount = 1;
			pool.pPoolSizes = &size;
			Succeeded(vkCreateDescriptorPool(m_device, &pool, nullptr, &m_imguiPool), "creating ImGui's descriptor pool");

			ImGui_ImplGlfw_InitForVulkan(window, true);

			ImGui_ImplVulkan_InitInfo info{ };
			info.Instance = m_instance;
			info.PhysicalDevice = m_physicalDevice;
			info.Device = m_device;
			info.QueueFamily = m_queueFamily;
			info.Queue = m_queue;
			info.DescriptorPool = m_imguiPool;
			info.MinImageCount = m_minImageCount;
			info.ImageCount = (uint32_t)m_swapImages.size();
			info.PipelineInfoMain.MSAASamples = VK_SAMPLE_COUNT_1_BIT;

			// ImGui draws in its own depthless pass over the window's colour.
			info.UseDynamicRendering = true;
			info.PipelineInfoMain.PipelineRenderingCreateInfo = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR };
			info.PipelineInfoMain.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
			info.PipelineInfoMain.PipelineRenderingCreateInfo.pColorAttachmentFormats = &m_swapFormat;

			info.CheckVkResultFn = [](VkResult result) { Succeeded(result, "ImGui"); };

			ImGui_ImplVulkan_Init(&info);
			m_imgui = true;
		};

		void ShutdownImGui() override
		{
			vkDeviceWaitIdle(m_device);

			for (auto& [handle, texture] : m_textures)
				texture.imgui = VK_NULL_HANDLE;

			ImGui_ImplVulkan_Shutdown();
			ImGui_ImplGlfw_Shutdown();
			m_imgui = false;
		};

		void NewImGuiFrame() override
		{
			ImGui_ImplVulkan_NewFrame();
			ImGui_ImplGlfw_NewFrame();
		};

		void RenderImGui(ImDrawData* drawData) override
		{
			if (!m_recording || !m_haveImage)
				return;

			EndRendering();
			BeginRendering(WINDOW, false);
			ImGui_ImplVulkan_RenderDrawData(drawData, Command());
			EndRendering();
		};

		void RenderImGuiWindows() override
		{
			ImGui::UpdatePlatformWindows();
			ImGui::RenderPlatformWindowsDefault();
		};

		#pragma endregion

		#pragma region Frames

		void BeginFrame() override
		{
			m_framesBegun++;

			Frame& frame = m_frames[m_frameIndex];

			{
				LOOM_STAGE("vkWaitForFences");
				vkWaitForFences(m_device, 1, &frame.fence, VK_TRUE, UINT64_MAX);
			};

			RunDeletions(frame);
			frame.chunkIndex = 0;

			for (Chunk& chunk : frame.chunks)
				chunk.used = 0;

			if (m_swapchainDirty)
				CreateSwapchain();

			{
				LOOM_STAGE("VulkanRenderer::Acquire");
				m_haveImage = Acquire(frame);
			};

			vkResetFences(m_device, 1, &frame.fence);
			vkResetCommandPool(m_device, frame.pool, 0);

			VkCommandBufferBeginInfo begin{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
			begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
			vkBeginCommandBuffer(frame.command, &begin);

			frame.acquireWaited = false;
			m_recording = true;
			m_rendering = false;
			m_stack.assign(1, WINDOW);
			m_windowPending = Pending{ };

			if (m_haveImage)
				m_swapLayouts[m_imageIndex] = VK_IMAGE_LAYOUT_UNDEFINED;
		};

		void EndFrame() override
		{
			if (!m_recording)
				return;

			Frame& frame = m_frames[m_frameIndex];
			const VkCommandBuffer command = frame.command;

			EndRendering();

			Readback readback;

			if (m_haveImage)
			{
				// A clear nothing was drawn after still has to land.
				if (m_windowPending.color || m_windowPending.depth || m_swapLayouts[m_imageIndex] == VK_IMAGE_LAYOUT_UNDEFINED)
				{
					m_stack.assign(1, WINDOW);
					BeginRendering(WINDOW, true);
					EndRendering();
				};

				if (m_capture)
					readback = RecordReadback(command);

				Transition(command, m_swapImages[m_imageIndex], VK_IMAGE_ASPECT_COLOR_BIT, m_swapLayouts[m_imageIndex], VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
				m_swapLayouts[m_imageIndex] = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
			};

			vkEndCommandBuffer(command);
			m_recording = false;

			const VkPipelineStageFlags wait = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;

			VkSubmitInfo submit{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
			submit.commandBufferCount = 1;
			submit.pCommandBuffers = &command;

			if (m_haveImage)
			{
				if (!frame.acquireWaited)
				{
					submit.waitSemaphoreCount = 1;
					submit.pWaitSemaphores = &frame.acquired;
					submit.pWaitDstStageMask = &wait;
				};

				submit.signalSemaphoreCount = 1;
				submit.pSignalSemaphores = &m_rendered[m_imageIndex];
			};

			{
				LOOM_STAGE("vkQueueSubmit");
				Succeeded(vkQueueSubmit(m_queue, 1, &submit, frame.fence), "submitting the frame");
			};

			if (m_haveImage)
			{
				VkPresentInfoKHR present{ VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
				present.waitSemaphoreCount = 1;
				present.pWaitSemaphores = &m_rendered[m_imageIndex];
				present.swapchainCount = 1;
				present.pSwapchains = &m_swapchain;
				present.pImageIndices = &m_imageIndex;

				LOOM_STAGE("vkQueuePresentKHR");
				const VkResult result = vkQueuePresentKHR(m_queue, &present);

				if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR)
					m_swapchainDirty = true;
			};

			if (m_capture || !m_reads.empty())
				vkWaitForFences(m_device, 1, &frame.fence, VK_TRUE, UINT64_MAX);

			if (m_capture)
				DeliverReadback(readback);

			DeliverReads();

			m_frameIndex = (m_frameIndex + 1) % FRAMES_IN_FLIGHT;
		};

		void Capture(const CaptureHandler& handler) override
		{
			m_capture = handler;
		};

		#pragma endregion

		#pragma region Programs

		uint32_t CreateProgram(const std::string& name, const std::string& vertex, const std::string& fragment) override
		{
			return AddProgram(name, Glsl::Compile(vertex, fragment), VK_SHADER_STAGE_ALL_GRAPHICS);
		};

		void DeleteProgram(uint32_t handle) override
		{
			const auto found = m_programs.find(handle);

			if (found == m_programs.end())
				return;

			Defer([this, program = std::move(found->second)]() mutable { DestroyProgram(program); });
			m_programs.erase(found);
		};

		void SetUniform(uint32_t program, const char* name, float value) override
		{
			Write(program, name, &value, sizeof(value));
		};

		void SetUniform(uint32_t program, const char* name, const glm::vec3& value) override
		{
			Write(program, name, glm::value_ptr(value), sizeof(value));
		};

		void SetUniform(uint32_t program, const char* name, const glm::vec4& value) override
		{
			Write(program, name, glm::value_ptr(value), sizeof(value));
		};

		void SetUniform(uint32_t program, const char* name, const glm::mat4& value) override
		{
			Write(program, name, glm::value_ptr(value), sizeof(value));
		};

		// A mat4 array's stride is a mat4's under std140 and std430 alike.
		void SetUniforms(uint32_t program, const char* name, const glm::mat4* values, size_t count) override
		{
			Write(program, name, values, (uint32_t)(count * sizeof(glm::mat4)));
		};

		void SetUniform(uint32_t handle, const char* name, UniformType type, const void* components) override
		{
			const auto found = m_programs.find(handle);

			if (found == m_programs.end())
				return;

			Program& program = found->second;
			const auto member = program.members.find(std::string_view(name));

			if (member == program.members.end())
				return;

			const UniformTypeInfo& info = InfoOf(type);
			const uint32_t column = info.rows * sizeof(uint32_t);
			const uint32_t stride = IsMatrix(info) ? member->second.matrixStride : column;
			const uint32_t end = member->second.offset + member->second.size;

			for (int i = 0; i < info.columns; i++)
			{
				const uint32_t offset = member->second.offset + i * stride;

				if (offset + column > end)
					break;

				memcpy(program.block.data() + offset, (const uint8_t*)components + i * column, column);
			};
		};

		void SetTexture(uint32_t program, const char* name, uint32_t texture) override
		{
			const auto found = m_programs.find(program);

			if (found == m_programs.end())
				return;

			const auto sampler = found->second.samplers.find(std::string_view(name));

			if (sampler != found->second.samplers.end())
				sampler->second.texture = texture;
		};

		bool SupportsCompute() const override
		{
			return true;
		};

		uint32_t CreateComputeProgram(const std::string& name, const std::string& compute) override
		{
			return AddProgram(name, Glsl::CompileCompute(compute), VK_SHADER_STAGE_COMPUTE_BIT);
		};

		void Dispatch(uint32_t handle, uint32_t x, uint32_t y, uint32_t z) override
		{
			const auto found = m_programs.find(handle);

			if (found == m_programs.end() || found->second.stages != VK_SHADER_STAGE_COMPUTE_BIT || !found->second.computePipeline || !Ready(found->second))
				return;

			const Program& program = found->second;

			Run([&](VkCommandBuffer command)
			{
				vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, program.computePipeline);
				PushDescriptors(command, VK_PIPELINE_BIND_POINT_COMPUTE, program);
				Barrier(command);
				vkCmdDispatch(command, x, y, z);
				Barrier(command);
			});
		};

		uint32_t CreateBuffer(size_t size) override
		{
			StorageBuffer storage;
			storage.size = size;

			if (!size || !CreateBuffer(size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
				storage.buffer, storage.memory, nullptr, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
				return 0;

			Run([&](VkCommandBuffer command)
			{
				vkCmdFillBuffer(command, storage.buffer, 0, VK_WHOLE_SIZE, 0);
				Barrier(command);
			});

			const uint32_t handle = m_nextHandle++;
			m_buffers.emplace(handle, storage);

			return handle;
		};

		void SetBufferData(uint32_t handle, const void* data, size_t size, size_t offset) override
		{
			const auto found = m_buffers.find(handle);

			if (found == m_buffers.end() || !size || offset + size > found->second.size)
				return;

			const Allocation staging = Allocate(size, 1);
			memcpy(staging.mapped, data, size);

			const VkBuffer buffer = found->second.buffer;

			Run([&](VkCommandBuffer command)
			{
				const VkBufferCopy copy{ staging.offset, offset, size };

				Barrier(command);
				vkCmdCopyBuffer(command, staging.buffer, buffer, 1, &copy);
				Barrier(command);
			});
		};

		void ReadBuffer(uint32_t handle, const BufferHandler& handler) override
		{
			const auto found = m_buffers.find(handle);

			if (found == m_buffers.end())
				return;

			Read read;
			read.size = found->second.size;
			read.handler = handler;

			void* mapped = nullptr;

			if (!CreateBuffer(read.size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, read.buffer, read.memory, &mapped))
				return;

			read.mapped = (const uint8_t*)mapped;

			const VkBuffer buffer = found->second.buffer;

			Run([&](VkCommandBuffer command)
			{
				const VkBufferCopy copy{ 0, 0, read.size };

				Barrier(command);
				vkCmdCopyBuffer(command, buffer, read.buffer, 1, &copy);

				VkMemoryBarrier copied{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
				copied.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
				copied.dstAccessMask = VK_ACCESS_HOST_READ_BIT;

				vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &copied, 0, nullptr, 0, nullptr);
			});

			m_reads.push_back(std::move(read));
		};

		std::vector<uint8_t> ReadBufferNow(uint32_t handle) override
		{
			std::vector<uint8_t> data;
			const auto found = m_buffers.find(handle);

			if (found == m_buffers.end())
				return data;

			const VkDeviceSize size = found->second.size;
			const VkBuffer buffer = found->second.buffer;

			VkBuffer staging = VK_NULL_HANDLE;
			VkDeviceMemory memory = VK_NULL_HANDLE;
			void* mapped = nullptr;

			if (!CreateBuffer(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, staging, memory, &mapped))
				return data;

			if (m_recording)
				FlushFrame();

			Immediately([&](VkCommandBuffer command)
			{
				const VkBufferCopy copy{ 0, 0, size };

				Barrier(command);
				vkCmdCopyBuffer(command, buffer, staging, 1, &copy);

				VkMemoryBarrier copied{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
				copied.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
				copied.dstAccessMask = VK_ACCESS_HOST_READ_BIT;

				vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &copied, 0, nullptr, 0, nullptr);
			});

			data.assign((const uint8_t*)mapped, (const uint8_t*)mapped + size);
			DestroyBuffer(staging, memory);

			return data;
		};

		void DestroyBuffer(uint32_t handle) override
		{
			const auto found = m_buffers.find(handle);

			if (found == m_buffers.end())
				return;

			Defer([this, storage = found->second]() { DestroyBuffer(storage.buffer, storage.memory); });
			m_buffers.erase(found);
		};

		void SetBuffer(uint32_t handle, const char* block, uint32_t buffer) override
		{
			const auto found = m_programs.find(handle);

			if (found == m_programs.end())
				return;

			const auto binding = found->second.buffers.find(std::string_view(block));

			if (binding != found->second.buffers.end())
				binding->second.resource = buffer;
		};

		uint32_t CreateStorageTexture(int width, int height) override
		{
			Texture texture;
			texture.width = width;
			texture.height = height;
			texture.storage = true;

			if (!CreateAttachment(texture.color, COLOR_TARGET_FORMAT, width, height,
				VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT))
				return 0;

			texture.sampler = CreateSampler(false);

			// Zeroed.
			Immediately([&](VkCommandBuffer command)
			{
				Transition(command, texture.color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);

				const VkClearColorValue zero{ };
				const VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
				vkCmdClearColorImage(command, texture.color.image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &range);

				Barrier(command);
			});

			texture.color.layout = VK_IMAGE_LAYOUT_GENERAL;

			return Add(std::move(texture));
		};

		void SetImage(uint32_t handle, const char* name, uint32_t texture) override
		{
			const auto found = m_programs.find(handle);

			if (found == m_programs.end())
				return;

			const auto image = found->second.images.find(std::string_view(name));

			if (image != found->second.images.end())
				image->second.resource = texture;
		};

		void SetPixelated(uint32_t handle, bool pixelated) override
		{
			const auto found = m_programs.find(handle);

			if (found != m_programs.end())
				found->second.pixelated = pixelated;
		};

		#pragma endregion

		#pragma region Drawing

		void Draw(uint32_t handle, uint32_t primitive, const float* vertices, size_t count, uint32_t, VertexFormat format) override
		{
			DrawWith(handle, primitive, count, format, 1,
				[this, vertices, count](VkCommandBuffer command, size_t drawn, size_t stride)
				{
					BindStreamed(command, vertices, count, drawn, stride);
				});
		};

		uint32_t CreateVertices() override
		{
			const uint32_t handle = m_nextKept++;
			m_kept[handle] = { };

			return handle;
		};

		void SetVertices(uint32_t handle, const float* data, size_t count, uint32_t usage, const VertexLayout& layout) override
		{
			const auto found = m_kept.find(handle);

			if (found == m_kept.end())
				return;

			Kept& kept = found->second;
			Release(kept);

			kept.count = count;
			kept.layout = layout;
			kept.streamed.assign(data, data + count * FloatsPerVertex(layout));
			kept.settles = (usage == GL_STATIC_DRAW_ || kept.resident) && count > 0;
			kept.setOn = m_framesBegun;
		};

		void DrawVertices(uint32_t program, uint32_t primitive, uint32_t handle) override
		{
			DrawKept(program, primitive, handle, nullptr, 1);
		};

		void DrawInstances(uint32_t program, uint32_t primitive, uint32_t vertices, const float* instances, size_t count) override
		{
			DrawKept(program, primitive, vertices, instances, count);
		};

		void DestroyVertices(uint32_t handle) override
		{
			const auto found = m_kept.find(handle);

			if (found == m_kept.end())
				return;

			Release(found->second);
			m_kept.erase(found);
		};

		#pragma endregion

		#pragma region Textures

		uint32_t CreateTexture(int width, int height, const uint8_t* rgba) override
		{
			Texture texture;
			texture.width = width;
			texture.height = height;

			if (!CreateAttachment(texture.color, COLOR_TARGET_FORMAT, width, height,
				VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT))
				return 0;

			texture.sampler = CreateSampler(false);

			const VkDeviceSize size = (VkDeviceSize)width * height * sizeof(uint32_t);
			VkBuffer staging = VK_NULL_HANDLE;
			VkDeviceMemory memory = VK_NULL_HANDLE;
			void* mapped = nullptr;

			if (rgba && CreateBuffer(size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, staging, memory, &mapped))
				memcpy(mapped, rgba, size);

			Immediately([&texture, staging, width, height](VkCommandBuffer command)
			{
				Transition(command, texture.color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

				if (staging)
				{
					VkBufferImageCopy copy{ };
					copy.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
					copy.imageExtent = { (uint32_t)width, (uint32_t)height, 1 };
					vkCmdCopyBufferToImage(command, staging, texture.color.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
				};

				Transition(command, texture.color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
			});

			DestroyBuffer(staging, memory);

			return Add(std::move(texture));
		};

		uint32_t CreateDepthTarget(int size) override
		{
			Texture texture;
			texture.width = texture.height = size;

			if (!CreateAttachment(texture.depth, DEPTH_FORMAT, size, size,
				VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
				VK_IMAGE_ASPECT_DEPTH_BIT))
			{
				std::cerr << "Vulkan: a " << size << " square depth target could not be allocated" << std::endl;
				return 0;
			};

			texture.sampler = CreateSampler(true);

			// Cleared to the far plane, so an empty map shadows nothing.
			Immediately([&texture](VkCommandBuffer command)
			{
				Transition(command, texture.depth.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

				const VkClearDepthStencilValue far = { FAR_DEPTH, 0 };
				const VkImageSubresourceRange range = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 };
				vkCmdClearDepthStencilImage(command, texture.depth.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &far, 1, &range);

				Transition(command, texture.depth.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
			});

			texture.depth.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

			return Add(std::move(texture));
		};

		uint32_t CreateColorTarget(int width, int height) override
		{
			Texture texture;
			texture.width = width;
			texture.height = height;

			if (!CreateAttachment(texture.color, COLOR_TARGET_FORMAT, width, height,
				VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT)
				|| !CreateAttachment(texture.depth, DEPTH_FORMAT, width, height,
					VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_DEPTH_BIT))
			{
				std::cerr << "Vulkan: a " << width << 'x' << height << " render target could not be allocated" << std::endl;
				DestroyTextureNow(texture);
				return 0;
			};

			texture.sampler = CreateSampler(false);

			Immediately([&texture](VkCommandBuffer command)
			{
				Transition(command, texture.color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
				Transition(command, texture.depth.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
			});

			texture.color.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
			texture.depth.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

			return Add(std::move(texture));
		};

		uint32_t CreateDataTarget(int width, int height) override
		{
			Texture texture;
			texture.width = width;
			texture.height = height;

			if (!CreateAttachment(texture.color, DATA_TARGET_FORMAT, width, height,
				VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT))
			{
				std::cerr << "Vulkan: a " << width << 'x' << height << " data target could not be allocated" << std::endl;
				DestroyTextureNow(texture);
				return 0;
			};

			texture.sampler = CreateSampler(false, VK_FILTER_NEAREST);

			Immediately([&texture](VkCommandBuffer command)
			{
				Transition(command, texture.color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
			});

			texture.color.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

			return Add(std::move(texture));
		};

		uint32_t TargetDepth(uint32_t target) override
		{
			const auto found = m_textures.find(target);

			if (found == m_textures.end() || !found->second.color.image || !found->second.depth.image)
				return 0;

			if (found->second.depthView)
				return found->second.depthView;

			Texture view;
			view.depth = found->second.depth;
			view.width = found->second.width;
			view.height = found->second.height;
			view.sampler = CreateSampler(false, VK_FILTER_NEAREST);
			view.borrowed = true;

			const uint32_t handle = Add(std::move(view));
			m_textures.at(target).depthView = handle;

			return handle;
		};

		void DestroyTexture(uint32_t handle) override
		{
			const auto found = m_textures.find(handle);

			if (found == m_textures.end())
				return;

			const uint32_t depthView = found->second.depthView;

			Defer([this, texture = found->second]() mutable { DestroyTextureNow(texture); });
			m_textures.erase(found);

			if (depthView)
				DestroyTexture(depthView);
		};

		#pragma endregion

		#pragma region Vertex Passes

		uint32_t CreateVertexPass(const std::string& name, const std::string& code) override
		{
			const Glsl::Program compiled = Glsl::CompileCompute(PASS_PRELUDE + code + PASS_ENTRY);

			if (!compiled.compiled)
				throw std::runtime_error("Shader compile error in " + name + ":\n" + compiled.log);

			const std::vector<uint32_t>& spirv = compiled.spirv[0];

			Program program;
			program.name = name;
			program.compute = true;

			Describe(program, Glsl::Reflect(name, compiled));

			// The pass's vertices are bound apart from what Loom sets.
			std::erase_if(program.buffers, [](const auto& buffer) { return buffer.second.binding == PASS_VERTICES_BINDING; });

			VkShaderModuleCreateInfo module{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
			module.codeSize = spirv.size() * sizeof(uint32_t);
			module.pCode = spirv.data();
			vkCreateShaderModule(m_device, &module, nullptr, &program.modules.emplace_back());

			std::vector<VkDescriptorSetLayoutBinding> bindings;

			if (program.blockSize)
				bindings.push_back({ Glsl::DEFAULT_BLOCK_BINDING, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr });

			for (const auto& [samplerName, sampler] : program.samplers)
				bindings.push_back({ sampler.binding, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr });

			bindings.push_back({ PASS_VERTICES_BINDING, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr });

			VkDescriptorSetLayoutCreateInfo set{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
			set.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
			set.bindingCount = (uint32_t)bindings.size();
			set.pBindings = bindings.data();
			vkCreateDescriptorSetLayout(m_device, &set, nullptr, &program.setLayout);

			const VkPushConstantRange constants = { VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PassConstants) };

			VkPipelineLayoutCreateInfo layout{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
			layout.setLayoutCount = 1;
			layout.pSetLayouts = &program.setLayout;
			layout.pushConstantRangeCount = 1;
			layout.pPushConstantRanges = &constants;
			vkCreatePipelineLayout(m_device, &layout, nullptr, &program.layout);

			VkComputePipelineCreateInfo pipeline{ VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
			pipeline.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
			pipeline.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
			pipeline.stage.module = program.modules[0];
			pipeline.stage.pName = "main";
			pipeline.layout = program.layout;

			Succeeded(vkCreateComputePipelines(m_device, VK_NULL_HANDLE, 1, &pipeline, nullptr, &program.computePipeline), ("creating the pass " + name).c_str());

			program.block.assign(program.blockSize, 0);

			const uint32_t handle = m_nextHandle++;
			m_programs.emplace(handle, std::move(program));

			return handle;
		};

		void DeleteVertexPass(uint32_t pass) override
		{
			DeleteProgram(pass);
		};

		void RunVertexPass(uint32_t pass, uint32_t vertices, uint32_t layer) override
		{
			const auto program = m_programs.find(pass);
			const auto found = m_kept.find(vertices);

			if (!m_recording || program == m_programs.end() || !program->second.compute || !program->second.computePipeline || found == m_kept.end())
				return;

			Kept& kept = found->second;

			const auto own = std::find_if(kept.layout.layers.begin(), kept.layout.layers.end(),
				[layer](const UVLayout& candidate) { return candidate.id == layer; });

			if (kept.count == 0 || own == kept.layout.layers.end())
				return;

			if (!kept.buffer)
			{
				kept.resident = true;
				Settle(kept);

				if (!kept.buffer)
					return;
			};

			PassConstants constants;
			constants.count = (uint32_t)kept.count;
			constants.strideWords = (uint32_t)FloatsPerVertex(kept.layout);
			constants.positionWord = 0;
			constants.layerWord = (uint32_t)SourceOf(kept.layout, { layer, 0 }).offset;
			constants.layerWords = std::min(own->words, WordsPerUVLocation);

			EndRendering();

			const VkCommandBuffer command = Command();

			BarrierBuffer(command, kept.buffer,
				VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
				VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);

			vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, program->second.computePipeline);

			const VkDescriptorBufferInfo storage = { kept.buffer, 0, VK_WHOLE_SIZE };
			PushDescriptors(command, VK_PIPELINE_BIND_POINT_COMPUTE, program->second, &storage);

			vkCmdPushConstants(command, program->second.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(constants), &constants);
			vkCmdDispatch(command, (constants.count + PASS_GROUP_SIZE - 1) / PASS_GROUP_SIZE, 1, 1);

			BarrierBuffer(command, kept.buffer,
				VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
				VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT);
		};

		uint32_t CreateDataTexture() override
		{
			Texture texture;
			texture.sampler = CreateSampler(false, VK_FILTER_NEAREST);

			const uint32_t handle = Add(std::move(texture));
			SetDataTexture(handle, 1, 1, NO_TEXEL);

			return handle;
		};

		void SetDataTexture(uint32_t handle, int width, int height, const float* texels) override
		{
			const auto found = m_textures.find(handle);

			if (found == m_textures.end() || width <= 0 || height <= 0 || !texels)
				return;

			Texture& texture = found->second;

			if (!texture.color.image || texture.width != width || texture.height != height)
			{
				Attachment replacement;

				if (!CreateAttachment(replacement, DATA_TARGET_FORMAT, width, height,
					VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT))
				{
					std::cerr << "Vulkan: a " << width << 'x' << height << " data texture could not be allocated" << std::endl;
					return;
				};

				if (texture.color.image)
					Defer([this, old = texture.color]() mutable { DestroyAttachment(old); });

				texture.color = replacement;
				texture.width = width;
				texture.height = height;
			};

			Upload(texture.color, width, height, texels);
		};

		#pragma endregion

		#pragma region Targets

		void PushTarget(uint32_t target) override
		{
			EndRendering();

			const auto found = m_textures.find(target);
			m_stack.push_back(found != m_textures.end() && !found->second.storage ? target : WINDOW);
		};

		void PopTarget() override
		{
			if (m_stack.size() <= 1)
				return;

			// A clear with nothing drawn after it still has to land.
			const Pending* pending = PendingOf(m_stack.back());

			if (m_recording && pending && (pending->color || pending->depth))
				EnsureRendering(m_stack.back());

			EndRendering();
			m_stack.pop_back();
		};

		void Clear(const float* color, bool depth) override
		{
			const uint32_t target = m_stack.back();
			Pending* pending = PendingOf(target);

			if (!pending)
				return;

			if (color)
			{
				pending->color = true;
				std::copy(color, color + std::size(pending->rgba), pending->rgba);
			};

			pending->depth |= depth;

			// Mid-pass, the clear has to be drawn rather than loaded.
			if (m_rendering && m_renderingTarget == target)
				ClearInPass(target);
		};

		#pragma endregion

		#pragma region Render State

		void SetDepthBias(float slope, float constant, float clamp) override
		{
			m_biasSlope = clamp != 0.0f && !m_biasClamps ? 0.0f : slope;
			m_biasConstant = constant;
			m_biasClamp = m_biasClamps ? clamp : 0.0f;

			if (m_rendering)
				vkCmdSetDepthBias(Command(), m_biasConstant, m_biasClamp, m_biasSlope);
		};

		void SetColorWrite(bool write) override
		{
			m_colorWrite = write;
		};

		void SetDepthTestEqual(bool equal) override
		{
			m_depthCompare = equal ? VK_COMPARE_OP_LESS_OR_EQUAL : VK_COMPARE_OP_LESS;

			if (m_rendering)
				vkCmdSetDepthCompareOp(Command(), m_depthCompare);
		};

		void SetCullFace(CullFace cull) override
		{
			m_cullMode = cull == CullFace::None ? VK_CULL_MODE_NONE : cull == CullFace::Front ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_BACK_BIT;

			if (m_rendering)
				vkCmdSetCullMode(Command(), m_cullMode);
		};

		#pragma endregion

		#pragma region Queries

		glm::ivec2 TargetSize() const override
		{
			const uint32_t target = m_stack.back();

			if (target == WINDOW)
				return glm::ivec2((int)m_swapExtent.width, (int)m_swapExtent.height);

			const Texture& texture = m_textures.at(target);

			return glm::ivec2(texture.width, texture.height);
		};

		int MaxTextureSize() const override
		{
			return m_maxTextureSize;
		};

		void* ImGuiTexture(uint32_t handle) override
		{
			const auto found = m_textures.find(handle);

			if (!m_imgui || found == m_textures.end())
				return nullptr;

			Texture& texture = found->second;

			if (!texture.imgui)
				texture.imgui = ImGui_ImplVulkan_AddTexture(texture.sampler, texture.Sampled().view, texture.SampledLayout());

			return (void*)texture.imgui;
		};

		#pragma endregion

	private:
		#pragma region Types

		// The window, as a target.
		static constexpr uint32_t WINDOW = 0;

		struct Attachment
		{
			VkImage image = VK_NULL_HANDLE;
			VkDeviceMemory memory = VK_NULL_HANDLE;
			VkImageView view = VK_NULL_HANDLE;
			VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
			VkFormat format = VK_FORMAT_UNDEFINED;
		};

		// A clear asked for before anything was drawn, done by the pass's load.
		struct Pending
		{
			bool color = false;
			bool depth = false;
			float rgba[RGBA]{ };
		};

		// A texture has colour, a depth target depth, a colour target both; the first is sampled.
		struct Texture
		{
			Attachment color;
			Attachment depth;
			VkSampler sampler = VK_NULL_HANDLE;
			int width = 0;
			int height = 0;
			Pending pending;
			VkDescriptorSet imgui = VK_NULL_HANDLE;

			// A colour target's depth view, and the target that owns its image.
			uint32_t depthView = 0;
			bool borrowed = false;

			// CreateStorageTexture's, which compute writes and samples in the one
			// layout, and nothing draws into.
			bool storage = false;

			const Attachment& Sampled() const { return color.image ? color : depth; };
			VkImageLayout SampledLayout() const { return storage ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL; };

			// Read by comparing, as a shadow map is.
			bool Shadow() const { return !color.image && !borrowed; };
		};

		// A UV layer slot a program's vertex stage reads, and where.
		struct UVBinding
		{
			UVSlot slot;
			uint32_t location = 0;
		};

		struct Program
		{
			struct Sampler
			{
				uint32_t binding;
				bool shadow;
				uint32_t texture = 0;
			};

			// A storage block or image, and the buffer or texture set for it.
			struct Storage
			{
				uint32_t binding;
				uint32_t resource = 0;
			};

			std::string name;

			// The graphics stages, or compute.
			VkShaderStageFlags stages = 0;
			std::vector<VkShaderModule> modules;
			VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
			VkPipelineLayout layout = VK_NULL_HANDLE;

			bool hasPosition = false;
			bool hasUV = false;
			bool hasNormal = false;
			bool hasColor = false;
			bool hasInstance = false;
			std::vector<UVBinding> uvSlots;
			bool pixelated = false;
			uint32_t blockSize = 0;
			std::vector<uint8_t> block;
			ByName<Glsl::Layout::Member> members;
			ByName<Sampler> samplers;
			ByName<Storage> buffers;
			ByName<Storage> images;

			std::unordered_map<PipelineKey, VkPipeline, PipelineKeyHash> pipelines;

			// A vertex pass has its one compute stage in modules[0] and its pipeline here.
			bool compute = false;
			VkPipeline computePipeline = VK_NULL_HANDLE;
		};

		struct StorageBuffer
		{
			VkBuffer buffer = VK_NULL_HANDLE;
			VkDeviceMemory memory = VK_NULL_HANDLE;
			VkDeviceSize size = 0;
		};

		// What ReadBuffer copied a buffer into, handed over once the frame is done.
		struct Read
		{
			VkBuffer buffer = VK_NULL_HANDLE;
			VkDeviceMemory memory = VK_NULL_HANDLE;
			const uint8_t* mapped = nullptr;
			VkDeviceSize size = 0;
			BufferHandler handler;
		};

		struct Chunk
		{
			VkBuffer buffer = VK_NULL_HANDLE;
			VkDeviceMemory memory = VK_NULL_HANDLE;
			uint8_t* mapped = nullptr;
			VkDeviceSize size = 0;
			VkDeviceSize used = 0;
		};

		// Vertices on the GPU, or as handed over until then; settles and setOn track staying.
		struct Kept
		{
			VkBuffer buffer = VK_NULL_HANDLE;
			VkDeviceMemory memory = VK_NULL_HANDLE;
			std::vector<float> streamed;
			size_t count = 0;
			VertexLayout layout;
			bool settles = false;
			unsigned long long setOn = 0;

			// A vertex pass has run on them, so they stay on the GPU, where it writes them.
			bool resident = false;
		};

		struct Allocation
		{
			VkBuffer buffer;
			VkDeviceSize offset;
			uint8_t* mapped;
		};

		struct Frame
		{
			VkCommandPool pool = VK_NULL_HANDLE;
			VkCommandBuffer command = VK_NULL_HANDLE;
			VkFence fence = VK_NULL_HANDLE;
			VkSemaphore acquired = VK_NULL_HANDLE;

			// A flush inside the frame has submitted a wait on acquired already.
			bool acquireWaited = false;

			std::vector<Chunk> chunks;
			size_t chunkIndex = 0;

			// Run once the GPU is done with this frame.
			std::vector<std::function<void()>> deletions;
		};

		struct Readback
		{
			VkBuffer buffer = VK_NULL_HANDLE;
			VkDeviceMemory memory = VK_NULL_HANDLE;
			uint8_t* mapped = nullptr;
			int width = 0;
			int height = 0;
		};

		#pragma endregion

		#pragma region Drawing Helpers

		// Hands count vertices over for this draw alone, drawn of them.
		void BindStreamed(VkCommandBuffer command, const float* vertices, size_t count, size_t drawn, size_t stride)
		{
			const Allocation vertexData = Allocate(drawn * stride, sizeof(float));

			// None reads zeros, as GL does with its arrays off.
			if (!vertices)
				memset(vertexData.mapped, 0, drawn * stride);
			else
			{
				memcpy(vertexData.mapped, vertices, count * stride);

				if (drawn > count)
					memcpy(vertexData.mapped + count * stride, vertices, stride);
			};

			vkCmdBindVertexBuffers(command, VERTEX_BINDING, 1, &vertexData.buffer, &vertexData.offset);
		};

		// Hands a program its uniforms, textures, buffers and images, and a
		// pass the vertices. Into members, so nothing is allocated, reserved so
		// the writes' pointers into them stay put.
		void PushDescriptors(VkCommandBuffer command, VkPipelineBindPoint bindPoint, const Program& program, const VkDescriptorBufferInfo* storage = nullptr)
		{
			m_writes.clear();
			m_images.clear();
			m_bufferInfos.clear();
			m_images.reserve(program.samplers.size() + program.images.size());
			m_bufferInfos.reserve(program.buffers.size() + 1);

			const auto write = [this](uint32_t binding, VkDescriptorType type, const VkDescriptorBufferInfo* buffer, const VkDescriptorImageInfo* image)
			{
				VkWriteDescriptorSet descriptor{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
				descriptor.dstBinding = binding;
				descriptor.descriptorCount = 1;
				descriptor.descriptorType = type;
				descriptor.pBufferInfo = buffer;
				descriptor.pImageInfo = image;
				m_writes.push_back(descriptor);
			};

			if (program.blockSize)
			{
				const Allocation uniforms = Allocate(program.blockSize, m_uniformAlignment);
				memcpy(uniforms.mapped, program.block.data(), program.blockSize);

				m_bufferInfos.push_back({ uniforms.buffer, uniforms.offset, program.blockSize });
				write(Glsl::DEFAULT_BLOCK_BINDING, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, &m_bufferInfos.back(), nullptr);
			};

			for (const auto& [name, sampler] : program.samplers)
			{
				const Texture& texture = SampledTexture(sampler);
				const VkSampler sampling = program.pixelated && !sampler.shadow ? m_nearestSampler : texture.sampler;

				m_images.push_back({ sampling, texture.Sampled().view, texture.SampledLayout() });
				write(sampler.binding, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, nullptr, &m_images.back());
			};

			for (const auto& [block, buffer] : program.buffers)
			{
				m_bufferInfos.push_back({ m_buffers.at(buffer.resource).buffer, 0, VK_WHOLE_SIZE });
				write(buffer.binding, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &m_bufferInfos.back(), nullptr);
			};

			for (const auto& [name, image] : program.images)
			{
				m_images.push_back({ VK_NULL_HANDLE, m_textures.at(image.resource).color.view, VK_IMAGE_LAYOUT_GENERAL });
				write(image.binding, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, nullptr, &m_images.back());
			};

			if (storage)
				write(PASS_VERTICES_BINDING, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, storage, nullptr);

			if (!m_writes.empty())
				m_pushDescriptorSet(command, bindPoint, program.layout, 0, (uint32_t)m_writes.size(), m_writes.data());
		};

		// Once, or once per instance.
		void DrawKept(uint32_t program, uint32_t primitive, uint32_t handle, const float* instances, size_t instanceCount)
		{
			const auto found = m_kept.find(handle);

			if (found == m_kept.end())
				return;

			Kept& kept = found->second;

			// Moving costs a GPU wait, so only vertices stable for a whole frame move.
			if (!kept.buffer && kept.settles && (kept.resident || kept.setOn != m_framesBegun))
				Settle(kept);

			DrawWith(program, primitive, kept.count, kept.layout, instanceCount,
				[this, &kept, instances, instanceCount](VkCommandBuffer command, size_t drawn, size_t stride)
				{
					if (kept.buffer)
					{
						const VkDeviceSize offset = 0;
						vkCmdBindVertexBuffers(command, VERTEX_BINDING, 1, &kept.buffer, &offset);
					}
					else BindStreamed(command, kept.streamed.data(), kept.count, drawn, stride);

					if (instances)
					{
						const Allocation instanceData = Allocate(instanceCount * INSTANCE_SIZE, sizeof(float));
						memcpy(instanceData.mapped, instances, instanceCount * INSTANCE_SIZE);

						vkCmdBindVertexBuffers(command, INSTANCE_BINDING, 1, &instanceData.buffer, &instanceData.offset);
					};
				});
		};

		// Vertices bound by bind, instances in INSTANCE_BINDING; a loop draws one more.
		template<typename Bind>
		void DrawWith(uint32_t handle, uint32_t primitive, size_t count, const VertexLayout& layout, size_t instances, const Bind& bind)
		{
			if (!m_recording || count == 0)
				return;

			const auto found = m_programs.find(handle);

			if (found == m_programs.end())
				return;

			Program& program = found->second;
			const uint32_t target = m_stack.back();

			if ((target == WINDOW && !m_haveImage) || program.stages != VK_SHADER_STAGE_ALL_GRAPHICS || !Ready(program))
				return;

			EnsureRendering(target);

			const VertexFormat format = layout.format;
			const VkPipeline pipeline = PipelineFor(program, Topology(primitive), target, layout);

			if (!pipeline)
				return;

			const VkCommandBuffer command = Command();

			if (pipeline != m_boundPipeline)
			{
				vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
				m_boundPipeline = pipeline;
			};

			// A loop is a strip with its first vertex again at the end.
			const size_t drawn = primitive == GL_LINE_LOOP_ ? count + 1 : count;
			const size_t stride = FloatsPerVertex(layout) * sizeof(float);

			if (program.hasPosition || program.hasUV || program.hasNormal || program.hasColor || program.hasInstance || !program.uvSlots.empty())
				bind(command, drawn, stride);

			if (program.hasNormal && !HasNormals(format))
			{
				const Allocation noNormal = Allocate(NORMAL_SIZE, sizeof(float));
				memset(noNormal.mapped, 0, NORMAL_SIZE);

				vkCmdBindVertexBuffers(command, NO_NORMAL_BINDING, 1, &noNormal.buffer, &noNormal.offset);
			};

			if (program.hasColor && format != VertexFormat::PositionUVNormalColor)
			{
				const Allocation noColor = Allocate(COLOR_SIZE, sizeof(float));
				memcpy(noColor.mapped, NO_COLOR, COLOR_SIZE);

				vkCmdBindVertexBuffers(command, NO_COLOR_BINDING, 1, &noColor.buffer, &noColor.offset);
			};

			const bool lacksLayer = std::any_of(
				program.uvSlots.begin(),
				program.uvSlots.end(),
				[&layout](const UVBinding& binding) { return SourceOf(layout, binding.slot).words == 0; });

			if (lacksLayer)
			{
				const Allocation noUV = Allocate(UV_SLOT_SIZE, sizeof(uint32_t));
				memset(noUV.mapped, 0, UV_SLOT_SIZE);

				vkCmdBindVertexBuffers(command, NO_UV_BINDING, 1, &noUV.buffer, &noUV.offset);
			};

			PushDescriptors(command, VK_PIPELINE_BIND_POINT_GRAPHICS, program, nullptr);

			vkCmdDraw(command, (uint32_t)drawn, (uint32_t)instances, 0, 0);
		};

		#pragma endregion

		#pragma region Device

		bool CreateInstance()
		{
			uint32_t count = 0;
			const char** required = glfwGetRequiredInstanceExtensions(&count);
			std::vector<const char*> extensions(required, required + count);
			std::vector<const char*> layers;

#ifndef NDEBUG
			constexpr const char* VALIDATION = "VK_LAYER_KHRONOS_validation";

			if (HasLayer(VALIDATION))
			{
				layers.push_back(VALIDATION);
				extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
			};
#endif

			VkApplicationInfo application{ VK_STRUCTURE_TYPE_APPLICATION_INFO };
			application.pApplicationName = "Loom";
			application.pEngineName = "Loom";
			application.apiVersion = API_VERSION;

			VkInstanceCreateInfo info{ VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
			info.pApplicationInfo = &application;
			info.enabledExtensionCount = (uint32_t)extensions.size();
			info.ppEnabledExtensionNames = extensions.data();
			info.enabledLayerCount = (uint32_t)layers.size();
			info.ppEnabledLayerNames = layers.data();

			if (!Succeeded(vkCreateInstance(&info, nullptr, &m_instance), "creating the instance"))
				return false;

			if (!layers.empty())
				CreateMessenger();

			return true;
		};

		void CreateMessenger()
		{
			auto create = (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(m_instance, "vkCreateDebugUtilsMessengerEXT");

			if (!create)
				return;

			VkDebugUtilsMessengerCreateInfoEXT info{ VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT };
			info.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
			info.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
			info.pfnUserCallback = OnDebugMessage;

			create(m_instance, &info, nullptr, &m_messenger);
		};

		void DestroyMessenger()
		{
			auto destroy = (PFN_vkDestroyDebugUtilsMessengerEXT)vkGetInstanceProcAddr(m_instance, "vkDestroyDebugUtilsMessengerEXT");

			if (destroy)
				destroy(m_instance, m_messenger, nullptr);
		};

		// The first capable device, discrete first.
		bool PickDevice()
		{
			uint32_t count = 0;
			vkEnumeratePhysicalDevices(m_instance, &count, nullptr);

			std::vector<VkPhysicalDevice> devices(count);
			vkEnumeratePhysicalDevices(m_instance, &count, devices.data());

			for (const bool discrete : { true, false })
				for (VkPhysicalDevice device : devices)
				{
					VkPhysicalDeviceProperties properties;
					vkGetPhysicalDeviceProperties(device, &properties);

					if ((properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) != discrete
						|| properties.apiVersion < API_VERSION
						|| !std::all_of(DEVICE_EXTENSIONS.begin(), DEVICE_EXTENSIONS.end(),
							[device](const char* name) { return HasExtension(device, name); }))
						continue;

					uint32_t families = 0;
					vkGetPhysicalDeviceQueueFamilyProperties(device, &families, nullptr);

					std::vector<VkQueueFamilyProperties> queues(families);
					vkGetPhysicalDeviceQueueFamilyProperties(device, &families, queues.data());

					for (uint32_t family = 0; family < families; family++)
					{
						VkBool32 present = VK_FALSE;
						vkGetPhysicalDeviceSurfaceSupportKHR(device, family, m_surface, &present);

						if (present && (queues[family].queueFlags & VK_QUEUE_GRAPHICS_BIT))
						{
							m_physicalDevice = device;
							m_queueFamily = family;
							return true;
						};
					};
				};

			std::cerr << "Vulkan: no device has the 1.3 features, push descriptors and GL style depth this needs" << std::endl;
			return false;
		};

		bool CreateDevice()
		{
			const float priority = 1.0f;

			VkDeviceQueueCreateInfo queue{ VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
			queue.queueFamilyIndex = m_queueFamily;
			queue.queueCount = 1;
			queue.pQueuePriorities = &priority;

			VkPhysicalDeviceDepthClipControlFeaturesEXT depthClip{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_CONTROL_FEATURES_EXT };
			depthClip.depthClipControl = VK_TRUE;

			std::vector<const char*> extensions(DEVICE_EXTENSIONS.begin(), DEVICE_EXTENSIONS.end());

			// Lets points leave gl_PointSize alone, as GL does.
			VkPhysicalDeviceMaintenance5FeaturesKHR maintenance5{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR };
			maintenance5.maintenance5 = VK_TRUE;

			if (HasExtension(m_physicalDevice, VK_KHR_MAINTENANCE_5_EXTENSION_NAME))
			{
				extensions.push_back(VK_KHR_MAINTENANCE_5_EXTENSION_NAME);
				depthClip.pNext = &maintenance5;
			};

			VkPhysicalDeviceVulkan13Features features13{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
			features13.dynamicRendering = VK_TRUE;
			features13.pNext = &depthClip;

			VkPhysicalDeviceFeatures supported{};
			vkGetPhysicalDeviceFeatures(m_physicalDevice, &supported);

			VkPhysicalDeviceFeatures enabled{};
			enabled.depthBiasClamp = supported.depthBiasClamp;
			m_biasClamps = supported.depthBiasClamp;

			VkDeviceCreateInfo info{ VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
			info.pNext = &features13;
			info.pEnabledFeatures = &enabled;
			info.queueCreateInfoCount = 1;
			info.pQueueCreateInfos = &queue;
			info.enabledExtensionCount = (uint32_t)extensions.size();
			info.ppEnabledExtensionNames = extensions.data();

			if (!Succeeded(vkCreateDevice(m_physicalDevice, &info, nullptr, &m_device), "creating the device"))
				return false;

			vkGetDeviceQueue(m_device, m_queueFamily, 0, &m_queue);

			// Through the device, since an older loader may not export it.
			m_pushDescriptorSet = (PFN_vkCmdPushDescriptorSetKHR)vkGetDeviceProcAddr(m_device, "vkCmdPushDescriptorSetKHR");
			m_beginRendering = (PFN_vkCmdBeginRendering)vkGetDeviceProcAddr(m_device, "vkCmdBeginRendering");
			m_endRendering = (PFN_vkCmdEndRendering)vkGetDeviceProcAddr(m_device, "vkCmdEndRendering");

			m_nearestSampler = CreateSampler(false, VK_FILTER_NEAREST);

			return m_pushDescriptorSet && m_beginRendering && m_endRendering;
		};

		bool CreateFrames()
		{
			VkCommandPoolCreateInfo pool{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
			pool.queueFamilyIndex = m_queueFamily;
			pool.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;

			if (!Succeeded(vkCreateCommandPool(m_device, &pool, nullptr, &m_immediatePool), "creating a command pool"))
				return false;

			for (Frame& frame : m_frames)
			{
				if (!Succeeded(vkCreateCommandPool(m_device, &pool, nullptr, &frame.pool), "creating a command pool"))
					return false;

				VkCommandBufferAllocateInfo command{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
				command.commandPool = frame.pool;
				command.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
				command.commandBufferCount = 1;
				vkAllocateCommandBuffers(m_device, &command, &frame.command);

				VkFenceCreateInfo fence{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
				fence.flags = VK_FENCE_CREATE_SIGNALED_BIT;
				vkCreateFence(m_device, &fence, nullptr, &frame.fence);

				VkSemaphoreCreateInfo semaphore{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
				vkCreateSemaphore(m_device, &semaphore, nullptr, &frame.acquired);
			};

			return true;
		};

		#pragma endregion

		#pragma region Swapchain

		bool CreateSwapchain()
		{
			m_swapchainDirty = false;

			int width = 0;
			int height = 0;
			glfwGetFramebufferSize(m_window, &width, &height);

			if (m_device)
				vkDeviceWaitIdle(m_device);

			VkSurfaceCapabilitiesKHR capabilities;
			vkGetPhysicalDeviceSurfaceCapabilitiesKHR(m_physicalDevice, m_surface, &capabilities);

			// Minimised: there is nothing to present into until it comes back.
			if (width <= 0 || height <= 0 || capabilities.maxImageExtent.width == 0)
			{
				m_swapExtent = { 0, 0 };
				return true;
			};

			if (m_swapFormat == VK_FORMAT_UNDEFINED)
				m_swapFormat = PickSurfaceFormat();

			m_swapExtent = capabilities.currentExtent.width != UINT32_MAX
				? capabilities.currentExtent
				: VkExtent2D{
					std::clamp((uint32_t)width, capabilities.minImageExtent.width, capabilities.maxImageExtent.width),
					std::clamp((uint32_t)height, capabilities.minImageExtent.height, capabilities.maxImageExtent.height) };

			m_minImageCount = capabilities.minImageCount + 1;

			if (capabilities.maxImageCount)
				m_minImageCount = std::min(m_minImageCount, capabilities.maxImageCount);

			VkSwapchainCreateInfoKHR info{ VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };
			info.surface = m_surface;
			info.minImageCount = m_minImageCount;
			info.imageFormat = m_swapFormat;
			info.imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
			info.imageExtent = m_swapExtent;
			info.imageArrayLayers = 1;
			info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
			info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
			info.preTransform = capabilities.currentTransform;
			info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
			info.presentMode = PresentMode();
			info.clipped = VK_TRUE;
			info.oldSwapchain = m_swapchain;

			VkSwapchainKHR swapchain = VK_NULL_HANDLE;

			if (!Succeeded(vkCreateSwapchainKHR(m_device, &info, nullptr, &swapchain), "creating the swapchain"))
				return false;

			DestroySwapchain();
			m_swapchain = swapchain;

			uint32_t count = 0;
			vkGetSwapchainImagesKHR(m_device, m_swapchain, &count, nullptr);
			m_swapImages.resize(count);
			vkGetSwapchainImagesKHR(m_device, m_swapchain, &count, m_swapImages.data());

			m_swapLayouts.assign(count, VK_IMAGE_LAYOUT_UNDEFINED);
			m_swapViews.resize(count);
			m_rendered.resize(count);

			for (uint32_t i = 0; i < count; i++)
			{
				m_swapViews[i] = CreateView(m_swapImages[i], m_swapFormat, VK_IMAGE_ASPECT_COLOR_BIT);

				VkSemaphoreCreateInfo semaphore{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
				vkCreateSemaphore(m_device, &semaphore, nullptr, &m_rendered[i]);
			};

			return CreateAttachment(m_windowDepth, DEPTH_FORMAT, (int)m_swapExtent.width, (int)m_swapExtent.height,
				VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
		};

		VkFormat PickSurfaceFormat() const
		{
			uint32_t count = 0;
			vkGetPhysicalDeviceSurfaceFormatsKHR(m_physicalDevice, m_surface, &count, nullptr);

			std::vector<VkSurfaceFormatKHR> formats(count);
			vkGetPhysicalDeviceSurfaceFormatsKHR(m_physicalDevice, m_surface, &count, formats.data());

			// Not sRGB: GL's default framebuffer writes what the shader says.
			for (const VkFormat wanted : { VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM })
				for (const VkSurfaceFormatKHR& format : formats)
					if (format.format == wanted && format.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
						return wanted;

			return formats.empty() ? VK_FORMAT_B8G8R8A8_UNORM : formats.front().format;
		};

		// FIFO always exists; without vsync, a non-waiting mode, tearing-free first.
		VkPresentModeKHR PresentMode() const
		{
			if (Engine::vsync)
				return VK_PRESENT_MODE_FIFO_KHR;

			uint32_t count = 0;
			vkGetPhysicalDeviceSurfacePresentModesKHR(m_physicalDevice, m_surface, &count, nullptr);

			std::vector<VkPresentModeKHR> modes(count);
			vkGetPhysicalDeviceSurfacePresentModesKHR(m_physicalDevice, m_surface, &count, modes.data());

			for (const VkPresentModeKHR wanted : { VK_PRESENT_MODE_MAILBOX_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR })
				if (std::find(modes.begin(), modes.end(), wanted) != modes.end())
					return wanted;

			return VK_PRESENT_MODE_FIFO_KHR;
		};

		void DestroySwapchain()
		{
			for (VkImageView view : m_swapViews)
				vkDestroyImageView(m_device, view, nullptr);

			for (VkSemaphore semaphore : m_rendered)
				vkDestroySemaphore(m_device, semaphore, nullptr);

			m_swapViews.clear();
			m_rendered.clear();
			m_swapImages.clear();
			m_swapLayouts.clear();

			DestroyAttachment(m_windowDepth);

			if (m_swapchain)
				vkDestroySwapchainKHR(m_device, m_swapchain, nullptr);

			m_swapchain = VK_NULL_HANDLE;
		};

		bool Acquire(Frame& frame)
		{
			if (!m_swapchain || m_swapExtent.width == 0)
			{
				m_swapchainDirty = true;
				return false;
			};

			VkResult result = vkAcquireNextImageKHR(m_device, m_swapchain, UINT64_MAX, frame.acquired, VK_NULL_HANDLE, &m_imageIndex);

			if (result == VK_ERROR_OUT_OF_DATE_KHR)
			{
				CreateSwapchain();

				if (!m_swapchain || m_swapExtent.width == 0)
					return false;

				result = vkAcquireNextImageKHR(m_device, m_swapchain, UINT64_MAX, frame.acquired, VK_NULL_HANDLE, &m_imageIndex);
			};

			if (result == VK_SUBOPTIMAL_KHR)
				m_swapchainDirty = true;

			return result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR;
		};

		#pragma endregion

		#pragma region Passes

		VkCommandBuffer Command() const
		{
			return m_frames[m_frameIndex].command;
		};

		// Submits what the frame has recorded and waits for it, so a synchronous read sees it.
		// Recording carries on in the same command buffer, reset; a later pass loads what was drawn.
		void FlushFrame()
		{
			Frame& frame = m_frames[m_frameIndex];
			const VkCommandBuffer command = frame.command;

			EndRendering();
			vkEndCommandBuffer(command);

			const VkPipelineStageFlags wait = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;

			VkSubmitInfo submit{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
			submit.commandBufferCount = 1;
			submit.pCommandBuffers = &command;

			if (m_haveImage && !frame.acquireWaited)
			{
				submit.waitSemaphoreCount = 1;
				submit.pWaitSemaphores = &frame.acquired;
				submit.pWaitDstStageMask = &wait;
				frame.acquireWaited = true;
			};

			Succeeded(vkQueueSubmit(m_queue, 1, &submit, VK_NULL_HANDLE), "flushing the frame");
			vkQueueWaitIdle(m_queue);

			vkResetCommandPool(m_device, frame.pool, 0);

			VkCommandBufferBeginInfo begin{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
			begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
			vkBeginCommandBuffer(command, &begin);
		};

		Pending* PendingOf(uint32_t target)
		{
			if (target == WINDOW)
				return &m_windowPending;

			const auto found = m_textures.find(target);

			return found == m_textures.end() ? nullptr : &found->second.pending;
		};

		void EnsureRendering(uint32_t target)
		{
			if (m_rendering && m_renderingTarget == target && m_renderingDepth)
				return;

			EndRendering();
			BeginRendering(target, true);
		};

		// Loads the target's contents or clears to what Clear asked.
		void BeginRendering(uint32_t target, bool withDepth)
		{
			const VkCommandBuffer command = Command();
			Pending& pending = *PendingOf(target);

			Attachment* color = nullptr;
			Attachment* depth = nullptr;
			VkImageView colorView = VK_NULL_HANDLE;
			VkImageLayout* colorLayout = nullptr;
			VkImage colorImage = VK_NULL_HANDLE;
			VkExtent2D extent;

			if (target == WINDOW)
			{
				colorImage = m_swapImages[m_imageIndex];
				colorView = m_swapViews[m_imageIndex];
				colorLayout = &m_swapLayouts[m_imageIndex];
				depth = &m_windowDepth;
				extent = m_swapExtent;
			}
			else
			{
				Texture& texture = m_textures.at(target);

				if (texture.color.image)
				{
					color = &texture.color;
					colorImage = color->image;
					colorView = color->view;
					colorLayout = &color->layout;
				};

				depth = texture.depth.image ? &texture.depth : nullptr;
				extent = { (uint32_t)texture.width, (uint32_t)texture.height };
			};

			if (!withDepth)
				depth = nullptr;

			VkRenderingAttachmentInfo colorAttachment{ VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
			VkRenderingAttachmentInfo depthAttachment{ VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };

			VkRenderingInfo info{ VK_STRUCTURE_TYPE_RENDERING_INFO };
			info.renderArea = { { 0, 0 }, extent };
			info.layerCount = 1;

			if (colorImage)
			{
				Transition(command, colorImage, VK_IMAGE_ASPECT_COLOR_BIT, *colorLayout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
				*colorLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

				colorAttachment.imageView = colorView;
				colorAttachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
				colorAttachment.loadOp = pending.color ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
				colorAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
				std::copy(std::begin(pending.rgba), std::end(pending.rgba), colorAttachment.clearValue.color.float32);
				pending.color = false;

				info.colorAttachmentCount = 1;
				info.pColorAttachments = &colorAttachment;
			};

			if (depth)
			{
				Transition(command, depth->image, VK_IMAGE_ASPECT_DEPTH_BIT, depth->layout, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL);
				depth->layout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;

				depthAttachment.imageView = depth->view;
				depthAttachment.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
				depthAttachment.loadOp = pending.depth ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
				depthAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
				depthAttachment.clearValue.depthStencil = { FAR_DEPTH, 0 };
				pending.depth = false;

				info.pDepthAttachment = &depthAttachment;
			};

			m_beginRendering(command, &info);

			m_rendering = true;
			m_renderingTarget = target;
			m_renderingDepth = depth != nullptr;
			m_renderingFormat = colorImage ? (target == WINDOW ? m_swapFormat : color->format) : VK_FORMAT_UNDEFINED;
			m_boundPipeline = VK_NULL_HANDLE;

			// The window draws flipped to right GL's rows; textures read back bottom row first.
			const bool flipped = target == WINDOW;
			const VkViewport viewport =
			{
				0.0f,
				flipped ? (float)extent.height : 0.0f,
				(float)extent.width,
				flipped ? -(float)extent.height : (float)extent.height,
				0.0f,
				1.0f,
			};
			const VkRect2D scissor = { { 0, 0 }, extent };

			vkCmdSetViewport(command, 0, 1, &viewport);
			vkCmdSetScissor(command, 0, 1, &scissor);
			vkCmdSetDepthBias(command, m_biasConstant, m_biasClamp, m_biasSlope);
			vkCmdSetDepthCompareOp(command, m_depthCompare);
			vkCmdSetCullMode(command, m_cullMode);
		};

		void EndRendering()
		{
			if (!m_rendering)
				return;

			const VkCommandBuffer command = Command();
			m_endRendering(command);
			m_rendering = false;

			if (m_renderingTarget == WINDOW)
				return;

			// Back to sampled, how every texture waits between passes.
			Texture& texture = m_textures.at(m_renderingTarget);

			if (texture.color.image)
				ToSampled(command, texture.color, VK_IMAGE_ASPECT_COLOR_BIT);

			if (texture.depth.image)
				ToSampled(command, texture.depth, VK_IMAGE_ASPECT_DEPTH_BIT);
		};

		static void ToSampled(VkCommandBuffer command, Attachment& attachment, VkImageAspectFlags aspect)
		{
			if (attachment.layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
				return;

			Transition(command, attachment.image, aspect, attachment.layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
			attachment.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		};

		void ClearInPass(uint32_t target)
		{
			Pending& pending = *PendingOf(target);

			std::vector<VkClearAttachment> clears;

			if (pending.color && m_renderingFormat != VK_FORMAT_UNDEFINED)
			{
				VkClearAttachment clear{ VK_IMAGE_ASPECT_COLOR_BIT, 0 };
				std::copy(std::begin(pending.rgba), std::end(pending.rgba), clear.clearValue.color.float32);
				clears.push_back(clear);
				pending.color = false;
			};

			if (pending.depth && m_renderingDepth)
			{
				VkClearAttachment clear{ VK_IMAGE_ASPECT_DEPTH_BIT, 0 };
				clear.clearValue.depthStencil = { FAR_DEPTH, 0 };
				clears.push_back(clear);
				pending.depth = false;
			};

			if (clears.empty())
				return;

			const glm::ivec2 size = TargetSize();
			const VkClearRect rect = { { { 0, 0 }, { (uint32_t)size.x, (uint32_t)size.y } }, 0, 1 };

			vkCmdClearAttachments(Command(), (uint32_t)clears.size(), clears.data(), 1, &rect);
		};

		// A full barrier, as every pass boundary here is.
		static void Transition(VkCommandBuffer command, VkImage image, VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to)
		{
			VkImageMemoryBarrier barrier{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
			barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
			barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
			barrier.oldLayout = from;
			barrier.newLayout = to;
			barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barrier.image = image;
			barrier.subresourceRange = { aspect, 0, 1, 0, 1 };

			vkCmdPipelineBarrier(
				command,
				VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
				VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
				0,
				0, nullptr,
				0, nullptr,
				1, &barrier);
		};

		#pragma endregion

		#pragma region Pipelines

		VkPipeline PipelineFor(Program& program, VkPrimitiveTopology topology, uint32_t target, const VertexLayout& layout)
		{
			const VertexFormat format = layout.format;
			const bool flipped = target == WINDOW;
			const uint32_t stride = (uint32_t)(FloatsPerVertex(layout) * sizeof(float));

			PipelineKey key;
			key.state =
				(uint64_t)topology
				| ((uint64_t)m_renderingFormat << FORMAT_SHIFT)
				| ((uint64_t)m_renderingDepth << DEPTH_SHIFT)
				| ((uint64_t)flipped << FLIP_SHIFT)
				| ((uint64_t)m_colorWrite << COLOR_WRITE_SHIFT)
				| ((uint64_t)format << VERTEX_FORMAT_SHIFT);
			key.stride = stride;

			std::array<UVSource, UVLayerLocations> sources{ };

			for (size_t i = 0; i < program.uvSlots.size(); i++)
			{
				sources[i] = SourceOf(layout, program.uvSlots[i].slot);
				key.slots[i] = (uint32_t)(sources[i].offset << SLOT_WORDS_BITS) | sources[i].words;
			};

			const auto found = program.pipelines.find(key);

			if (found != program.pipelines.end())
				return found->second;

			const float flip = flipped ? -1.0f : 1.0f;
			const VkSpecializationMapEntry entry = { Glsl::FLIP_CONSTANT_ID, 0, sizeof(flip) };

			VkSpecializationInfo specialization{ };
			specialization.mapEntryCount = 1;
			specialization.pMapEntries = &entry;
			specialization.dataSize = sizeof(flip);
			specialization.pData = &flip;

			VkPipelineShaderStageCreateInfo stages[] = { { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO }, { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO } };
			stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
			stages[0].module = program.modules[0];
			stages[0].pName = "main";
			stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
			stages[1].module = program.modules[1];
			stages[1].pName = "main";
			stages[1].pSpecializationInfo = &specialization;

			// Missing attributes read GL's defaults: position for UV, zero normal, white colour.
			const uint32_t uvOffset = format != VertexFormat::Position ? UV_OFFSET : 0;

			std::vector<VkVertexInputBindingDescription> bindings = { { VERTEX_BINDING, stride, VK_VERTEX_INPUT_RATE_VERTEX } };
			std::vector<VkVertexInputAttributeDescription> attributes;

			if (program.hasPosition)
				attributes.push_back({ POSITION_LOCATION, VERTEX_BINDING, VK_FORMAT_R32G32B32_SFLOAT, 0 });

			if (program.hasUV)
				attributes.push_back({ UV_LOCATION, VERTEX_BINDING, VK_FORMAT_R32G32_SFLOAT, uvOffset });

			if (program.hasNormal && HasNormals(format))
				attributes.push_back({ NORMAL_LOCATION, VERTEX_BINDING, VK_FORMAT_R32G32B32_SFLOAT, NORMAL_OFFSET });
			else if (program.hasNormal)
			{
				// No stride, so every vertex of every instance reads the same zeros.
				bindings.push_back({ NO_NORMAL_BINDING, 0, VK_VERTEX_INPUT_RATE_VERTEX });
				attributes.push_back({ NORMAL_LOCATION, NO_NORMAL_BINDING, VK_FORMAT_R32G32B32_SFLOAT, 0 });
			};

			if (program.hasColor && format == VertexFormat::PositionUVNormalColor)
				attributes.push_back({ COLOR_LOCATION, VERTEX_BINDING, VK_FORMAT_R32G32B32A32_SFLOAT, COLOR_OFFSET });
			else if (program.hasColor)
			{
				bindings.push_back({ NO_COLOR_BINDING, 0, VK_VERTEX_INPUT_RATE_VERTEX });
				attributes.push_back({ COLOR_LOCATION, NO_COLOR_BINDING, VK_FORMAT_R32G32B32A32_SFLOAT, 0 });
			};

			bool noUV = false;

			for (size_t i = 0; i < program.uvSlots.size(); i++)
				if (sources[i].words)
					attributes.push_back({ program.uvSlots[i].location, VERTEX_BINDING, UV_SLOT_FORMATS[sources[i].words], (uint32_t)(sources[i].offset * sizeof(float)) });
				else
				{
					attributes.push_back({ program.uvSlots[i].location, NO_UV_BINDING, UV_SLOT_FORMATS[WordsPerUVLocation], 0 });
					noUV = true;
				};

			if (noUV)
				bindings.push_back({ NO_UV_BINDING, 0, VK_VERTEX_INPUT_RATE_VERTEX });

			if (program.hasInstance)
			{
				bindings.push_back({ INSTANCE_BINDING, INSTANCE_SIZE, VK_VERTEX_INPUT_RATE_INSTANCE });

				for (uint32_t column = 0; column < INSTANCE_COLUMNS; column++)
					attributes.push_back({ InstanceModelLocation + column, INSTANCE_BINDING, VK_FORMAT_R32G32B32A32_SFLOAT, column * INSTANCE_COLUMN_SIZE });

				attributes.push_back({ InstanceColorLocation, INSTANCE_BINDING, VK_FORMAT_R32G32B32A32_SFLOAT, INSTANCE_COLUMNS * INSTANCE_COLUMN_SIZE });
			};

			VkPipelineVertexInputStateCreateInfo input{ VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };

			if (!attributes.empty())
			{
				input.vertexBindingDescriptionCount = (uint32_t)bindings.size();
				input.pVertexBindingDescriptions = bindings.data();
				input.vertexAttributeDescriptionCount = (uint32_t)attributes.size();
				input.pVertexAttributeDescriptions = attributes.data();
			};

			VkPipelineInputAssemblyStateCreateInfo assembly{ VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
			assembly.topology = topology;

			VkPipelineViewportDepthClipControlCreateInfoEXT depthClip{ VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_DEPTH_CLIP_CONTROL_CREATE_INFO_EXT };
			depthClip.negativeOneToOne = VK_TRUE;

			VkPipelineViewportStateCreateInfo viewport{ VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
			viewport.pNext = &depthClip;
			viewport.viewportCount = 1;
			viewport.scissorCount = 1;

			// Vulkan winds faces in rows counted down, which turns GL's counter-clockwise
			// front faces clockwise unless the viewport is flipped to right GL's rows.
			VkPipelineRasterizationStateCreateInfo raster{ VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
			raster.polygonMode = VK_POLYGON_MODE_FILL;
			raster.cullMode = VK_CULL_MODE_NONE;
			raster.frontFace = flipped ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
			raster.depthBiasEnable = VK_TRUE;
			raster.lineWidth = 1.0f;

			VkPipelineMultisampleStateCreateInfo multisample{ VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
			multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

			VkPipelineDepthStencilStateCreateInfo depth{ VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
			depth.depthTestEnable = m_renderingDepth;
			depth.depthWriteEnable = m_renderingDepth;
			depth.depthCompareOp = VK_COMPARE_OP_LESS;

			VkPipelineColorBlendAttachmentState blendAttachment{ };
			blendAttachment.blendEnable = m_renderingFormat != DATA_TARGET_FORMAT;
			blendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
			blendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
			blendAttachment.colorBlendOp = VK_BLEND_OP_ADD;
			blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
			blendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
			blendAttachment.alphaBlendOp = VK_BLEND_OP_ADD;
			blendAttachment.colorWriteMask = m_colorWrite ? VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT : 0;

			const bool hasColor = m_renderingFormat != VK_FORMAT_UNDEFINED;

			VkPipelineColorBlendStateCreateInfo blend{ VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
			blend.attachmentCount = hasColor ? 1 : 0;
			blend.pAttachments = &blendAttachment;

			const VkDynamicState dynamics[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP, VK_DYNAMIC_STATE_CULL_MODE };

			VkPipelineDynamicStateCreateInfo dynamic{ VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
			dynamic.dynamicStateCount = (uint32_t)std::size(dynamics);
			dynamic.pDynamicStates = dynamics;

			VkPipelineRenderingCreateInfo rendering{ VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
			rendering.colorAttachmentCount = hasColor ? 1 : 0;
			rendering.pColorAttachmentFormats = &m_renderingFormat;
			rendering.depthAttachmentFormat = m_renderingDepth ? DEPTH_FORMAT : VK_FORMAT_UNDEFINED;

			VkGraphicsPipelineCreateInfo info{ VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
			info.pNext = &rendering;
			info.stageCount = (uint32_t)std::size(stages);
			info.pStages = stages;
			info.pVertexInputState = &input;
			info.pInputAssemblyState = &assembly;
			info.pViewportState = &viewport;
			info.pRasterizationState = &raster;
			info.pMultisampleState = &multisample;
			info.pDepthStencilState = &depth;
			info.pColorBlendState = &blend;
			info.pDynamicState = &dynamic;
			info.layout = program.layout;

			VkPipeline pipeline = VK_NULL_HANDLE;

			// Remembered either way, so a refused pipeline is reported once.
			if (!Succeeded(vkCreateGraphicsPipelines(m_device, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline), ("creating a pipeline for " + program.name).c_str()))
				pipeline = VK_NULL_HANDLE;

			program.pipelines.emplace(key, pipeline);

			return pipeline;
		};

		#pragma endregion

		#pragma region Uniforms

		// Takes what a program's stages bind and read into the program.
		void Describe(Program& program, const Glsl::Layout& layout)
		{
			program.blockSize = layout.blockSize;
			program.block.assign(layout.blockSize, 0);
			program.members.insert(layout.members.begin(), layout.members.end());

			for (const auto& [samplerName, sampler] : layout.samplers)
				program.samplers[samplerName] = { sampler.binding, sampler.shadow };

			for (const auto& [block, buffer] : layout.buffers)
				program.buffers[block] = { buffer.binding };

			for (const auto& [image, binding] : layout.images)
				program.images[image] = { binding.binding };

			for (const Glsl::Layout::Input& input : layout.inputs)
			{
				program.hasPosition |= input.location == POSITION_LOCATION;
				program.hasUV |= input.location == UV_LOCATION;
				program.hasNormal |= input.location == NORMAL_LOCATION;
				program.hasColor |= input.location == COLOR_LOCATION;
				program.hasInstance |= input.location >= InstanceModelLocation && input.location <= InstanceColorLocation;

				const std::optional<UVSlot> slot = ParseUVSlot(input.name);

				if (slot && input.location >= UVLayerLocation && input.location < InstanceModelLocation)
					program.uvSlots.push_back({ *slot, input.location });
			};
		};

		// Builds a program from its compiled stages, whose descriptors are for
		// stages.
		uint32_t AddProgram(const std::string& name, const Glsl::Program& compiled, VkShaderStageFlags stages)
		{
			if (!compiled.compiled)
				throw std::runtime_error("Shader compile error in " + name + ":\n" + compiled.log);

			Program program;
			program.name = name;
			program.stages = stages;

			Describe(program, Glsl::Reflect(name, compiled));

			for (const std::vector<uint32_t>& code : compiled.spirv)
			{
				VkShaderModuleCreateInfo info{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
				info.codeSize = code.size() * sizeof(uint32_t);
				info.pCode = code.data();
				vkCreateShaderModule(m_device, &info, nullptr, &program.modules.emplace_back());
			};

			std::vector<VkDescriptorSetLayoutBinding> bindings;

			if (program.blockSize)
				bindings.push_back({ Glsl::DEFAULT_BLOCK_BINDING, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, stages, nullptr });

			for (const auto& [samplerName, sampler] : program.samplers)
				bindings.push_back({ sampler.binding, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, stages, nullptr });

			for (const auto& [block, buffer] : program.buffers)
				bindings.push_back({ buffer.binding, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, stages, nullptr });

			for (const auto& [image, binding] : program.images)
				bindings.push_back({ binding.binding, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, stages, nullptr });

			VkDescriptorSetLayoutCreateInfo set{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
			set.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
			set.bindingCount = (uint32_t)bindings.size();
			set.pBindings = bindings.data();
			vkCreateDescriptorSetLayout(m_device, &set, nullptr, &program.setLayout);

			VkPipelineLayoutCreateInfo pipelineLayout{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
			pipelineLayout.setLayoutCount = 1;
			pipelineLayout.pSetLayouts = &program.setLayout;
			vkCreatePipelineLayout(m_device, &pipelineLayout, nullptr, &program.layout);

			if (stages == VK_SHADER_STAGE_COMPUTE_BIT)
			{
				VkComputePipelineCreateInfo info{ VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
				info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
				info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
				info.stage.module = program.modules.front();
				info.stage.pName = "main";
				info.layout = program.layout;

				if (!Succeeded(vkCreateComputePipelines(m_device, VK_NULL_HANDLE, 1, &info, nullptr, &program.computePipeline), ("creating a pipeline for " + name).c_str()))
					program.computePipeline = VK_NULL_HANDLE;
			};

			const uint32_t handle = m_nextHandle++;
			m_programs.emplace(handle, std::move(program));

			return handle;
		};

		// Whether every storage block and image the program has is set to a
		// buffer or storage texture that is still there.
		bool Ready(const Program& program) const
		{
			for (const auto& [block, buffer] : program.buffers)
				if (!m_buffers.contains(buffer.resource))
					return false;

			for (const auto& [name, image] : program.images)
			{
				const auto found = m_textures.find(image.resource);

				if (found == m_textures.end() || !found->second.storage)
					return false;
			};

			return true;
		};

		// Everything before against everything after, for what compute and
		// the buffer copies write.
		static void Barrier(VkCommandBuffer command)
		{
			VkMemoryBarrier barrier{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
			barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
			barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;

			vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
		};

		// Records commands into the frame, between its passes, or outside one
		// runs them at once.
		template<typename Commands>
		void Run(const Commands& commands)
		{
			if (!m_recording)
			{
				Immediately(commands);
				return;
			};

			EndRendering();
			commands(Command());
		};

		void DeliverReads()
		{
			std::vector<Read> reads = std::move(m_reads);
			m_reads.clear();

			for (const Read& read : reads)
			{
				const std::vector<uint8_t> data(read.mapped, read.mapped + read.size);

				DestroyBuffer(read.buffer, read.memory);
				read.handler(data);
			};
		};

		void Write(uint32_t handle, const char* name, const void* data, uint32_t size)
		{
			const auto found = m_programs.find(handle);

			if (found == m_programs.end())
				return;

			Program& program = found->second;
			const auto member = program.members.find(std::string_view(name));

			if (member != program.members.end())
				memcpy(program.block.data() + member->second.offset, data, std::min(size, member->second.size));
		};

		const Texture& SampledTexture(const Program::Sampler& sampler) const
		{
			const auto found = m_textures.find(sampler.texture);

			// A shadow sampler needs a depth texture behind it.
			if (found != m_textures.end() && found->second.Shadow() == sampler.shadow)
				return found->second;

			return m_textures.at(sampler.shadow ? m_fallbackDepth : m_fallbackColor);
		};

		#pragma endregion

		#pragma region Textures

		uint32_t Add(Texture&& texture)
		{
			const uint32_t handle = m_nextHandle++;
			m_textures.emplace(handle, std::move(texture));

			return handle;
		};

		#pragma endregion

		#pragma region Memory

		Allocation Allocate(VkDeviceSize size, VkDeviceSize alignment)
		{
			Frame& frame = m_frames[m_frameIndex];

			while (frame.chunkIndex < frame.chunks.size())
			{
				Chunk& chunk = frame.chunks[frame.chunkIndex];
				const VkDeviceSize offset = (chunk.used + alignment - 1) / alignment * alignment;

				if (offset + size <= chunk.size)
				{
					chunk.used = offset + size;
					return { chunk.buffer, offset, chunk.mapped + offset };
				};

				frame.chunkIndex++;
			};

			Chunk chunk;
			chunk.size = std::max(CHUNK_SIZE, size);

			void* mapped = nullptr;
			CreateBuffer(chunk.size, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, chunk.buffer, chunk.memory, &mapped);

			chunk.mapped = (uint8_t*)mapped;
			chunk.used = size;
			frame.chunks.push_back(chunk);
			frame.chunkIndex = frame.chunks.size() - 1;

			return { chunk.buffer, 0, chunk.mapped };
		};

		uint32_t MemoryType(uint32_t bits, VkMemoryPropertyFlags flags) const
		{
			VkPhysicalDeviceMemoryProperties properties;
			vkGetPhysicalDeviceMemoryProperties(m_physicalDevice, &properties);

			for (uint32_t i = 0; i < properties.memoryTypeCount; i++)
				if ((bits & (1u << i)) && (properties.memoryTypes[i].propertyFlags & flags) == flags)
					return i;

			return UINT32_MAX;
		};

		// Host visible and mapped unless properties says otherwise.
		bool CreateBuffer(
			VkDeviceSize size,
			VkBufferUsageFlags usage,
			VkBuffer& buffer,
			VkDeviceMemory& memory,
			void** mapped,
			VkMemoryPropertyFlags properties = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)
		{
			VkBufferCreateInfo info{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
			info.size = size;
			info.usage = usage;
			info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

			if (!Succeeded(vkCreateBuffer(m_device, &info, nullptr, &buffer), "creating a buffer"))
				return false;

			VkMemoryRequirements requirements;
			vkGetBufferMemoryRequirements(m_device, buffer, &requirements);

			VkMemoryAllocateInfo allocate{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
			allocate.allocationSize = requirements.size;
			allocate.memoryTypeIndex = MemoryType(requirements.memoryTypeBits, properties);

			if (!Succeeded(vkAllocateMemory(m_device, &allocate, nullptr, &memory), "allocating buffer memory"))
			{
				vkDestroyBuffer(m_device, buffer, nullptr);
				buffer = VK_NULL_HANDLE;
				return false;
			};

			vkBindBufferMemory(m_device, buffer, memory, 0);

			if (mapped)
				vkMapMemory(m_device, memory, 0, VK_WHOLE_SIZE, 0, mapped);

			return true;
		};

		void DestroyBuffer(VkBuffer buffer, VkDeviceMemory memory)
		{
			if (buffer)	vkDestroyBuffer(m_device, buffer, nullptr);
			if (memory)	vkFreeMemory(m_device, memory, nullptr);
		};

		#pragma endregion

		#pragma region Images

		VkImageView CreateView(VkImage image, VkFormat format, VkImageAspectFlags aspect)
		{
			VkImageViewCreateInfo info{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
			info.image = image;
			info.viewType = VK_IMAGE_VIEW_TYPE_2D;
			info.format = format;
			info.subresourceRange = { aspect, 0, 1, 0, 1 };

			VkImageView view = VK_NULL_HANDLE;
			vkCreateImageView(m_device, &info, nullptr, &view);

			return view;
		};

		bool CreateAttachment(Attachment& attachment, VkFormat format, int width, int height, VkImageUsageFlags usage, VkImageAspectFlags aspect)
		{
			VkImageCreateInfo info{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
			info.imageType = VK_IMAGE_TYPE_2D;
			info.format = format;
			info.extent = { (uint32_t)width, (uint32_t)height, 1 };
			info.mipLevels = 1;
			info.arrayLayers = 1;
			info.samples = VK_SAMPLE_COUNT_1_BIT;
			info.tiling = VK_IMAGE_TILING_OPTIMAL;
			info.usage = usage;
			info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
			info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

			if (vkCreateImage(m_device, &info, nullptr, &attachment.image) != VK_SUCCESS)
				return false;

			VkMemoryRequirements requirements;
			vkGetImageMemoryRequirements(m_device, attachment.image, &requirements);

			VkMemoryAllocateInfo allocate{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
			allocate.allocationSize = requirements.size;
			allocate.memoryTypeIndex = MemoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

			if (vkAllocateMemory(m_device, &allocate, nullptr, &attachment.memory) != VK_SUCCESS)
			{
				DestroyAttachment(attachment);
				return false;
			};

			vkBindImageMemory(m_device, attachment.image, attachment.memory, 0);

			attachment.view = CreateView(attachment.image, format, aspect);
			attachment.format = format;
			attachment.layout = VK_IMAGE_LAYOUT_UNDEFINED;

			return true;
		};

		void DestroyAttachment(Attachment& attachment)
		{
			if (attachment.view)	vkDestroyImageView(m_device, attachment.view, nullptr);
			if (attachment.image)	vkDestroyImage(m_device, attachment.image, nullptr);
			if (attachment.memory)	vkFreeMemory(m_device, attachment.memory, nullptr);

			attachment = Attachment{ };
		};

		// Compare filtering on a shadow sampler is a free 2x2 PCF.
		VkSampler CreateSampler(bool compare, VkFilter filter = VK_FILTER_LINEAR)
		{
			VkSamplerCreateInfo info{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
			info.magFilter = filter;
			info.minFilter = filter;
			info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
			info.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
			info.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
			info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
			info.compareEnable = compare;
			info.compareOp = VK_COMPARE_OP_LESS_OR_EQUAL;

			VkSampler sampler = VK_NULL_HANDLE;
			vkCreateSampler(m_device, &info, nullptr, &sampler);

			return sampler;
		};

		#pragma endregion

		#pragma region Destruction

		void DestroyTextureNow(Texture& texture)
		{
			if (texture.imgui && m_imgui)
				ImGui_ImplVulkan_RemoveTexture(texture.imgui);

			if (texture.sampler)
				vkDestroySampler(m_device, texture.sampler, nullptr);

			if (texture.borrowed)
				return;

			DestroyAttachment(texture.color);
			DestroyAttachment(texture.depth);
		};

		void DestroyProgram(Program& program)
		{
			for (auto& [key, pipeline] : program.pipelines)
				if (pipeline)
					vkDestroyPipeline(m_device, pipeline, nullptr);

			if (program.computePipeline)
				vkDestroyPipeline(m_device, program.computePipeline, nullptr);

			for (VkShaderModule module : program.modules)
				if (module)
					vkDestroyShaderModule(m_device, module, nullptr);

			vkDestroyPipelineLayout(m_device, program.layout, nullptr);
			vkDestroyDescriptorSetLayout(m_device, program.setLayout, nullptr);
		};

		#pragma endregion

		#pragma region Transfers

		// Copies texels in with the frame's commands, so nothing waits, or at once when no frame is being recorded.
		void Upload(Attachment& color, int width, int height, const float* texels)
		{
			const VkDeviceSize size = (VkDeviceSize)width * height * RGBA * sizeof(float);

			const auto record = [&color, width, height](VkCommandBuffer command, VkBuffer buffer, VkDeviceSize offset)
			{
				Transition(command, color.image, VK_IMAGE_ASPECT_COLOR_BIT, color.layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

				VkBufferImageCopy copy{ };
				copy.bufferOffset = offset;
				copy.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
				copy.imageExtent = { (uint32_t)width, (uint32_t)height, 1 };
				vkCmdCopyBufferToImage(command, buffer, color.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);

				Transition(command, color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
			};

			if (m_recording)
			{
				EndRendering();

				const Allocation staging = Allocate(size, TEXEL_ALIGNMENT);
				memcpy(staging.mapped, texels, size);

				record(Command(), staging.buffer, staging.offset);
			}
			else
			{
				VkBuffer staging = VK_NULL_HANDLE;
				VkDeviceMemory memory = VK_NULL_HANDLE;
				void* mapped = nullptr;

				if (!CreateBuffer(size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, staging, memory, &mapped))
					return;

				memcpy(mapped, texels, size);
				Immediately([&record, staging](VkCommandBuffer command) { record(command, staging, 0); });
				DestroyBuffer(staging, memory);
			};

			color.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		};

		static void BarrierBuffer(
			VkCommandBuffer command,
			VkBuffer buffer,
			VkPipelineStageFlags fromStage,
			VkAccessFlags fromAccess,
			VkPipelineStageFlags toStage,
			VkAccessFlags toAccess)
		{
			VkBufferMemoryBarrier barrier{ VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
			barrier.srcAccessMask = fromAccess;
			barrier.dstAccessMask = toAccess;
			barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barrier.buffer = buffer;
			barrier.size = VK_WHOLE_SIZE;

			vkCmdPipelineBarrier(command, fromStage, toStage, 0, 0, nullptr, 1, &barrier, 0, nullptr);
		};

		#pragma endregion

		#pragma region Kept Vertices

		// Moves vertices onto the GPU, first repeated for loops; left streamed if out of room. A pass writes them as storage.
		void Settle(Kept& kept)
		{
			kept.settles = false;

			const VkDeviceSize stride = FloatsPerVertex(kept.layout) * sizeof(float);
			const VkDeviceSize size = (kept.count + 1) * stride;

			VkBuffer staging = VK_NULL_HANDLE;
			VkDeviceMemory stagingMemory = VK_NULL_HANDLE;
			void* mapped = nullptr;

			if (!CreateBuffer(size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, staging, stagingMemory, &mapped))
				return;

			memcpy(mapped, kept.streamed.data(), kept.count * stride);
			memcpy((uint8_t*)mapped + kept.count * stride, kept.streamed.data(), stride);

			if (CreateBuffer(size, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
				kept.buffer, kept.memory, nullptr, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
			{
				Immediately([&kept, size, staging](VkCommandBuffer command)
				{
					const VkBufferCopy copy{ 0, 0, size };
					vkCmdCopyBuffer(command, staging, kept.buffer, 1, &copy);

					VkBufferMemoryBarrier copied{ VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
					copied.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
					copied.dstAccessMask = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
					copied.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
					copied.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
					copied.buffer = kept.buffer;
					copied.size = VK_WHOLE_SIZE;

					vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 1, &copied, 0, nullptr);
				});

				kept.streamed.clear();
				kept.streamed.shrink_to_fit();
			};

			DestroyBuffer(staging, stagingMemory);
		};

		// Lets go of what kept holds once the frames that may still draw it are done.
		void Release(Kept& kept)
		{
			if (kept.buffer)
				Defer([this, buffer = kept.buffer, memory = kept.memory]() { DestroyBuffer(buffer, memory); });

			kept.buffer = VK_NULL_HANDLE;
			kept.memory = VK_NULL_HANDLE;
			kept.streamed.clear();
		};

		#pragma endregion

		#pragma region Deferred Deletion

		// Destroys something once the frames that may still be using it are done.
		void Defer(std::function<void()> deletion)
		{
			m_frames[m_frameIndex].deletions.push_back(std::move(deletion));
		};

		void RunDeletions(Frame& frame)
		{
			for (std::function<void()>& deletion : frame.deletions)
				deletion();

			frame.deletions.clear();
		};

		#pragma endregion

		#pragma region Immediate Commands

		// Runs setup commands outside the frame and waits for them.
		template<typename Record>
		void Immediately(const Record& record)
		{
			VkCommandBufferAllocateInfo allocate{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
			allocate.commandPool = m_immediatePool;
			allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
			allocate.commandBufferCount = 1;

			VkCommandBuffer command = VK_NULL_HANDLE;
			vkAllocateCommandBuffers(m_device, &allocate, &command);

			VkCommandBufferBeginInfo begin{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
			begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
			vkBeginCommandBuffer(command, &begin);

			record(command);

			vkEndCommandBuffer(command);

			VkSubmitInfo submit{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
			submit.commandBufferCount = 1;
			submit.pCommandBuffers = &command;

			vkQueueSubmit(m_queue, 1, &submit, VK_NULL_HANDLE);
			vkQueueWaitIdle(m_queue);

			vkFreeCommandBuffers(m_device, m_immediatePool, 1, &command);
		};

		#pragma endregion

		#pragma region Readback

		Readback RecordReadback(VkCommandBuffer command)
		{
			Readback readback;
			readback.width = (int)m_swapExtent.width;
			readback.height = (int)m_swapExtent.height;

			const VkDeviceSize size = (VkDeviceSize)readback.width * readback.height * sizeof(uint32_t);
			void* mapped = nullptr;

			if (!CreateBuffer(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, readback.buffer, readback.memory, &mapped))
				return Readback{ };

			readback.mapped = (uint8_t*)mapped;

			VkImage image = m_swapImages[m_imageIndex];
			Transition(command, image, VK_IMAGE_ASPECT_COLOR_BIT, m_swapLayouts[m_imageIndex], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
			m_swapLayouts[m_imageIndex] = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;

			VkBufferImageCopy copy{ };
			copy.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
			copy.imageExtent = { m_swapExtent.width, m_swapExtent.height, 1 };
			vkCmdCopyImageToBuffer(command, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer, 1, &copy);

			return readback;
		};

		// In GL's order: red first, bottom row first.
		void DeliverReadback(Readback& readback)
		{
			constexpr int BYTES_PER_PIXEL = 3;
			enum { RED, GREEN, BLUE };

			const CaptureHandler handler = std::move(m_capture);
			m_capture = nullptr;

			std::vector<uint8_t> rgb((size_t)readback.width * readback.height * BYTES_PER_PIXEL);
			const bool bgra = m_swapFormat == VK_FORMAT_B8G8R8A8_UNORM;

			for (int y = 0; y < readback.height && readback.mapped; y++)
			{
				const uint8_t* from = readback.mapped + (size_t)(readback.height - 1 - y) * readback.width * sizeof(uint32_t);
				uint8_t* to = rgb.data() + (size_t)y * readback.width * BYTES_PER_PIXEL;

				for (int x = 0; x < readback.width; x++, from += sizeof(uint32_t), to += BYTES_PER_PIXEL)
				{
					to[RED] = from[bgra ? BLUE : RED];
					to[GREEN] = from[GREEN];
					to[BLUE] = from[bgra ? RED : BLUE];
				};
			};

			DestroyBuffer(readback.buffer, readback.memory);

			if (!readback.mapped)
				rgb.clear();

			handler(readback.mapped ? readback.width : 0, readback.mapped ? readback.height : 0, rgb);
		};

		#pragma endregion

		#pragma region State

		GLFWwindow* m_window = nullptr;

		VkInstance m_instance = VK_NULL_HANDLE;
		VkDebugUtilsMessengerEXT m_messenger = VK_NULL_HANDLE;
		VkSurfaceKHR m_surface = VK_NULL_HANDLE;
		VkPhysicalDevice m_physicalDevice = VK_NULL_HANDLE;
		VkDevice m_device = VK_NULL_HANDLE;
		uint32_t m_queueFamily = 0;
		VkQueue m_queue = VK_NULL_HANDLE;

		PFN_vkCmdPushDescriptorSetKHR m_pushDescriptorSet = nullptr;
		PFN_vkCmdBeginRendering m_beginRendering = nullptr;
		PFN_vkCmdEndRendering m_endRendering = nullptr;

		VkDeviceSize m_uniformAlignment = 1;
		int m_maxTextureSize = 0;

		VkSwapchainKHR m_swapchain = VK_NULL_HANDLE;
		VkFormat m_swapFormat = VK_FORMAT_UNDEFINED;
		VkExtent2D m_swapExtent = { 0, 0 };
		uint32_t m_minImageCount = 0;
		std::vector<VkImage> m_swapImages;
		std::vector<VkImageView> m_swapViews;
		std::vector<VkImageLayout> m_swapLayouts;
		std::vector<VkSemaphore> m_rendered;
		Attachment m_windowDepth;
		bool m_swapchainDirty = false;

		std::array<Frame, FRAMES_IN_FLIGHT> m_frames;
		uint32_t m_frameIndex = 0;
		uint32_t m_imageIndex = 0;
		VkCommandPool m_immediatePool = VK_NULL_HANDLE;

		bool m_recording = false;
		bool m_haveImage = false;
		Pending m_windowPending;

		// What is being drawn into, the window at the bottom.
		std::vector<uint32_t> m_stack = { WINDOW };

		bool m_rendering = false;
		uint32_t m_renderingTarget = WINDOW;
		bool m_renderingDepth = false;
		VkFormat m_renderingFormat = VK_FORMAT_UNDEFINED;
		VkPipeline m_boundPipeline = VK_NULL_HANDLE;

		std::vector<VkWriteDescriptorSet> m_writes;
		std::vector<VkDescriptorImageInfo> m_images;
		std::vector<VkDescriptorBufferInfo> m_bufferInfos;

		float m_biasSlope = 0.0f;
		float m_biasConstant = 0.0f;
		float m_biasClamp = 0.0f;
		bool m_biasClamps = false;
		bool m_colorWrite = true;
		VkCompareOp m_depthCompare = VK_COMPARE_OP_LESS;
		VkCullModeFlags m_cullMode = VK_CULL_MODE_NONE;

		CaptureHandler m_capture;

		VkDescriptorPool m_imguiPool = VK_NULL_HANDLE;
		bool m_imgui = false;

		uint32_t m_nextHandle = 1;
		std::unordered_map<uint32_t, Program> m_programs;

		// What a pixelated program samples its colour textures through.
		VkSampler m_nearestSampler = VK_NULL_HANDLE;
		std::unordered_map<uint32_t, Texture> m_textures;
		std::unordered_map<uint32_t, Kept> m_kept;
		std::unordered_map<uint32_t, StorageBuffer> m_buffers;
		std::vector<Read> m_reads;
		uint32_t m_nextKept = 1;
		unsigned long long m_framesBegun = 0;
		uint32_t m_fallbackColor = 0;
		uint32_t m_fallbackDepth = 0;

		#pragma endregion
	};

	#pragma region Factory

	std::unique_ptr<Renderer> CreateVulkanRenderer()
	{
		return std::make_unique<VulkanRenderer>();
	};

	#pragma endregion
};

#endif
