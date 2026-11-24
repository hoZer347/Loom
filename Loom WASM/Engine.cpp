#include "Engine.h"

#include "ImGuiAutoscroll.h"
#include "imgui.h"

#include "Audio.h"
#include "ComputeShader.h"
#include "FogOfWar.h"
#include "OpenGL.h"
#include "Renderer.h"
#include "Scene.h"
#include "Input.h"
#include "Lane.h"
#include "Physics.h"
#include "PixelPass.h"
#include "PixelShader.h"
#include "Profiler.h"
#include "Ui.h"
#include "Utilities/Clock.h"

#include <iostream>
#include <atomic>
#include <algorithm>
#include <fstream>
#include <utility>
#include <vector>


namespace Loom
{
	// settings
	const unsigned int SCR_WIDTH = 800;
	const unsigned int SCR_HEIGHT = 600;

	ImGuiIO* io;

	namespace
	{
		#pragma region Frame Loop

		// Frame time the physics steps have not covered yet.
		float s_physicsTime = 0.0f;

		bool s_polling = false;

		thread_local std::vector<Task>* s_heldTasks = nullptr;

		std::unique_ptr<Renderer> renderer;

		// Scenes draw here while a pixel pass needs to read them back.
		PixelPass s_framePass;
		uint32_t s_frame = 0;
		glm::ivec2 s_frameSize{ 0 };

		void ReleaseFrame()
		{
			if (renderer && s_frame)
				renderer->DestroyTexture(s_frame);

			s_frame = 0;
			s_frameSize = glm::ivec2(0);
			s_framePass.Release();
		};

		uint32_t Frame(glm::ivec2 size)
		{
			if (s_frame && size == s_frameSize)
				return s_frame;

			ReleaseFrame();

			if (size.x > 0 && size.y > 0)
			{
				s_frame = renderer->CreateColorTarget(size.x, size.y);
				s_frameSize = size;
			};

			return s_frame;
		};

		#pragma endregion

		#pragma region Capture

		// GL hands pixels back red first; a bitmap stores them blue first.
		enum Channel { RED, GREEN, BLUE, BYTES_PER_PIXEL };
		enum BitmapChannel { BITMAP_BLUE, BITMAP_GREEN, BITMAP_RED };

		// 24 bit bottom-up, GL's row order, and writable without an image library.
		bool WriteBitmap(const std::string& path, int width, int height, const std::vector<uint8_t>& rgb)
		{
			constexpr uint32_t FILE_HEADER = 14;
			constexpr uint32_t INFO_HEADER = 40;
			constexpr uint16_t PLANES = 1;
			constexpr uint16_t BITS_PER_PIXEL = 24;
			constexpr uint32_t PIXELS_PER_METRE = 2835;	// 72 dpi
			constexpr uint32_t ROW_ALIGNMENT = 4;
			constexpr char SIGNATURE[] = { 'B', 'M' };

			std::ofstream out(path, std::ios::binary);

			if (!out)
				return false;

			const uint32_t packed = (uint32_t)width * BYTES_PER_PIXEL;
			const uint32_t row = (packed + ROW_ALIGNMENT - 1) & ~(ROW_ALIGNMENT - 1);
			const uint32_t image = row * (uint32_t)height;
			const uint32_t offset = FILE_HEADER + INFO_HEADER;

			const auto put16 = [&out](uint16_t v) { out.write((const char*)&v, sizeof(v)); };
			const auto put32 = [&out](uint32_t v) { out.write((const char*)&v, sizeof(v)); };

			out.write(SIGNATURE, sizeof(SIGNATURE));
			put32(offset + image); put32(0); put32(offset);
			put32(INFO_HEADER); put32((uint32_t)width); put32((uint32_t)height);
			put16(PLANES); put16(BITS_PER_PIXEL); put32(0); put32(image);
			put32(PIXELS_PER_METRE); put32(PIXELS_PER_METRE); put32(0); put32(0);

			// Read as RGB and swizzled here, because GLES has no BGR.
			std::vector<char> line(row, 0);

			for (int y = 0; y < height; y++)
			{
				const uint8_t* source = rgb.data() + (size_t)y * packed;

				for (int x = 0; x < width; x++)
				{
					char* to = line.data() + x * BYTES_PER_PIXEL;
					const uint8_t* from = source + x * BYTES_PER_PIXEL;

					to[BITMAP_BLUE] = (char)from[BLUE];
					to[BITMAP_GREEN] = (char)from[GREEN];
					to[BITMAP_RED] = (char)from[RED];
				};

				out.write(line.data(), (std::streamsize)row);
			};

			return (bool)out;
		};

		#pragma endregion
	};

	#pragma region Lifetime

	Engine::Engine()
	{
		if (!glfwInit())
		{
			const char* reason = nullptr;
#ifndef __EMSCRIPTEN__
			// The web's GLFW has no glfwGetError.
			glfwGetError(&reason);
#endif
			std::cerr << "Engine: GLFW could not start: " << (reason ? reason : "no reason given") << std::endl;
		};

		window = OpenWindow(backend);

		// A window made for one API cannot be handed to the other.
		if (!window && backend == Backend::Vulkan)
		{
			std::cerr << "Engine: Vulkan could not start, so this runs on OpenGL" << std::endl;
			backend = Backend::OpenGL;
			window = OpenWindow(backend);
		};

		if (!window)
		{
			std::cerr << "Engine: could not open a window" << std::endl;
			return;
		};

		Renderer::current = renderer.get();

		// Ahead of the job workers, which are numbered from one.
		Profiler::NameThread("Main", 0);

		Input::Init();

		InitImGui();
	};

	GLFWwindow* Engine::OpenWindow(Backend api)
	{
		glfwDefaultWindowHints();
		renderer = Renderer::Create(api);

		if (!showWindow)
			glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);

		GLFWwindow* opened = glfwCreateWindow(SCR_WIDTH, SCR_HEIGHT, "", NULL, NULL);

		if (opened && renderer->Attach(opened))
			return opened;

		renderer.reset();

		if (opened)
			glfwDestroyWindow(opened);

		return nullptr;
	};

	Engine::~Engine()
	{
		Stop();

		// After the application is gone, since it holds what is released here.
		if (renderer)
		{
			ReleaseFrame();
			ComputeShader::ReleaseAll();
			FogOfWarHost::ReleaseAll();
			renderer->ShutdownImGui();
			ImGui::DestroyContext();

			Renderer::current = nullptr;
			renderer.reset();
		};

		glfwTerminate();
		window = nullptr;
	};

	const size_t Engine::GetUniqueID()
	{
		static std::atomic<size_t> id = 0;
		return id++;
	};

	#pragma endregion

	#pragma region Frame Loop

	void Engine::Start()
	{
#if __EMSCRIPTEN__
		emscripten_set_main_loop(renderFrame, 0, true);
#else
		while (!glfwWindowShouldClose(window))
			renderFrame();
#endif

		isRunning = false;
	};

	void Engine::Stop()
	{
		isRunning = false;

		if (window)
			glfwSetWindowShouldClose(window, true);
	}

	bool Engine::IsPolling()
	{
		return s_polling;
	};

	void Engine::PollEvents()
	{
		if (s_polling)
			return;

		s_polling = true;
		glfwPollEvents();
		s_polling = false;
	};

	void Engine::SetUpdateFunction(const Task& task)
	{
		std::lock_guard<std::recursive_mutex> lock(mutex);
		onUpdate = task;
	};

	void Engine::renderFrame()
	{
		{
			LOOM_STAGE("glfwPollEvents");
			PollEvents();
		};

		{
			LOOM_STAGE("Input::Tick");
			Input::Tick();
		};

		// First in the frame, so everything below reads the same delta and key presses.
		{
			LOOM_STAGE("Utilities::Tick");
			Utilities::Tick();
		};

		{
			LOOM_STAGE("Renderer::BeginFrame");
			renderer->BeginFrame();
		};

		{
			LOOM_STAGE("Renderer::Clear");
			renderer->Clear(clearColor, true);
		};

		{
			LOOM_STAGE("Engine::DoTasks");
			DoTasks();
		};

		{
			LOOM_STAGE("Engine::onUpdate");
			onUpdate();
		};

		// Before anything is drawn, so every view this frame sees the same data.
		{
			LOOM_STAGE("ComputeShader::RunAll");
			ComputeShader::RunAll();
		};

		if (updateScenes)
		{
			s_physicsTime += Time::DeltaTime();

			const int steps = Physics::TakeSteps(s_physicsTime);

			for (int step = 1; step <= steps; step++)
			{
				{
					LOOM_STAGE("Utilities::FixedUpdate");
					Utilities::FixedUpdate();
				};

				// The last step solves on its own thread while the GUI is built.
				for (auto& scene : Scene::allScenes)
					if (step < steps)
						scene->Physics();
					else scene->BeginPhysics();
			};
		};

#ifndef __EMSCRIPTEN__
		BuildImGui();
#endif

		{
			LOOM_STAGE("Simulation::EndAll");
			Simulation::EndAll();
		};

		if (updateScenes)
		{
			Scene::Update(Scene::allScenes);

			LOOM_STAGE("Utilities::Update");
			Utilities::Update();
		};

		{
			LOOM_STAGE("Audio::Tick");
			Audio::Tick();
		};

		if (renderScenes)
		{
			{
				LOOM_STAGE("Ui::BeginOverlay");
				Ui::BeginOverlay();
			};

			const glm::ivec2 size = renderer->TargetSize();
			const uint32_t frame = PixelShader::Any() ? Frame(size) : 0;

			if (!frame)
				ReleaseFrame();
			else
			{
				renderer->PushTarget(frame);
				renderer->Clear(clearColor, true);
				s_framePass.Begin();
			};

			for (auto& scene : Scene::allScenes)
				scene->Render();

			if (frame)
			{
				s_framePass.End();
				renderer->PopTarget();

				LOOM_STAGE("PixelPass::Draw");
				s_framePass.Draw(frame, size);
			};

			LOOM_STAGE("Ui::DrawOverlay");
			Ui::DrawOverlay();
		};

		// Over the scenes, which a game draws to the window itself.
#ifndef __EMSCRIPTEN__
		DrawImGui();
#endif

		{
			LOOM_STAGE("Renderer::EndFrame");
			renderer->EndFrame();
		};

		Profiler::EndFrame();
	};

	#pragma endregion

	#pragma region GUI

	void Engine::InitImGui()
	{
		// Setup Dear ImGui context
		IMGUI_CHECKVERSION();
		ImGui::CreateContext();
		ImGuiAutoscroll::Install();

		io = &ImGui::GetIO(); (void)io;

		io->ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;     // Enable Keyboard Controls
		io->ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;      // Enable Gamepad Controls
		io->ConfigFlags |= ImGuiConfigFlags_DockingEnable;         // Enable Docking

#ifndef __EMSCRIPTEN__
		// Not while hidden: a remembered dragged-out panel would show as a real window.
		if (showWindow)
		{
			io->ConfigFlags |= ImGuiConfigFlags_ViewportsEnable;   // Enable Multi-Viewport / Platform Windows
			io->ConfigViewportsNoAutoMerge = true;
		};
#endif

		// Setup Dear ImGui style
		ImGui::StyleColorsLight();

		// When viewports are enabled we tweak WindowRounding/WindowBg so platform windows can look identical to regular ones.
		ImGuiStyle& style = ImGui::GetStyle();
		if (io->ConfigFlags & ImGuiConfigFlags_ViewportsEnable)
		{
			style.WindowRounding = 0.0f;
			style.Colors[ImGuiCol_WindowBg].w = 1.0f;
		};

		renderer->InitImGui(Engine::window);
	};

	void Engine::BuildImGui()
	{
		LOOM_STAGE("Engine::BuildImGui");

		{
			LOOM_STAGE("Renderer::NewImGuiFrame");
			renderer->NewImGuiFrame();
		};

		if (onImGuiInput)
		{
			LOOM_STAGE("Engine::onImGuiInput");
			onImGuiInput();
		};

		{
			LOOM_STAGE("ImGui::NewFrame");
			ImGui::NewFrame();
		};

		if (onGui)
		{
			LOOM_STAGE("Engine::onGui");
			onGui();
		}
		else if (Engine::doGUI)
			for (auto& scene : Scene::allScenes)
			{
				if (ImGui::Begin(scene->NameAndID().c_str()))
				{
					LOOM_STAGE("GameObject::Gui");
					scene->root.Gui();
				};

				ImGui::End();
			};

		{
			LOOM_STAGE("ImGui::Render");
			ImGui::Render();
		};
	};

	void Engine::DrawImGui()
	{
		LOOM_STAGE("Engine::DrawImGui");

		{
			LOOM_STAGE("Renderer::RenderImGui");
			renderer->RenderImGui(ImGui::GetDrawData());
		};

		if (io->ConfigFlags & ImGuiConfigFlags_ViewportsEnable)
		{
			LOOM_STAGE("Renderer::RenderImGuiWindows");
			renderer->RenderImGuiWindows();
		};
	};

	void Engine::SetGuiFunction(const Task& task)
	{
		std::lock_guard<std::recursive_mutex> lock(mutex);
		onGui = task;
	};

	void Engine::SetImGuiInputFunction(const Task& task)
	{
		std::lock_guard<std::recursive_mutex> lock(mutex);
		onImGuiInput = task;
	};

	#pragma endregion

	#pragma region Tasks

	void Engine::QueueTask(const Task& task)
	{
		if (s_heldTasks != nullptr)
		{
			s_heldTasks->push_back(task);
			return;
		};

		std::lock_guard<std::recursive_mutex> lock(mutex);
		taskQueue.push(task);
	};

	std::vector<Task>* Engine::HoldTasks(std::vector<Task>* held)
	{
		return std::exchange(s_heldTasks, held);
	};

	void Engine::QueueTasks(std::vector<Task>& held)
	{
		std::lock_guard<std::recursive_mutex> lock(mutex);

		for (Task& task : held)
			taskQueue.push(std::move(task));

		held.clear();
	};

	void Engine::DoTasks() noexcept
	{
		if (Lane::OnOne() || Lane::AnyBusy())
			return;

		// A task may take away what a step begun is solving against.
		try
		{
			Simulation::EndAll();
		}
		catch (const std::exception& error)
		{
			std::cerr << "Simulation::EndAll threw: " << error.what() << std::endl;
		}
		catch (...)
		{
			std::cerr << "Simulation::EndAll threw an unknown exception" << std::endl;
		};

		// Run outside the lock, so a task can queue more work that drains here too.
		while (true)
		{
			Task task;

			{
				std::lock_guard<std::recursive_mutex> lock(mutex);

				if (taskQueue.empty())
					return;

				task = taskQueue.front();
				taskQueue.pop();
			};

			// An escaping exception would take the whole application down.
			try
			{
				task();
			}
			catch (const std::exception& e)
			{
				std::cerr << "Queued task threw: " << e.what() << std::endl;
			}
			catch (...)
			{
				std::cerr << "Queued task threw an unknown exception" << std::endl;
			};
		};
	};

	#pragma endregion

	#pragma region Capture

	void Engine::CaptureFrame(const std::string& path, const std::optional<Region>& region)
	{
		renderer->Capture(
			[path, region](int width, int height, const std::vector<uint8_t>& captured)
			{
				const std::vector<uint8_t> cut = region ? Crop(*region, width, height, captured) : std::vector<uint8_t>{ };
				const std::vector<uint8_t>& rgb = region ? cut : captured;

				if (width <= 0 || height <= 0)
					std::cerr << "Nothing to capture: " << (region ? "the region is outside the window" : "the window has no size") << std::endl;
				else if (!WriteBitmap(path, width, height, rgb))
					std::cerr << "Could not write " << path << std::endl;
			});
	};

	std::vector<uint8_t> Engine::Crop(const Region& region, int& width, int& height, const std::vector<uint8_t>& rgb)
	{
		const int left = std::clamp(region.x, 0, width);
		const int right = std::clamp(region.x + region.width, left, width);
		const int top = std::clamp(region.y, 0, height);
		const int bottom = std::clamp(region.y + region.height, top, height);
		const size_t row = (size_t)(right - left) * BYTES_PER_PIXEL;

		std::vector<uint8_t> cut(row * (bottom - top));

		// Rows run from the bottom up, so the region's lowest comes first.
		for (int y = 0; y < bottom - top; y++)
			std::copy_n(rgb.data() + ((size_t)(height - bottom + y) * width + left) * BYTES_PER_PIXEL, row, cut.data() + y * row);

		width = right - left;
		height = bottom - top;

		return cut;
	};

	#pragma endregion
};
