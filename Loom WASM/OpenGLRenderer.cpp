#include "Renderer.h"

#include "Engine.h"
#include "GlslCompiler.h"
#include "Input.h"
#include "OpenGL.h"
#include "Profiler.h"
#include "RenderMath.h"

#include "imgui.h"
#include "imgui_impl_glfw.h"
#include "imgui_impl_opengl3.h"

#include "glm/gtc/type_ptr.hpp"

#include <algorithm>
#include <array>
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>


namespace Loom
{
	namespace
	{
		constexpr int LOG_SIZE = 512;

		// A UV layer slot a program's vertex stage reads, and where.
		struct UVBinding
		{
			UVSlot slot;
			GLuint location = 0;
		};

		// Where the program reads the UV layer slots its vertex stage uses.
		std::vector<UVBinding> UVSlotsOf(GLuint program)
		{
			GLint attributes = 0;
			GLint longest = 0;
			glGetProgramiv(program, GL_ACTIVE_ATTRIBUTES, &attributes);
			glGetProgramiv(program, GL_ACTIVE_ATTRIBUTE_MAX_LENGTH, &longest);

			std::vector<UVBinding> slots;
			std::vector<GLchar> name((size_t)longest);

			for (GLint i = 0; i < attributes; i++)
			{
				GLsizei length = 0;
				GLint size = 0;
				GLenum type = 0;
				glGetActiveAttrib(program, (GLuint)i, longest, &length, &size, &type, name.data());

				const std::string attribute(name.data(), (size_t)length);

				const std::optional<UVSlot> slot = ParseUVSlot(attribute);
				const GLint location = slot ? glGetAttribLocation(program, attribute.c_str()) : -1;

				if (location >= (GLint)Renderer::UVLayerLocation && location < (GLint)Renderer::InstanceModelLocation)
					slots.push_back({ *slot, (GLuint)location });
			};

			return slots;
		};

#ifdef __EMSCRIPTEN__
		// GLSL ES gives a fragment shader no default float precision. Desktop
		// GLSL does, so a shader written in the editor would otherwise only
		// compile there.
		const char* const VERSION = "#version 300 es\nprecision highp float;\n";
#else
		// Storage blocks lay out as they do under Vulkan, and #line
		// keeps the compiler's line numbers where they were without it.
		const char* const VERSION = "#version 460 core\nlayout(std430) buffer;\n#line 2\n";
#endif

		// Clamped and compared: linear filtering on a compared texture is a free 2x2 PCF.
		void SetShadowSampling()
		{
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
		};

		void SetNearestSampling(GLuint sampler)
		{
			glSamplerParameteri(sampler, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
			glSamplerParameteri(sampler, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
			glSamplerParameteri(sampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
			glSamplerParameteri(sampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		};

		// WebGL2 leaves a filtered depth texture incomplete.
		void SetDepthSampling()
		{
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		};

		void SetColorSampling()
		{
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		};

		GLuint CompileStage(GLenum stage, const char* stageName, const std::string& source)
		{
			const char* text = source.c_str();

			GLuint shader = glCreateShader(stage);
			glShaderSource(shader, 1, &text, nullptr);
			glCompileShader(shader);

			GLint success = 0;
			glGetShaderiv(shader, GL_COMPILE_STATUS, &success);

			if (!success)
			{
				char log[LOG_SIZE];
				glGetShaderInfoLog(shader, LOG_SIZE, nullptr, log);
				glDeleteShader(shader);
				throw std::runtime_error(std::string("Shader compile error in ") + stageName + ":\n" + log);
			};

			return shader;
		};

#ifdef __EMSCRIPTEN__
		void ResizeCanvas()
		{
			int width, height;

			emscripten_get_canvas_element_size("#canvas", &width, &height);
			glfwSetWindowSize(Engine::window, width, height);

			Input::OnResize(width, height);

			glViewport(0, 0, width, height);
		};

		void WatchCanvas()
		{
			emscripten_set_resize_callback(
				EMSCRIPTEN_EVENT_TARGET_WINDOW,
				nullptr,
				EM_TRUE,
				[](int, const EmscriptenUiEvent*, void*) -> EM_BOOL
				{
					ResizeCanvas();
					return EM_TRUE;
				});
		};
#endif
	};

	struct OpenGLRenderer final : Renderer
	{
		#pragma region Lifetime

		OpenGLRenderer()
		{
#if defined(__EMSCRIPTEN__)
			m_glslVersion = "#version 300 es";
			glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
			glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 0);
			glfwWindowHint(GLFW_CLIENT_API, GLFW_OPENGL_ES_API);
#else
			m_glslVersion = "#version 130";
			glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
			glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 0);
#endif
		};

		~OpenGLRenderer() override
		{
			if (m_vbo)
				glDeleteBuffers(1, &m_vbo);

			if (m_instances)
				glDeleteBuffers(1, &m_instances);

			if (m_noNormal)
				glDeleteBuffers(1, &m_noNormal);

			if (m_noColor)
				glDeleteBuffers(1, &m_noColor);

			if (m_noUV)
				glDeleteBuffers(1, &m_noUV);

			for (const auto& [handle, kept] : m_kept)
				DeleteKeptBuffers(kept);

			if (m_passVao)
				glDeleteVertexArrays(1, &m_passVao);

			for (const auto& [buffer, size] : m_buffers)
				glDeleteBuffers(1, &buffer);

			for (const Read& read : m_reads)
				glDeleteBuffers(1, &read.staging);

			if (m_nearest)
				glDeleteSamplers(1, &m_nearest);

#ifndef __EMSCRIPTEN__
			if (m_vao)
				glDeleteVertexArrays(1, &m_vao);
#endif

			for (const auto& [texture, target] : m_targets)
				DeleteTarget(target);
		};

		Backend GetBackend() const override
		{
			return Backend::OpenGL;
		};

		#pragma endregion

		#pragma region Window

		bool Attach(GLFWwindow* window) override
		{
			m_window = window;
			glfwMakeContextCurrent(window);

#ifndef __EMSCRIPTEN__
			glewExperimental = true;

			if (glewInit())
			{
				std::cerr << "OpenGL: GLEW could not start" << std::endl;
				return false;
			};

			m_biasClamps = GLEW_VERSION_4_6 || GLEW_ARB_polygon_offset_clamp || GLEW_EXT_polygon_offset_clamp;

			glfwSwapInterval(Engine::vsync ? 1 : 0);

			glfwSetFramebufferSizeCallback(
				window,
				[](GLFWwindow*, int width, int height)
				{
					glViewport(0, 0, width, height);
				});
#else
			m_biasClamps = emscripten_webgl_enable_EXT_polygon_offset_clamp(emscripten_webgl_get_current_context());

			WatchCanvas();
#endif

			glEnable(GL_DEPTH_TEST);
			glEnable(GL_BLEND);
			glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

#if !defined(__EMSCRIPTEN__) && !defined(NDEBUG)
			glEnable(GL_DEBUG_OUTPUT);
			glDebugMessageCallback(
				[](GLenum, GLenum type, GLuint, GLenum severity, GLsizei, const GLchar* message, const void*)
				{
					// Notifications and performance warnings are noise that drowns out real messages.
					if (severity == GL_DEBUG_SEVERITY_NOTIFICATION || type == GL_DEBUG_TYPE_PERFORMANCE)
						return;

					std::cerr << "OpenGL Debug: " << message << std::endl;
				},
				nullptr);
#endif

			const GLenum error = glGetError();

			if (error != GL_NO_ERROR)
			{
				std::cerr << "OpenGL error: " << error << std::endl;
				return false;
			};

			glGenBuffers(1, &m_vbo);
			glGenBuffers(1, &m_instances);

			constexpr float NO_NORMAL[3] = { };
			glGenBuffers(1, &m_noNormal);
			glBindBuffer(GL_ARRAY_BUFFER, m_noNormal);
			glBufferData(GL_ARRAY_BUFFER, sizeof(NO_NORMAL), NO_NORMAL, GL_STATIC_DRAW);

			constexpr float NO_COLOR[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
			glGenBuffers(1, &m_noColor);
			glBindBuffer(GL_ARRAY_BUFFER, m_noColor);
			glBufferData(GL_ARRAY_BUFFER, sizeof(NO_COLOR), NO_COLOR, GL_STATIC_DRAW);

			constexpr GLuint NO_UV[WordsPerUVLocation] = { };
			glGenBuffers(1, &m_noUV);
			glBindBuffer(GL_ARRAY_BUFFER, m_noUV);
			glBufferData(GL_ARRAY_BUFFER, sizeof(NO_UV), NO_UV, GL_STATIC_DRAW);
			glBindBuffer(GL_ARRAY_BUFFER, 0);

			glGenSamplers(1, &m_nearest);
			SetNearestSampling(m_nearest);

#ifndef __EMSCRIPTEN__
			glGenVertexArrays(1, &m_vao);
			glBindVertexArray(m_vao);

			m_compute = GLEW_VERSION_4_3;
#endif

			return true;
		};

		#pragma endregion

		#pragma region ImGui

		void InitImGui(GLFWwindow* window) override
		{
#ifdef __EMSCRIPTEN__
			// Emscripten: avoid double-callback wiring
			ImGui_ImplGlfw_InitForOpenGL(window, false);
			ImGui_ImplGlfw_InstallEmscriptenCallbacks(window, "#canvas");

			// ImGui's handlers size the window in CSS pixels, off the canvas's device pixels.
			emscripten_set_resize_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, nullptr, EM_TRUE, nullptr);
			emscripten_set_fullscreenchange_callback(EMSCRIPTEN_EVENT_TARGET_DOCUMENT, nullptr, EM_TRUE, nullptr);
			WatchCanvas();
			ResizeCanvas();

			// Make canvas focusable + stop browser stealing input
			emscripten_run_script(R"JS(
			(function(){
				var c = Module['canvas'];
				if (!c) return;
				c.tabIndex = 0;
				c.style.outline = 'none';
				c.style.touchAction = 'none';
				if (!(window.frameElement && window.frameElement.inert)) c.focus();
				c.addEventListener('click', () => c.focus());
				c.addEventListener('contextmenu', e => e.preventDefault());
				c.addEventListener('wheel', e => e.preventDefault(), { passive: false });
			})();
		)JS");
#else
			ImGui_ImplGlfw_InitForOpenGL(window, true);
#endif

			ImGui_ImplOpenGL3_Init(m_glslVersion);
		};

		void ShutdownImGui() override
		{
			ImGui_ImplOpenGL3_Shutdown();
			ImGui_ImplGlfw_Shutdown();
		};

		void NewImGuiFrame() override
		{
			ImGui_ImplOpenGL3_NewFrame();
			ImGui_ImplGlfw_NewFrame();
		};

		void RenderImGui(ImDrawData* drawData) override
		{
			ImGui_ImplOpenGL3_RenderDrawData(drawData);
		};

		void RenderImGuiWindows() override
		{
			GLFWwindow* context = glfwGetCurrentContext();
			ImGui::UpdatePlatformWindows();
			ImGui::RenderPlatformWindowsDefault();

			// Each window draws on a context of its own, so each is finished for a held frame, as in EndFrame.
			if (Engine::IsPolling())
				for (ImGuiViewport* viewport : ImGui::GetPlatformIO().Viewports)
					if (viewport != ImGui::GetMainViewport() && viewport->PlatformHandle != nullptr)
					{
						glfwMakeContextCurrent((GLFWwindow*)viewport->PlatformHandle);
						glFinish();
					};

			glfwMakeContextCurrent(context);
		};

		#pragma endregion

		#pragma region Frames

		void BeginFrame() override
		{ };

		void EndFrame() override
		{
			DeliverReads();

			if (m_capture)
			{
				ReadBack(m_capture);
				m_capture = nullptr;
			};

			{
				LOOM_STAGE("glFlush");
				glFlush();
			};

			LOOM_STAGE("glfwSwapBuffers");
			glfwSwapBuffers(m_window);

			// A frame the OS holds for a new window size has to reach the screen before it is next composed.
			if (Engine::IsPolling())
				glFinish();
		};

		void Capture(const CaptureHandler& handler) override
		{
			m_capture = handler;
		};

		void ReadBack(const CaptureHandler& handler)
		{
			constexpr int BYTES_PER_PIXEL = 3;

			int width = 0;
			int height = 0;
			glfwGetFramebufferSize(m_window, &width, &height);

			std::vector<uint8_t> pixels((size_t)width * height * BYTES_PER_PIXEL);

			if (!pixels.empty())
			{
				glPixelStorei(GL_PACK_ALIGNMENT, 1);
				glReadBuffer(GL_BACK);
				glReadPixels(0, 0, width, height, GL_RGB, GL_UNSIGNED_BYTE, pixels.data());
			};

			handler(width, height, pixels);
		};

		#pragma endregion

		#pragma region Programs

		uint32_t CreateProgram(const std::string& name, const std::string& vertex, const std::string& fragment) override
		{
			const GLuint vertexShader = CompileStage(GL_VERTEX_SHADER, "VERTEX", VERSION + vertex);
			GLuint fragmentShader = 0;

			try
			{
				fragmentShader = CompileStage(GL_FRAGMENT_SHADER, "FRAGMENT", VERSION + fragment);
			}
			catch (...)
			{
				glDeleteShader(vertexShader);
				throw;
			};

			const GLuint program = Link(name, { vertexShader, fragmentShader });

#ifndef __EMSCRIPTEN__
			// GL lets a vertex stage write a storage block, which Vulkan does not,
			// so a program with any is held to the same rules as elsewhere.
			GLint blocks = 0;

			if (m_compute)
				glGetProgramInterfaceiv(program, GL_SHADER_STORAGE_BLOCK, GL_ACTIVE_RESOURCES, &blocks);

			if (blocks)
			{
				try
				{
					AssignStorage(program, Validate(name, Glsl::Compile(vertex, fragment)));
				}
				catch (...)
				{
					glDeleteProgram(program);
					throw;
				};
			};
#endif

			m_programs[program].uvSlots = UVSlotsOf(program);

			return program;
		};

		bool SupportsCompute() const override
		{
			return m_compute;
		};

		uint32_t CreateComputeProgram(const std::string& name, const std::string& compute) override
		{
#ifdef __EMSCRIPTEN__
			throw std::runtime_error("Shader compile error in " + name + ":\nWebGL2 has no compute shaders");
#else
			if (!m_compute)
				throw std::runtime_error("Shader compile error in " + name + ":\nOpenGL " + (const char*)glGetString(GL_VERSION) + " has no compute shaders");

			const Glsl::Layout layout = Validate(name, Glsl::CompileCompute(compute));
			const GLuint program = Link(name, { CompileStage(GL_COMPUTE_SHADER, "COMPUTE", VERSION + compute) });

			AssignStorage(program, layout);
			m_programs[program].compute = true;

			return program;
#endif
		};

		void Dispatch(uint32_t program, uint32_t x, uint32_t y, uint32_t z) override
		{
#ifndef __EMSCRIPTEN__
			glUseProgram(program);
			BindTextures(program);

			if (!BindStorage(program, true))
				return;

			glDispatchCompute(x, y, z);
			glMemoryBarrier(GL_ALL_BARRIER_BITS);
#endif
		};

		uint32_t CreateBuffer(size_t size) override
		{
			GLuint buffer = 0;
#ifndef __EMSCRIPTEN__
			if (!size)
				return 0;

			glGenBuffers(1, &buffer);
			glBindBuffer(GL_COPY_WRITE_BUFFER, buffer);
			glBufferData(GL_COPY_WRITE_BUFFER, size, nullptr, GL_DYNAMIC_DRAW);
			glClearBufferData(GL_COPY_WRITE_BUFFER, GL_R8, GL_RED, GL_UNSIGNED_BYTE, nullptr);
			glBindBuffer(GL_COPY_WRITE_BUFFER, 0);

			m_buffers[buffer] = size;
#endif
			return buffer;
		};

		void SetBufferData(uint32_t buffer, const void* data, size_t size, size_t offset) override
		{
			if (!m_buffers.contains(buffer))
				return;

			glBindBuffer(GL_COPY_WRITE_BUFFER, buffer);
			glBufferSubData(GL_COPY_WRITE_BUFFER, offset, size, data);
			glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
		};

		void ReadBuffer(uint32_t buffer, const BufferHandler& handler) override
		{
			const auto found = m_buffers.find(buffer);

			if (found == m_buffers.end())
				return;

			Read read{ 0, found->second, handler };
			glGenBuffers(1, &read.staging);

			glBindBuffer(GL_COPY_READ_BUFFER, buffer);
			glBindBuffer(GL_COPY_WRITE_BUFFER, read.staging);
			glBufferData(GL_COPY_WRITE_BUFFER, read.size, nullptr, GL_STREAM_READ);
			glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, 0, 0, read.size);
			glBindBuffer(GL_COPY_READ_BUFFER, 0);
			glBindBuffer(GL_COPY_WRITE_BUFFER, 0);

			m_reads.push_back(std::move(read));
		};

		std::vector<uint8_t> ReadBufferNow(uint32_t buffer) override
		{
			std::vector<uint8_t> data;
#ifndef __EMSCRIPTEN__
			const auto found = m_buffers.find(buffer);

			if (found == m_buffers.end())
				return data;

			data.resize(found->second);

			glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT | GL_SHADER_STORAGE_BARRIER_BIT);
			glBindBuffer(GL_COPY_READ_BUFFER, buffer);
			glGetBufferSubData(GL_COPY_READ_BUFFER, 0, (GLsizeiptr)data.size(), data.data());
			glBindBuffer(GL_COPY_READ_BUFFER, 0);
#endif
			return data;
		};

		void DestroyBuffer(uint32_t buffer) override
		{
			if (!m_buffers.erase(buffer))
				return;

			for (auto& [program, state] : m_programs)
				std::replace(state.buffers.begin(), state.buffers.end(), (GLuint)buffer, 0u);

			glDeleteBuffers(1, &buffer);
		};

		void SetBuffer(uint32_t program, const char* block, uint32_t buffer) override
		{
			Program& state = m_programs[program];
			const auto found = state.slots.find(std::string_view(block));

			if (found != state.slots.end())
				state.buffers[found->second] = buffer;
		};

		uint32_t CreateStorageTexture(int width, int height) override
		{
			GLuint texture = 0;
#ifndef __EMSCRIPTEN__
			const GLuint bound = BoundTexture();

			glGenTextures(1, &texture);
			glBindTexture(GL_TEXTURE_2D, texture);
			glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, width, height);

			// Zeroed, as every backend's start.
			const std::vector<uint8_t> zeros((size_t)width * height * sizeof(uint32_t));
			glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, zeros.data());

			SetColorSampling();
			glBindTexture(GL_TEXTURE_2D, bound);

			m_storage.insert(texture);
#endif
			return texture;
		};

		void SetImage(uint32_t program, const char* name, uint32_t texture) override
		{
			Program& state = m_programs[program];
			const auto found = state.imageUnits.find(std::string_view(name));

			if (found != state.imageUnits.end())
				state.images[found->second] = texture;
		};

		void DeleteProgram(uint32_t program) override
		{
			// A bound program outlives glDeleteProgram, and a restored binding would name it.
			GLint current = 0;
			glGetIntegerv(GL_CURRENT_PROGRAM, &current);

			if ((GLuint)current == program)
				glUseProgram(0);

			m_programs.erase(program);
			m_pixelated.erase(program);
			glDeleteProgram(program);
		};

		#pragma endregion

		#pragma region Uniforms

		void SetUniform(uint32_t program, const char* name, float value) override
		{
			glUseProgram(program);
			glUniform1f(Location(program, name), value);
		};

		void SetUniform(uint32_t program, const char* name, const glm::vec3& value) override
		{
			glUseProgram(program);
			glUniform3fv(Location(program, name), 1, glm::value_ptr(value));
		};

		void SetUniform(uint32_t program, const char* name, const glm::vec4& value) override
		{
			glUseProgram(program);
			glUniform4fv(Location(program, name), 1, glm::value_ptr(value));
		};

		void SetUniform(uint32_t program, const char* name, const glm::mat4& value) override
		{
			glUseProgram(program);
			glUniformMatrix4fv(Location(program, name), 1, GL_FALSE, glm::value_ptr(value));
		};

		void SetUniforms(uint32_t program, const char* name, const glm::mat4* values, size_t count) override
		{
			glUseProgram(program);
			glUniformMatrix4fv(Location(program, name), (GLsizei)count, GL_FALSE, glm::value_ptr(*values));
		};

		void SetUniform(uint32_t program, const char* name, UniformType type, const void* components) override
		{
			glUseProgram(program);

			const GLint location = Location(program, name);
			const GLfloat* floats = (const GLfloat*)components;
			const GLint* ints = (const GLint*)components;
			const GLuint* uints = (const GLuint*)components;

			switch (type)
			{
			case UniformType::Float:	glUniform1fv(location, 1, floats);	break;
			case UniformType::Vec2:		glUniform2fv(location, 1, floats);	break;
			case UniformType::Vec3:		glUniform3fv(location, 1, floats);	break;
			case UniformType::Vec4:		glUniform4fv(location, 1, floats);	break;
			case UniformType::Int:
			case UniformType::Bool:		glUniform1iv(location, 1, ints);	break;
			case UniformType::IVec2:
			case UniformType::BVec2:	glUniform2iv(location, 1, ints);	break;
			case UniformType::IVec3:
			case UniformType::BVec3:	glUniform3iv(location, 1, ints);	break;
			case UniformType::IVec4:
			case UniformType::BVec4:	glUniform4iv(location, 1, ints);	break;
			case UniformType::UInt:		glUniform1uiv(location, 1, uints);	break;
			case UniformType::UVec2:	glUniform2uiv(location, 1, uints);	break;
			case UniformType::UVec3:	glUniform3uiv(location, 1, uints);	break;
			case UniformType::UVec4:	glUniform4uiv(location, 1, uints);	break;
			case UniformType::Mat2:		glUniformMatrix2fv(location, 1, GL_FALSE, floats);		break;
			case UniformType::Mat2x3:	glUniformMatrix2x3fv(location, 1, GL_FALSE, floats);	break;
			case UniformType::Mat2x4:	glUniformMatrix2x4fv(location, 1, GL_FALSE, floats);	break;
			case UniformType::Mat3x2:	glUniformMatrix3x2fv(location, 1, GL_FALSE, floats);	break;
			case UniformType::Mat3:		glUniformMatrix3fv(location, 1, GL_FALSE, floats);		break;
			case UniformType::Mat3x4:	glUniformMatrix3x4fv(location, 1, GL_FALSE, floats);	break;
			case UniformType::Mat4x2:	glUniformMatrix4x2fv(location, 1, GL_FALSE, floats);	break;
			case UniformType::Mat4x3:	glUniformMatrix4x3fv(location, 1, GL_FALSE, floats);	break;
			case UniformType::Mat4:		glUniformMatrix4fv(location, 1, GL_FALSE, floats);		break;
			case UniformType::Sampler2D:	break;
			};
		};

		void SetTexture(uint32_t program, const char* name, uint32_t texture) override
		{
			// Each sampler gets its own unit, in the order first set.
			Program& state = m_programs[program];
			auto found = state.units.find(std::string_view(name));

			if (found == state.units.end())
			{
				found = state.units.emplace(name, (GLint)state.textures.size()).first;
				state.textures.push_back(0);

				glUseProgram(program);
				glUniform1i(Location(program, name), found->second);
			};

			state.textures[found->second] = texture;
		};

		// Where the program's uniform is, asked of GL once.
		GLint Location(uint32_t program, const char* name)
		{
			Locations& locations = m_programs[program].locations;
			auto found = locations.find(std::string_view(name));

			if (found == locations.end())
				found = locations.emplace(name, glGetUniformLocation(program, name)).first;

			return found->second;
		};

		// Units are shared by every program, where Vulkan hands each draw its own.
		void BindTextures(uint32_t program)
		{
			const auto found = m_programs.find(program);

			if (found == m_programs.end())
				return;

			const std::vector<GLuint>& textures = found->second.textures;
			const bool pixelated = m_pixelated.contains(program);

			for (GLint unit = 0; unit < (GLint)textures.size(); unit++)
			{
				glActiveTexture(GL_TEXTURE0 + unit);
				glBindTexture(GL_TEXTURE_2D, textures[unit]);

				// A sampler object overrides a shadow map's comparison, so shadow maps keep their own.
				const auto target = m_targets.find(textures[unit]);
				const bool shadow = target != m_targets.end() && target->second.compare;
				glBindSampler(unit, pixelated && !shadow ? m_nearest : 0);
			};

			glActiveTexture(GL_TEXTURE0);
		};

		// Gives each of the program's storage blocks a binding point and each
		// image a unit, in the order the layout names them.
		void AssignStorage(GLuint program, const Glsl::Layout& layout)
		{
#ifndef __EMSCRIPTEN__
			Program& state = m_programs[program];

			for (const auto& [block, binding] : layout.buffers)
			{
				const GLuint slot = (GLuint)state.buffers.size();

				state.slots.emplace(block, (GLint)slot);
				state.buffers.push_back(0);
				glShaderStorageBlockBinding(program, glGetProgramResourceIndex(program, GL_SHADER_STORAGE_BLOCK, block.c_str()), slot);
			};

			glUseProgram(program);

			for (const auto& [image, binding] : layout.images)
			{
				const GLint unit = (GLint)state.images.size();

				state.imageUnits.emplace(image, unit);
				state.images.push_back(0);
				glUniform1i(Location(program, image.c_str()), unit);
			};
#endif
		};

		// Whether the program is the kind asked for and has all its storage,
		// which it is then bound to. False skips the draw or dispatch.
		bool BindStorage(uint32_t program, bool compute = false)
		{
#ifndef __EMSCRIPTEN__
			const auto found = m_programs.find(program);

			if (found == m_programs.end())
				return !compute;

			const Program& state = found->second;

			if (state.compute != compute
				|| std::find(state.buffers.begin(), state.buffers.end(), 0u) != state.buffers.end()
				|| !std::all_of(state.images.begin(), state.images.end(), [this](GLuint image) { return m_storage.contains(image); }))
				return false;

			for (GLuint slot = 0; slot < (GLuint)state.buffers.size(); slot++)
				glBindBufferBase(GL_SHADER_STORAGE_BUFFER, slot, state.buffers[slot]);

			for (GLuint unit = 0; unit < (GLuint)state.images.size(); unit++)
				glBindImageTexture(unit, state.images[unit], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA8);
#endif
			return true;
		};

		#pragma endregion

		#pragma region Drawing

		void Draw(uint32_t program, uint32_t primitive, const float* vertices, size_t count, uint32_t usage, VertexFormat format) override
		{
			if (!vertices)
			{
				constexpr GLuint VERTEX_LOCATIONS = 3;

				glUseProgram(program);
				BindTextures(program);

				if (!BindStorage(program))
					return;

				for (GLuint location = 0; location < VERTEX_LOCATIONS; location++)
					glDisableVertexAttribArray(location);

				glDrawArrays(primitive, 0, (GLsizei)count);
				return;
			};

			glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
			glBufferData(GL_ARRAY_BUFFER, count * FloatsPerVertex(format) * sizeof(float), vertices, usage);

			DrawBuffer(program, primitive, m_vbo, count, format);
		};

		uint32_t CreateVertices() override
		{
			GLuint buffer = 0;
			glGenBuffers(1, &buffer);

			m_kept[buffer] = { };
			m_kept[buffer].buffer = buffer;

			return buffer;
		};

		void SetVertices(uint32_t vertices, const float* data, size_t count, uint32_t usage, const VertexLayout& layout) override
		{
			const auto found = m_kept.find(vertices);

			if (found == m_kept.end())
				return;

			found->second.count = count;
			found->second.layout = layout;

			glBindBuffer(GL_ARRAY_BUFFER, found->second.buffer);
			glBufferData(GL_ARRAY_BUFFER, count * FloatsPerVertex(layout) * sizeof(float), data, usage);
			glBindBuffer(GL_ARRAY_BUFFER, 0);
		};

		void DrawVertices(uint32_t program, uint32_t primitive, uint32_t vertices) override
		{
			const auto found = m_kept.find(vertices);

			if (found != m_kept.end())
				DrawBuffer(program, primitive, found->second.buffer, found->second.count, found->second.layout);
		};

		void DrawInstances(uint32_t program, uint32_t primitive, uint32_t vertices, const float* instances, size_t count) override
		{
			const auto found = m_kept.find(vertices);

			if (found != m_kept.end())
				DrawBuffer(program, primitive, found->second.buffer, found->second.count, found->second.layout, instances, count);
		};

		void DestroyVertices(uint32_t vertices) override
		{
			const auto found = m_kept.find(vertices);

			if (found == m_kept.end())
				return;

			DeleteKeptBuffers(found->second);
			m_kept.erase(found);
		};

		// From buffer, once or once per instance.
		void DrawBuffer(uint32_t program, uint32_t primitive, GLuint buffer, size_t count, const VertexLayout& layout, const float* instances = nullptr, size_t instanceCount = 0)
		{
			constexpr GLint POSITION_COMPONENTS = 3;
			constexpr GLint UV_COMPONENTS = 2;
			constexpr GLint NORMAL_COMPONENTS = 3;
			constexpr GLint COLOR_COMPONENTS = 4;
			constexpr GLuint POSITION_LOCATION = 0;
			constexpr GLuint UV_LOCATION = 1;
			constexpr GLuint NORMAL_LOCATION = 2;
			constexpr GLuint COLOR_LOCATION = 3;

			// A divisor no instance count reaches reads the first value throughout.
			constexpr GLuint PER_VERTEX = 0;
			constexpr GLuint PER_DRAW = std::numeric_limits<GLuint>::max();

			const VertexFormat format = layout.format;
			const GLsizei stride = (GLsizei)(FloatsPerVertex(layout) * sizeof(float));

			glUseProgram(program);
			BindTextures(program);

			if (!BindStorage(program))
				return;

			glBindBuffer(GL_ARRAY_BUFFER, buffer);

			// Left enabled, since toggling per draw recompiles the vertex shader; missing ones read defaults.
			const GLsizeiptr uvOffset = format != VertexFormat::Position ? POSITION_COMPONENTS * sizeof(float) : 0;
			const GLsizeiptr normalOffset = (POSITION_COMPONENTS + UV_COMPONENTS) * sizeof(float);
			const GLsizeiptr colorOffset = normalOffset + NORMAL_COMPONENTS * sizeof(float);
			const bool hasNormals = format == VertexFormat::PositionUVNormal || format == VertexFormat::PositionUVNormalColor;
			const bool hasColors = format == VertexFormat::PositionUVNormalColor;

			glVertexAttribPointer(POSITION_LOCATION, POSITION_COMPONENTS, GL_FLOAT, GL_FALSE, stride, (void*)0);
			glEnableVertexAttribArray(POSITION_LOCATION);
			glVertexAttribPointer(UV_LOCATION, UV_COMPONENTS, GL_FLOAT, GL_FALSE, stride, (void*)uvOffset);
			glEnableVertexAttribArray(UV_LOCATION);

			if (hasNormals)
			{
				glVertexAttribPointer(NORMAL_LOCATION, NORMAL_COMPONENTS, GL_FLOAT, GL_FALSE, stride, (void*)normalOffset);
				glVertexAttribDivisor(NORMAL_LOCATION, PER_VERTEX);
			}
			else
			{
				glBindBuffer(GL_ARRAY_BUFFER, m_noNormal);
				glVertexAttribPointer(NORMAL_LOCATION, NORMAL_COMPONENTS, GL_FLOAT, GL_FALSE, 0, (void*)0);
				glVertexAttribDivisor(NORMAL_LOCATION, PER_DRAW);
			};

			glEnableVertexAttribArray(NORMAL_LOCATION);

			// Read from buffer, still bound, since a format with colours has normals.
			if (hasColors)
			{
				glVertexAttribPointer(COLOR_LOCATION, COLOR_COMPONENTS, GL_FLOAT, GL_FALSE, stride, (void*)colorOffset);
				glVertexAttribDivisor(COLOR_LOCATION, PER_VERTEX);
			}
			else
			{
				glBindBuffer(GL_ARRAY_BUFFER, m_noColor);
				glVertexAttribPointer(COLOR_LOCATION, COLOR_COMPONENTS, GL_FLOAT, GL_FALSE, 0, (void*)0);
				glVertexAttribDivisor(COLOR_LOCATION, PER_DRAW);
			};

			glEnableVertexAttribArray(COLOR_LOCATION);

			// A slot the vertices lack reads m_noUV's zeros.
			const std::vector<UVBinding>& slots = m_programs[program].uvSlots;

			for (const UVBinding& binding : slots)
			{
				const UVSource source = SourceOf(layout, binding.slot);

				if (source.words)
				{
					glBindBuffer(GL_ARRAY_BUFFER, buffer);
					glVertexAttribIPointer(binding.location, (GLint)source.words, GL_UNSIGNED_INT, stride, (void*)(source.offset * sizeof(float)));
					glVertexAttribDivisor(binding.location, PER_VERTEX);
				}
				else
				{
					glBindBuffer(GL_ARRAY_BUFFER, m_noUV);
					glVertexAttribIPointer(binding.location, WordsPerUVLocation, GL_UNSIGNED_INT, 0, (void*)0);
					glVertexAttribDivisor(binding.location, PER_DRAW);
				};

				glEnableVertexAttribArray(binding.location);
			};

			if (!instances)
				glDrawArrays(primitive, 0, (GLsizei)count);
			else
				DrawInstanced(primitive, count, instances, instanceCount);

			// Off again, since the next program may read these as another type.
			for (const UVBinding& binding : slots)
				glDisableVertexAttribArray(binding.location);

			glBindBuffer(GL_ARRAY_BUFFER, 0);
		};

		// Draws with each instance's model matrix, colour and seed read from m_instances.
		void DrawInstanced(uint32_t primitive, size_t count, const float* instances, size_t instanceCount)
		{
			constexpr GLint COLUMN_COMPONENTS = 4;
			constexpr GLint COLOR_AND_SEED_COMPONENTS = 4;
			constexpr GLuint COLUMNS = 4;
			constexpr GLsizei STRIDE = (GLsizei)(FloatsPerInstance * sizeof(float));
			constexpr GLuint PER_INSTANCE = 1;

			glBindBuffer(GL_ARRAY_BUFFER, m_instances);
			glBufferData(GL_ARRAY_BUFFER, instanceCount * STRIDE, instances, GL_STREAM_DRAW);

			for (GLuint column = 0; column < COLUMNS; column++)
			{
				const GLuint location = InstanceModelLocation + column;
				glVertexAttribPointer(location, COLUMN_COMPONENTS, GL_FLOAT, GL_FALSE, STRIDE, (void*)(column * COLUMN_COMPONENTS * sizeof(float)));
				glVertexAttribDivisor(location, PER_INSTANCE);
				glEnableVertexAttribArray(location);
			};

			glVertexAttribPointer(InstanceColorLocation, COLOR_AND_SEED_COMPONENTS, GL_FLOAT, GL_FALSE, STRIDE, (void*)(COLUMNS * COLUMN_COMPONENTS * sizeof(float)));
			glVertexAttribDivisor(InstanceColorLocation, PER_INSTANCE);
			glEnableVertexAttribArray(InstanceColorLocation);

			glDrawArraysInstanced(primitive, 0, (GLsizei)count, (GLsizei)instanceCount);

			// Off again, since WebGL refuses a draw whose enabled arrays run short.
			for (GLuint column = 0; column < COLUMNS; column++)
				glDisableVertexAttribArray(InstanceModelLocation + column);

			glDisableVertexAttribArray(InstanceColorLocation);
		};

		#pragma endregion

		#pragma region Textures

		void SetPixelated(uint32_t program, bool pixelated) override
		{
			if (pixelated)
				m_pixelated.insert(program);
			else m_pixelated.erase(program);
		};

		uint32_t CreateTexture(int width, int height, const uint8_t* rgba) override
		{
			const GLuint bound = BoundTexture();

			GLuint texture = 0;
			glGenTextures(1, &texture);
			glBindTexture(GL_TEXTURE_2D, texture);
			glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
			SetColorSampling();
			glBindTexture(GL_TEXTURE_2D, bound);

			return texture;
		};

		int MaxTextureSize() const override
		{
			GLint size = 0;
			glGetIntegerv(GL_MAX_TEXTURE_SIZE, &size);

			return size;
		};

		void* ImGuiTexture(uint32_t texture) override
		{
			return (void*)(intptr_t)texture;
		};

		#pragma endregion

		#pragma region Targets

		uint32_t CreateDepthTarget(int size) override
		{
			const GLuint previous = BoundFramebuffer();
			const GLuint bound = BoundTexture();
			Target target;
			target.compare = true;

			glGenTextures(1, &target.texture);
			glBindTexture(GL_TEXTURE_2D, target.texture);
			glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, size, size, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, nullptr);
			SetShadowSampling();
			glBindTexture(GL_TEXTURE_2D, bound);

			glGenFramebuffers(1, &target.framebuffer);
			glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
			glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, target.texture, 0);

			// Without these a colourless framebuffer is incomplete.
			const GLenum none = GL_NONE;
			glDrawBuffers(1, &none);
			glReadBuffer(GL_NONE);

			return Complete(target, size, size, previous);
		};

		uint32_t CreateColorTarget(int width, int height) override
		{
			const GLuint previous = BoundFramebuffer();
			const GLuint bound = BoundTexture();
			Target target;

			glGenTextures(1, &target.texture);
			glBindTexture(GL_TEXTURE_2D, target.texture);
			glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
			SetColorSampling();
			glBindTexture(GL_TEXTURE_2D, bound);

			glGenFramebuffers(1, &target.framebuffer);
			glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
			glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target.texture, 0);

			// A texture rather than a renderbuffer, so TargetDepth can hand it out.
			glGenTextures(1, &target.depth);
			glBindTexture(GL_TEXTURE_2D, target.depth);
			glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH24_STENCIL8, width, height, 0, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, nullptr);
			SetDepthSampling();
			glBindTexture(GL_TEXTURE_2D, bound);
			glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, target.depth, 0);

			return Complete(target, width, height, previous);
		};

		uint32_t CreateDataTarget(int width, int height) override
		{
			const GLuint previous = BoundFramebuffer();
			const GLuint bound = BoundTexture();
			Target target;
			target.data = true;

			glGenTextures(1, &target.texture);
			glBindTexture(GL_TEXTURE_2D, target.texture);
			glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, width, height, 0, GL_RGBA, GL_FLOAT, nullptr);
			SetDepthSampling();
			glBindTexture(GL_TEXTURE_2D, bound);

			glGenFramebuffers(1, &target.framebuffer);
			glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
			glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target.texture, 0);

			return Complete(target, width, height, previous);
		};

		uint32_t TargetDepth(uint32_t target) override
		{
			const auto found = m_targets.find(target);

			return found == m_targets.end() || found->second.compare ? 0 : found->second.depth;
		};

		void DestroyTexture(uint32_t texture) override
		{
			Unbind(texture);
			m_dataSizes.erase(texture);
			m_storage.erase(texture);

			const auto found = m_targets.find(texture);

			if (found == m_targets.end())
			{
				glDeleteTextures(1, &texture);
				return;
			};

			Unbind(found->second.depth);
			DeleteTarget(found->second);
			m_targets.erase(found);
		};

		void PushTarget(uint32_t texture) override
		{
			Saved saved;
			glGetIntegerv(GL_FRAMEBUFFER_BINDING, &saved.framebuffer);
			glGetIntegerv(GL_VIEWPORT, saved.viewport);
			saved.blend = glIsEnabled(GL_BLEND);
			m_saved.push_back(saved);

			const Target& target = m_targets.at(texture);
			glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
			glViewport(0, 0, target.width, target.height);

			// WebGL2 refuses to blend into float textures without EXT_float_blend.
			if (target.data)
				glDisable(GL_BLEND);
		};

		void PopTarget() override
		{
			const Saved saved = m_saved.back();
			m_saved.pop_back();

			glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)saved.framebuffer);

			if (saved.blend)
				glEnable(GL_BLEND);
			else glDisable(GL_BLEND);

			glViewport(
				saved.viewport[VIEWPORT_X],
				saved.viewport[VIEWPORT_Y],
				saved.viewport[VIEWPORT_WIDTH],
				saved.viewport[VIEWPORT_HEIGHT]);
		};

		#pragma endregion

		#pragma region Vertex Passes

		uint32_t CreateVertexPass(const std::string& name, const std::string& code) override
		{
			const GLuint program = glCreateProgram();
			Pass pass;
			pass.code = code;
			pass.compute = ComputeAvailable() && !forceTransformFeedback;

			try
			{
				if (pass.compute)
					LinkCompute(program, code);
				else LinkFeedback(program, code, pass.linked);
			}
			catch (const std::runtime_error& error)
			{
				glDeleteProgram(program);
				throw std::runtime_error("Vertex pass " + name + ": " + error.what());
			};

			m_passes[program] = pass;

			return program;
		};

		void DeleteVertexPass(uint32_t pass) override
		{
			m_passes.erase(pass);
			DeleteProgram(pass);
		};

		void RunVertexPass(uint32_t pass, uint32_t vertices, uint32_t layer) override
		{
			const auto state = m_passes.find(pass);
			const auto kept = m_kept.find(vertices);

			if (state == m_passes.end() || kept == m_kept.end() || kept->second.count == 0)
				return;

			PassLayout layout;
			layout.stride = (GLuint)FloatsPerVertex(kept->second.layout);
			layout.offset = (GLuint)FloatsPerVertex(kept->second.layout.format);

			bool found = false;

			for (const UVLayout& candidate : kept->second.layout.layers)
			{
				if (candidate.id == layer)
				{
					layout.words = std::min(candidate.words, WordsPerUVLocation);
					found = true;
					break;
				};

				layout.offset += candidate.words;
			};

			if (!found || layout.words == 0)
				return;

#ifndef __EMSCRIPTEN__
			if (state->second.compute)
			{
				RunCompute(pass, kept->second, layout);
				return;
			};
#endif

			RunFeedback(pass, state->second, kept->second, layout);
		};

		uint32_t CreateDataTexture() override
		{
			const GLuint bound = BoundTexture();

			GLuint texture = 0;
			glGenTextures(1, &texture);
			glBindTexture(GL_TEXTURE_2D, texture);
			SetDepthSampling();
			glBindTexture(GL_TEXTURE_2D, bound);

			m_dataSizes[texture] = glm::ivec2(0);

			return texture;
		};

		void SetDataTexture(uint32_t texture, int width, int height, const float* texels) override
		{
			const auto found = m_dataSizes.find(texture);

			if (found == m_dataSizes.end())
				return;

			const GLuint bound = BoundTexture();
			glBindTexture(GL_TEXTURE_2D, texture);

			if (found->second == glm::ivec2(width, height))
				glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA, GL_FLOAT, texels);
			else
			{
				glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, width, height, 0, GL_RGBA, GL_FLOAT, texels);
				found->second = glm::ivec2(width, height);
			};

			glBindTexture(GL_TEXTURE_2D, bound);
		};

		#pragma endregion

		#pragma region Render State

		void Clear(const float* color, bool depth) override
		{
			GLbitfield mask = 0;

			if (color)
			{
				glClearColor(color[0], color[1], color[2], color[3]);
				mask |= GL_COLOR_BUFFER_BIT;
			};

			if (depth)
				mask |= GL_DEPTH_BUFFER_BIT;

			// Unbound first: drivers validate a clear like a draw, against unset textures.
			GLint program = 0;
			glGetIntegerv(GL_CURRENT_PROGRAM, &program);
			glUseProgram(0);

			glClear(mask);

			glUseProgram((GLuint)program);
		};

		void SetDepthBias(float slope, float constant, float clamp) override
		{
			if (clamp != 0.0f && !m_biasClamps)
				slope = 0.0f;

			if (slope == 0.0f && constant == 0.0f)
			{
				glDisable(GL_POLYGON_OFFSET_FILL);
				return;
			};

			glEnable(GL_POLYGON_OFFSET_FILL);

			if (clamp == 0.0f)
				glPolygonOffset(slope, constant);
#ifdef __EMSCRIPTEN__
			else
				glPolygonOffsetClampEXT(slope, constant, clamp);
#else
			else if (GLEW_EXT_polygon_offset_clamp)
				glPolygonOffsetClampEXT(slope, constant, clamp);
			else
				glPolygonOffsetClamp(slope, constant, clamp);
#endif
		};

		void SetColorWrite(bool write) override
		{
			const GLboolean mask = write ? GL_TRUE : GL_FALSE;
			glColorMask(mask, mask, mask, mask);
		};

		void SetDepthTestEqual(bool equal) override
		{
			glDepthFunc(equal ? GL_LEQUAL : GL_LESS);
		};

		void SetCullFace(CullFace cull) override
		{
			if (cull == CullFace::None)
			{
				glDisable(GL_CULL_FACE);
				return;
			};

			glEnable(GL_CULL_FACE);
			glCullFace(cull == CullFace::Front ? GL_FRONT : GL_BACK);
		};

		glm::ivec2 TargetSize() const override
		{
			GLint viewport[VIEWPORT_SIZE]{ };
			glGetIntegerv(GL_VIEWPORT, viewport);

			return glm::ivec2(viewport[VIEWPORT_WIDTH], viewport[VIEWPORT_HEIGHT]);
		};

		#pragma endregion

	private:
		#pragma region Targets

		struct Target
		{
			GLuint texture = 0;
			GLuint framebuffer = 0;
			GLuint depth = 0;

			// A shadow map, sampled by comparing.
			bool compare = false;

			// CreateDataTarget's floats.
			bool data = false;
			GLsizei width = 0;
			GLsizei height = 0;
		};

		struct Saved
		{
			GLint framebuffer = 0;
			GLint viewport[VIEWPORT_SIZE]{ };
			GLboolean blend = GL_TRUE;
		};

		// GL names a texture anew once it is gone, so no program may still bind it.
		void Unbind(GLuint texture)
		{
			if (!texture)
				return;

			for (auto& [program, state] : m_programs)
			{
				std::replace(state.textures.begin(), state.textures.end(), texture, 0u);
				std::replace(state.images.begin(), state.images.end(), texture, 0u);
			};
		};

		// Creating a texture binds it over what the program may be sampling.
		static GLuint BoundTexture()
		{
			GLint texture = 0;
			glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);

			return (GLuint)texture;
		};

		static GLuint BoundFramebuffer()
		{
			GLint framebuffer = 0;
			glGetIntegerv(GL_FRAMEBUFFER_BINDING, &framebuffer);

			return (GLuint)framebuffer;
		};

		// Links the stages into a program, deleting them either way.
		static GLuint Link(const std::string& name, std::initializer_list<GLuint> stages)
		{
			const GLuint program = glCreateProgram();

			for (const GLuint stage : stages)
				glAttachShader(program, stage);

			glLinkProgram(program);

			for (const GLuint stage : stages)
				glDeleteShader(stage);

			GLint success = 0;
			glGetProgramiv(program, GL_LINK_STATUS, &success);

			if (!success)
			{
				char log[LOG_SIZE];
				glGetProgramInfoLog(program, LOG_SIZE, nullptr, log);
				glDeleteProgram(program);
				throw std::runtime_error("Shader link error in " + name + ":\n" + log);
			};

			return program;
		};

		// Fails a program as the other backends would.
		static Glsl::Layout Validate(const std::string& name, const Glsl::Program& compiled)
		{
			if (!compiled.compiled)
				throw std::runtime_error("Shader compile error in " + name + ":\n" + compiled.log);

			return Glsl::Reflect(name, compiled);
		};

		// The buffers ReadBuffer copied out, handed over as the frame ends.
		void DeliverReads()
		{
			std::vector<Read> reads = std::move(m_reads);
			m_reads.clear();

			for (const Read& read : reads)
			{
				std::vector<uint8_t> data(read.size);

				glBindBuffer(GL_COPY_READ_BUFFER, read.staging);
#ifndef __EMSCRIPTEN__
				glGetBufferSubData(GL_COPY_READ_BUFFER, 0, read.size, data.data());
#endif
				glBindBuffer(GL_COPY_READ_BUFFER, 0);
				glDeleteBuffers(1, &read.staging);

				read.handler(data);
			};
		};

		// Creating a target binds its framebuffer, so the previous one is rebound after.
		uint32_t Complete(Target& target, int width, int height, GLuint previous)
		{
			const bool complete = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;

			glBindFramebuffer(GL_FRAMEBUFFER, previous);

			if (!complete)
			{
				std::cerr << "OpenGL: a " << width << 'x' << height << " render target is incomplete" << std::endl;
				DeleteTarget(target);
				return 0;
			};

			target.width = width;
			target.height = height;
			m_targets[target.texture] = target;

			return target.texture;
		};

		static void DeleteTarget(const Target& target)
		{
			if (target.framebuffer)	glDeleteFramebuffers(1, &target.framebuffer);
			if (target.texture)		glDeleteTextures(1, &target.texture);
			if (target.depth)		glDeleteTextures(1, &target.depth);
		};

		#pragma endregion

		#pragma region State

		GLFWwindow* m_window = nullptr;
		const char* m_glslVersion = nullptr;
		bool m_compute = false;

		// Whether glPolygonOffset can be held to a clamp.
		bool m_biasClamps = false;

		CaptureHandler m_capture;

		// What CreateBuffer handed out, by GL name, and how big each is.
		std::unordered_map<GLuint, size_t> m_buffers;

		// What CreateStorageTexture handed out, the only textures an image binds.
		std::unordered_set<GLuint> m_storage;

		struct Read
		{
			GLuint staging = 0;
			size_t size = 0;
			BufferHandler handler;
		};

		std::vector<Read> m_reads;

		GLuint m_vbo = 0;
		GLuint m_vao = 0;

		// What DrawInstances hands its instances over in.
		GLuint m_instances = 0;

		// CreateVertices' handles by the GL name the first buffer had: vertex
		// count, layout, the buffer holding them now, and the spare a transform
		// feedback pass writes into, which the two trade places after.
		struct Kept
		{
			size_t count = 0;
			VertexLayout layout;
			GLuint buffer = 0;
			GLuint spare = 0;
		};

		std::unordered_map<GLuint, Kept> m_kept;

		// A normal of zeros, what aNormal reads from vertices without normals.
		GLuint m_noNormal = 0;

		// White, what aColor reads from vertices without colours.
		GLuint m_noColor = 0;

		// Zeros, what a UV layer slot reads from vertices without its layer.
		GLuint m_noUV = 0;

		// What a pixelated program samples its colour textures through.
		GLuint m_nearest = 0;
		std::unordered_set<uint32_t> m_pixelated;

		std::unordered_map<uint32_t, Target> m_targets;
		std::vector<Saved> m_saved;

		// Looked up by the const char* a caller has, without building a string.
		struct NameHash
		{
			using is_transparent = void;

			size_t operator()(std::string_view name) const { return std::hash<std::string_view>{ }(name); };
		};

		typedef std::unordered_map<std::string, GLint, NameHash, std::equal_to<>> Locations;

		// What each program has been given: where its uniforms are, the unit
		// each sampler has and the texture set for each unit, its UV layer reads,
		// and the same for its storage blocks and images.
		struct Program
		{
			Locations locations;
			Locations units;
			std::vector<GLuint> textures;
			std::vector<UVBinding> uvSlots;
			Locations slots;
			std::vector<GLuint> buffers;
			Locations imageUnits;
			std::vector<GLuint> images;
			bool compute = false;
		};

		std::unordered_map<uint32_t, Program> m_programs;

		#pragma endregion

		#pragma region Vertex Pass Internals

		static constexpr GLuint DEFAULT_STRIDE = 8;
		static constexpr GLuint DEFAULT_OFFSET = 3;
		static constexpr GLuint DEFAULT_WORDS = 2;

		static constexpr GLuint GROUP_SIZE = 64;
		static constexpr GLuint WORDS_PER_PIECE = 4;
		static constexpr GLuint MAX_PIECES = 16;
		static constexpr GLint MAX_INTERLEAVED_WORDS = 64;

		// What a pass is built around: the words a kept vertex holds, where its
		// layer starts and how many of the layer's words the pass sees.
		struct PassLayout
		{
			GLuint stride = DEFAULT_STRIDE;
			GLuint offset = DEFAULT_OFFSET;
			GLuint words = DEFAULT_WORDS;

			bool operator==(const PassLayout&) const = default;
		};

		struct Pass
		{
			bool compute = false;
			std::string code;

			// A transform feedback program is linked for one layout at a time.
			PassLayout linked;
			bool usable = true;
		};

		void DeleteKeptBuffers(const Kept& kept)
		{
			if (kept.buffer)	glDeleteBuffers(1, &kept.buffer);
			if (kept.spare)		glDeleteBuffers(1, &kept.spare);
		};

		static bool ComputeAvailable()
		{
#ifdef __EMSCRIPTEN__
			return false;
#else
			return GLEW_VERSION_4_3 || (GLEW_ARB_compute_shader && GLEW_ARB_shader_storage_buffer_object);
#endif
		};

		static std::string FeedbackHeader()
		{
#ifdef __EMSCRIPTEN__
			return "#version 300 es\nprecision highp float;\nprecision highp int;\nprecision highp sampler2D;\n";
#else
			return "#version 460 core\n";
#endif
		};

		// The words of a vertex's attribute piece: four, but the last may hold fewer.
		static GLuint PieceWords(GLuint stride, GLuint piece)
		{
			return std::min(WORDS_PER_PIECE, stride - piece * WORDS_PER_PIECE);
		};

		static GLuint PiecesOf(GLuint stride)
		{
			return (stride + WORDS_PER_PIECE - 1) / WORDS_PER_PIECE;
		};

		static const char* PieceType(GLuint words)
		{
			switch (words)
			{
			case 1:		return "uint";
			case 2:		return "uvec2";
			case 3:		return "uvec3";
			default:	return "uvec4";
			};
		};

		// Reads every word of the vertex as integers, and writes them all out
		// again with the layer's replaced by what VertexPass returns.
		static std::string FeedbackVertex(const std::string& code, const PassLayout& layout)
		{
			constexpr char COMPONENTS[] = "xyzw";

			const GLuint pieces = PiecesOf(layout.stride);
			std::string source = FeedbackHeader();

			for (GLuint piece = 0; piece < pieces; piece++)
			{
				const std::string type = PieceType(PieceWords(layout.stride, piece));
				const std::string index = std::to_string(piece);

				source += "layout(location = " + index + ") in " + type + " loom_i" + index + ";\n";
				source += "flat out " + type + " loom_o" + index + ";\n";
			};

			source += "#line 1\n" + code + "\n";
			source += "void main()\n{\n";
			source += "	uint loom_w[" + std::to_string(layout.stride) + "];\n";

			for (GLuint word = 0; word < layout.stride; word++)
			{
				const GLuint piece = word / WORDS_PER_PIECE;

				source += "	loom_w[" + std::to_string(word) + "] = loom_i" + std::to_string(piece);

				if (PieceWords(layout.stride, piece) > 1)
					source += std::string(".") + COMPONENTS[word % WORDS_PER_PIECE];

				source += ";\n";
			};

			source += "	vec3 loom_p = vec3(uintBitsToFloat(loom_w[0]), uintBitsToFloat(loom_w[1]), uintBitsToFloat(loom_w[2]));\n";
			source += "	uvec4 loom_l = uvec4(0u);\n";

			for (GLuint word = 0; word < layout.words; word++)
				source += "	loom_l[" + std::to_string(word) + "] = loom_w[" + std::to_string(layout.offset + word) + "];\n";

			source += "	loom_l = VertexPass(loom_p, loom_l);\n";

			for (GLuint word = 0; word < layout.words; word++)
				source += "	loom_w[" + std::to_string(layout.offset + word) + "] = loom_l[" + std::to_string(word) + "];\n";

			for (GLuint piece = 0; piece < pieces; piece++)
			{
				const GLuint words = PieceWords(layout.stride, piece);

				source += "	loom_o" + std::to_string(piece) + " = " + PieceType(words) + "(";

				for (GLuint word = 0; word < words; word++)
					source += std::string(word ? ", " : "") + "loom_w[" + std::to_string(piece * WORDS_PER_PIECE + word) + "]";

				source += ");\n";
			};

			source += "	gl_Position = vec4(0.0);\n}\n";

			return source;
		};

		static void CheckLink(GLuint program)
		{
			GLint success = 0;
			glGetProgramiv(program, GL_LINK_STATUS, &success);

			if (success)
				return;

			char log[LOG_SIZE];
			glGetProgramInfoLog(program, LOG_SIZE, nullptr, log);

			throw std::runtime_error(std::string("Shader link error:\n") + log);
		};

		// Builds the pass for a layout, replacing whatever the program held.
		static void LinkFeedback(GLuint program, const std::string& code, const PassLayout& layout)
		{
			const GLuint vertex = CompileStage(GL_VERTEX_SHADER, "VERTEX", FeedbackVertex(code, layout));
			GLuint fragment = 0;

			try
			{
				fragment = CompileStage(
					GL_FRAGMENT_SHADER,
					"FRAGMENT",
					FeedbackHeader() + "out vec4 loom_color;\nvoid main() { loom_color = vec4(0.0); }\n");
			}
			catch (...)
			{
				glDeleteShader(vertex);
				throw;
			};

			std::vector<std::string> names;
			std::vector<const char*> varyings;

			for (GLuint piece = 0; piece < PiecesOf(layout.stride); piece++)
				names.push_back("loom_o" + std::to_string(piece));

			for (const std::string& name : names)
				varyings.push_back(name.c_str());

			glAttachShader(program, vertex);
			glAttachShader(program, fragment);
			glTransformFeedbackVaryings(program, (GLsizei)varyings.size(), varyings.data(), GL_INTERLEAVED_ATTRIBS);
			glLinkProgram(program);

			glDetachShader(program, vertex);
			glDetachShader(program, fragment);
			glDeleteShader(vertex);
			glDeleteShader(fragment);

			CheckLink(program);
		};

		// The values a relinked program had, which linking forgets.
		struct SavedUniform
		{
			std::string name;
			GLenum type = 0;
			std::array<GLuint, MAX_UNIFORM_COMPONENTS> words{ };
		};

		static std::optional<UniformType> UniformTypeOfGL(GLenum type)
		{
			switch (type)
			{
			case GL_FLOAT:				return UniformType::Float;
			case GL_FLOAT_VEC2:			return UniformType::Vec2;
			case GL_FLOAT_VEC3:			return UniformType::Vec3;
			case GL_FLOAT_VEC4:			return UniformType::Vec4;
			case GL_INT:				return UniformType::Int;
			case GL_INT_VEC2:			return UniformType::IVec2;
			case GL_INT_VEC3:			return UniformType::IVec3;
			case GL_INT_VEC4:			return UniformType::IVec4;
			case GL_UNSIGNED_INT:		return UniformType::UInt;
			case GL_UNSIGNED_INT_VEC2:	return UniformType::UVec2;
			case GL_UNSIGNED_INT_VEC3:	return UniformType::UVec3;
			case GL_UNSIGNED_INT_VEC4:	return UniformType::UVec4;
			case GL_BOOL:				return UniformType::Bool;
			case GL_BOOL_VEC2:			return UniformType::BVec2;
			case GL_BOOL_VEC3:			return UniformType::BVec3;
			case GL_BOOL_VEC4:			return UniformType::BVec4;
			case GL_FLOAT_MAT2:			return UniformType::Mat2;
			case GL_FLOAT_MAT2x3:		return UniformType::Mat2x3;
			case GL_FLOAT_MAT2x4:		return UniformType::Mat2x4;
			case GL_FLOAT_MAT3x2:		return UniformType::Mat3x2;
			case GL_FLOAT_MAT3:			return UniformType::Mat3;
			case GL_FLOAT_MAT3x4:		return UniformType::Mat3x4;
			case GL_FLOAT_MAT4x2:		return UniformType::Mat4x2;
			case GL_FLOAT_MAT4x3:		return UniformType::Mat4x3;
			case GL_FLOAT_MAT4:			return UniformType::Mat4;
			case GL_SAMPLER_2D:			return UniformType::Sampler2D;
			default:					return std::nullopt;
			};
		};

		static std::vector<SavedUniform> SaveUniforms(GLuint program)
		{
			GLint count = 0;
			GLint longest = 0;
			glGetProgramiv(program, GL_ACTIVE_UNIFORMS, &count);
			glGetProgramiv(program, GL_ACTIVE_UNIFORM_MAX_LENGTH, &longest);

			std::vector<SavedUniform> saved;
			std::vector<GLchar> buffer((size_t)longest);

			for (GLint i = 0; i < count; i++)
			{
				GLsizei length = 0;
				GLint size = 0;
				GLenum type = 0;
				glGetActiveUniform(program, (GLuint)i, longest, &length, &size, &type, buffer.data());

				const std::optional<UniformType> known = UniformTypeOfGL(type);

				if (!known)
					continue;

				std::string name(buffer.data(), (size_t)length);

				if (name.ends_with("[0]"))
					name.resize(name.size() - 3);

				for (GLint element = 0; element < size; element++)
				{
					SavedUniform uniform;
					uniform.name = size > 1 ? name + "[" + std::to_string(element) + "]" : name;
					uniform.type = type;

					const GLint location = glGetUniformLocation(program, uniform.name.c_str());

					if (location < 0)
						continue;

					const UniformKind kind = InfoOf(*known).kind;

					if (kind == UniformKind::Float)
						glGetUniformfv(program, location, (GLfloat*)uniform.words.data());
					else if (kind == UniformKind::UInt)
						glGetUniformuiv(program, location, uniform.words.data());
					else glGetUniformiv(program, location, (GLint*)uniform.words.data());

					saved.push_back(uniform);
				};
			};

			return saved;
		};

		void RestoreUniforms(GLuint program, const std::vector<SavedUniform>& saved)
		{
			for (const SavedUniform& uniform : saved)
			{
				const UniformType type = *UniformTypeOfGL(uniform.type);

				if (type == UniformType::Sampler2D)
				{
					glUseProgram(program);
					glUniform1i(glGetUniformLocation(program, uniform.name.c_str()), (GLint)uniform.words[0]);
				}
				else SetUniform(program, uniform.name.c_str(), type, uniform.words.data());
			};
		};

		// What each texture unit a program samples held, put back after a pass reads them.
		struct UnitState
		{
			GLint texture = 0;
			GLint sampler = 0;
		};

		std::vector<UnitState> SaveUnits(GLuint program)
		{
			std::vector<UnitState> units;
			const auto found = m_programs.find(program);

			if (found == m_programs.end())
				return units;

			GLint active = 0;
			glGetIntegerv(GL_ACTIVE_TEXTURE, &active);

			for (GLuint unit = 0; unit < found->second.textures.size(); unit++)
			{
				UnitState state;
				glActiveTexture(GL_TEXTURE0 + unit);
				glGetIntegerv(GL_TEXTURE_BINDING_2D, &state.texture);
				glGetIntegerv(GL_SAMPLER_BINDING, &state.sampler);
				units.push_back(state);
			};

			glActiveTexture((GLenum)active);

			return units;
		};

		static void RestoreUnits(const std::vector<UnitState>& units)
		{
			GLint active = 0;
			glGetIntegerv(GL_ACTIVE_TEXTURE, &active);

			for (GLuint unit = 0; unit < units.size(); unit++)
			{
				glActiveTexture(GL_TEXTURE0 + unit);
				glBindTexture(GL_TEXTURE_2D, (GLuint)units[unit].texture);
				glBindSampler(unit, (GLuint)units[unit].sampler);
			};

			glActiveTexture((GLenum)active);
		};

#ifndef __EMSCRIPTEN__
		static void LinkCompute(GLuint program, const std::string& code)
		{
			const std::string source =
				"#version 460 core\n"
				"layout(local_size_x = 64) in;\n"
				"layout(std430, binding = 0) buffer LoomVertices { uint loom_data[]; };\n"
				"uniform uint loom_count;\n"
				"uniform uint loom_stride;\n"
				"uniform uint loom_position;\n"
				"uniform uint loom_layerOffset;\n"
				"uniform uint loom_layerWords;\n"
				"#line 1\n" + code + "\n"
				"void main()\n"
				"{\n"
				"	uint loom_i = (gl_WorkGroupID.y * gl_NumWorkGroups.x + gl_WorkGroupID.x) * 64u + gl_LocalInvocationID.x;\n"
				"	if (loom_i >= loom_count)\n"
				"		return;\n"
				"	uint loom_base = loom_i * loom_stride;\n"
				"	vec3 loom_p = vec3(\n"
				"		uintBitsToFloat(loom_data[loom_base + loom_position]),\n"
				"		uintBitsToFloat(loom_data[loom_base + loom_position + 1u]),\n"
				"		uintBitsToFloat(loom_data[loom_base + loom_position + 2u]));\n"
				"	uvec4 loom_l = uvec4(0u);\n"
				"	for (uint loom_k = 0u; loom_k < loom_layerWords; loom_k++)\n"
				"		loom_l[loom_k] = loom_data[loom_base + loom_layerOffset + loom_k];\n"
				"	loom_l = VertexPass(loom_p, loom_l);\n"
				"	for (uint loom_k = 0u; loom_k < loom_layerWords; loom_k++)\n"
				"		loom_data[loom_base + loom_layerOffset + loom_k] = loom_l[loom_k];\n"
				"}\n";

			const GLuint shader = CompileStage(GL_COMPUTE_SHADER, "COMPUTE", source);

			glAttachShader(program, shader);
			glLinkProgram(program);
			glDetachShader(program, shader);
			glDeleteShader(shader);

			CheckLink(program);
		};

		void RunCompute(GLuint pass, const Kept& kept, const PassLayout& layout)
		{
			GLint program = 0;
			GLint storage = 0;
			glGetIntegerv(GL_CURRENT_PROGRAM, &program);
			glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_BINDING, 0, &storage);
			const std::vector<UnitState> units = SaveUnits(pass);

			glUseProgram(pass);
			glUniform1ui(Location(pass, "loom_count"), (GLuint)kept.count);
			glUniform1ui(Location(pass, "loom_stride"), layout.stride);
			glUniform1ui(Location(pass, "loom_position"), 0);
			glUniform1ui(Location(pass, "loom_layerOffset"), layout.offset);
			glUniform1ui(Location(pass, "loom_layerWords"), layout.words);
			BindTextures(pass);

			glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, kept.buffer);

			GLint maxGroups = 0;
			glGetIntegeri_v(GL_MAX_COMPUTE_WORK_GROUP_COUNT, 0, &maxGroups);

			const GLuint groups = ((GLuint)kept.count + GROUP_SIZE - 1) / GROUP_SIZE;
			const GLuint across = std::min(groups, (GLuint)maxGroups);
			const GLuint down = (groups + across - 1) / across;

			glDispatchCompute(across, down, 1);
			glMemoryBarrier(GL_VERTEX_ATTRIB_ARRAY_BARRIER_BIT);

			glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, (GLuint)storage);
			RestoreUnits(units);
			glUseProgram((GLuint)program);
		};
#else
		static void LinkCompute(GLuint, const std::string&)
		{
			throw std::runtime_error("There are no compute shaders on the web");
		};
#endif

		// Whether the words of a vertex this size fit what the GPU can capture.
		bool FeedbackFits(GLuint stride)
		{
			GLint components = 0;
			GLint attributes = 0;
			glGetIntegerv(GL_MAX_TRANSFORM_FEEDBACK_INTERLEAVED_COMPONENTS, &components);
			glGetIntegerv(GL_MAX_VERTEX_ATTRIBS, &attributes);

			const GLuint limit = (GLuint)std::min(
				std::min(components, MAX_INTERLEAVED_WORDS),
				std::min(attributes, (GLint)MAX_PIECES) * (GLint)WORDS_PER_PIECE);

			if (stride <= limit)
				return true;

			if (!m_feedbackWarned)
				std::cerr << "OpenGL: a vertex pass cannot run over vertices of " << stride << " words, since transform feedback captures "
					<< limit << " at most" << std::endl;

			m_feedbackWarned = true;

			return false;
		};

		void RunFeedback(GLuint pass, Pass& state, Kept& kept, const PassLayout& layout)
		{
			if (!FeedbackFits(layout.stride))
				return;

			GLint program = 0;
			glGetIntegerv(GL_CURRENT_PROGRAM, &program);

			if (!(state.linked == layout))
			{
				const std::vector<SavedUniform> saved = SaveUniforms(pass);

				try
				{
					LinkFeedback(pass, state.code, layout);
					state.usable = true;
				}
				catch (const std::runtime_error& error)
				{
					state.usable = false;
					std::cerr << "OpenGL: a vertex pass could not be built for vertices of " << layout.stride << " words: " << error.what() << std::endl;
				};

				state.linked = layout;
				m_programs[pass].locations.clear();

				if (state.usable)
					RestoreUniforms(pass, saved);

				glUseProgram((GLuint)program);
			};

			if (!state.usable)
				return;

			GLint array = 0;
			GLint vao = 0;
			glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &array);
			glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
			const GLboolean discarding = glIsEnabled(GL_RASTERIZER_DISCARD);
			const std::vector<UnitState> units = SaveUnits(pass);

			const GLsizeiptr bytes = (GLsizeiptr)(kept.count * layout.stride * sizeof(GLuint));

			if (!kept.spare)
				glGenBuffers(1, &kept.spare);

			glBindBuffer(GL_COPY_WRITE_BUFFER, kept.spare);
			glBufferData(GL_COPY_WRITE_BUFFER, bytes, nullptr, GL_DYNAMIC_COPY);
			glBindBuffer(GL_COPY_WRITE_BUFFER, 0);

			// Its own attribute state, so no array the draws left enabled is read or changed.
			if (!m_passVao)
				glGenVertexArrays(1, &m_passVao);

			glBindVertexArray(m_passVao);
			glBindBuffer(GL_ARRAY_BUFFER, kept.buffer);

			const GLuint pieces = PiecesOf(layout.stride);

			for (GLuint piece = 0; piece < MAX_PIECES; piece++)
			{
				if (piece >= pieces)
				{
					glDisableVertexAttribArray(piece);
					continue;
				};

				glVertexAttribIPointer(
					piece,
					(GLint)PieceWords(layout.stride, piece),
					GL_UNSIGNED_INT,
					(GLsizei)(layout.stride * sizeof(GLuint)),
					(void*)(uintptr_t)(piece * WORDS_PER_PIECE * sizeof(GLuint)));
				glVertexAttribDivisor(piece, 0);
				glEnableVertexAttribArray(piece);
			};

			glUseProgram(pass);
			BindTextures(pass);

			glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, kept.spare);
			glEnable(GL_RASTERIZER_DISCARD);
			glBeginTransformFeedback(GL_POINTS);
			glDrawArrays(GL_POINTS, 0, (GLsizei)kept.count);
			glEndTransformFeedback();
			glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, 0);

			if (!discarding)
				glDisable(GL_RASTERIZER_DISCARD);

			std::swap(kept.buffer, kept.spare);

			glBindVertexArray((GLuint)vao);
			glBindBuffer(GL_ARRAY_BUFFER, (GLuint)array);
			RestoreUnits(units);
			glUseProgram((GLuint)program);
		};

		std::unordered_map<GLuint, Pass> m_passes;
		std::unordered_map<GLuint, glm::ivec2> m_dataSizes;
		GLuint m_passVao = 0;
		bool m_feedbackWarned = false;

		#pragma endregion
	};

	std::unique_ptr<Renderer> CreateOpenGLRenderer()
	{
		return std::make_unique<OpenGLRenderer>();
	};
};
