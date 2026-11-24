#ifndef __EMSCRIPTEN__

#include "GlslCompiler.h"

#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#include <glslang/SPIRV/GlslangToSpv.h>

#include <memory>


namespace Loom::Glsl
{
	namespace
	{
		constexpr int GLSL_VERSION = 460;

		// The Vulkan GLSL semantics glslang compiles to (the VULKAN macro's value).
		constexpr int VULKAN_INPUT_VERSION = 100;

		const char* const VERSION_LINE = "#version 460 core\n";

		// Undoes the flipped viewport's reversal of screen y; #line keeps GL's line numbers.
		const char* const FRAGMENT_PRELUDE =
			"layout(constant_id = 0) const float loom_FlipY = 1.0;\n"
			"#define dFdy(p) (loom_FlipY * dFdy(p))\n"
			"#define dFdyFine(p) (loom_FlipY * dFdyFine(p))\n"
			"#define dFdyCoarse(p) (loom_FlipY * dFdyCoarse(p))\n"
			"#line 2\n";

		// glslang wants this once before anything else and once after.
		struct Process
		{
			Process() { glslang::InitializeProcess(); };
			~Process() { glslang::FinalizeProcess(); };
		};
	};

	namespace
	{
		struct StageSource
		{
			EShLanguage stage;
			std::string text;
		};

		// One stage's SPIR-V goes where its place in the list says.
		Program Build(const std::vector<StageSource>& stages)
		{
			static const Process process;

			const EShMessages messages = (EShMessages)(EShMsgSpvRules | EShMsgVulkanRules);

			std::vector<std::unique_ptr<glslang::TShader>> shaders;

			glslang::TProgram linked;
			Program program;
			bool parsed = true;

			for (const StageSource& stage : stages)
			{
				shaders.push_back(std::make_unique<glslang::TShader>(stage.stage));
				glslang::TShader& shader = *shaders.back();
				const char* text = stage.text.c_str();

				shader.setStrings(&text, 1);
				shader.setEnvInput(glslang::EShSourceGlsl, stage.stage, glslang::EShClientVulkan, VULKAN_INPUT_VERSION);
				shader.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_3);
				shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_6);
				shader.setEnvInputVulkanRulesRelaxed();
				shader.setAutoMapBindings(true);
				shader.setAutoMapLocations(true);
				shader.setGlobalUniformSet(0);
				shader.setGlobalUniformBinding(DEFAULT_BLOCK_BINDING);

				const bool stageParsed = shader.parse(GetDefaultResources(), GLSL_VERSION, false, messages);

				program.log += shader.getInfoLog();
				parsed = parsed && stageParsed;

				linked.addShader(&shader);
			};

			if (!parsed)
				return program;

			if (!linked.link(messages) || !linked.mapIO())
			{
				program.log += linked.getInfoLog();
				return program;
			};

			for (size_t i = 0; i < stages.size(); i++)
				glslang::GlslangToSpv(*linked.getIntermediate(stages[i].stage), program.spirv[i]);

			program.compiled = true;

			return program;
		};
	};

	Program Compile(const std::string& vertex, const std::string& fragment)
	{
		return Build(
		{
			{ EShLangVertex, VERSION_LINE + vertex },
			{ EShLangFragment, VERSION_LINE + std::string(FRAGMENT_PRELUDE) + fragment },
		});
	};

	Program CompileCompute(const std::string& source)
	{
		return Build({ { EShLangCompute, VERSION_LINE + source } });
	};
};

#endif
