#include "doctest.h"

#include "Test Support.h"

#include "Shaders.h"

#include <algorithm>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>


#pragma region Helpers

namespace
{
	const std::string FRAGMENT =
		"// ===FRAGMENT===\n"
		"out vec4 FragColor;\n"
		"void main() { FragColor = vec4(1.0); }\n";

	const std::string COMPUTE =
		"// ===COMPUTE===\n"
		"layout(local_size_x = 4) in;\n"
		"layout(std430) buffer Values { float values[]; };\n"
		"void main() { values[gl_GlobalInvocationID.x] *= 2.0; }\n";

	const std::string VERTEX =
		"// ===VERTEX===\n"
		"layout(location = 0) in vec3 aPos;\n"
		"uniform mat4 u_model;\n"
		"void main() { gl_Position = u_model * vec4(aPos, 1.0); }\n";

	size_t Count(const std::string& text, const std::string& part)
	{
		size_t count = 0;

		for (size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + part.size()))
			count++;

		return count;
	};
};

#pragma endregion


TEST_SUITE("Shader")
{
	// Shader compiles on construction, so only source loading runs without a context.

	#pragma region Registry

	TEST_CASE("the shader registry starts out without a bogus path in it")
	{
		CHECK_FALSE(Loom::Shader::shaders.contains("no such shader.shader"));
	};

	TEST_CASE("a shader linked by one renderer is linked again by the next, and leaves the next one's programs alone when it goes")
	{
		const std::string name = "linked per renderer";

		std::optional<Loom::Shader> first;

		{
			const LoomTests::RecordingRenderer renderer;
			std::istringstream source(VERTEX + FRAGMENT);
			first.emplace(name, source);
		};

		const LoomTests::RecordingRenderer renderer;
		std::istringstream source(VERTEX + FRAGMENT);
		const Loom::Shader second(name, source);

		REQUIRE(renderer.programs.contains(name));
		CHECK(second.id == renderer.programs.at(name));

		first.reset();

		CHECK(renderer.deleted.empty());
		CHECK(Loom::Shader::shaders.contains(name));
	};

	#pragma endregion

	#pragma region Check

#ifndef __EMSCRIPTEN__
	// The native build fails in the ifstream before GL; the web fetch needs a browser.
	TEST_CASE("constructing a Shader from a missing file throws")
	{
		CHECK_THROWS_AS(
			Loom::Shader("this file does not exist.shader"),
			std::runtime_error);
	};

	TEST_CASE("a failed compile does not leave the path in the registry")
	{
		const std::string missing = "another missing shader.shader";

		try { Loom::Shader shader(missing); }
		catch (const std::runtime_error&) { };

		CHECK_FALSE(Loom::Shader::shaders.contains(missing));
	};

	// The id compiles from the raw argument, so "Loom" and "Loom.shader" are two shaders.
	TEST_CASE("both spellings of a shader path fail the same way when the file is missing")
	{
		CHECK_THROWS_AS(Loom::Shader("missing"), std::runtime_error);
		CHECK_THROWS_AS(Loom::Shader("missing.shader"), std::runtime_error);
	};

	TEST_CASE("Check has nothing to say about a shader that compiles")
	{
		const std::string text =
			"// ===VERTEX===\n"
			"layout(location = 0) in vec3 aPos;\n"
			"uniform mat4 u_viewProjection;\n"
			"uniform mat4 u_model;\n"
			"out vec4 v_lightSpace;\n"
			"void main()\n"
			"{\n"
			"\tvec4 world = u_model * vec4(aPos, 1.0);\n"
			"\tv_lightSpace = LoomLightSpace(world);\n"
			"\tgl_Position = u_viewProjection * world;\n"
			"}\n"
			"// ===FRAGMENT===\n"
			"in vec4 v_lightSpace;\n"
			"out vec4 FragColor;\n"
			"void main()\n"
			"{\n"
			"\tFragColor = vec4(LoomLight(vec3(0.0, 1.0, 0.0), v_lightSpace), 1.0);\n"
			"}\n";

		CHECK(Loom::Shader::Check(text).empty());
	};

	TEST_CASE("Check puts an error on the line of the file it is on")
	{
		const std::string text =
			"// A comment above the sections.\n"
			"// ===VERTEX===\n"
			"layout(location = 0) in vec3 aPos;\n"
			"void main() { gl_Position = vec4(aPos, 1.0); }\n"
			"// ===FRAGMENT===\n"
			"out vec4 FragColor;\n"
			"void main()\n"
			"{\n"
			"\tFragColor = undeclaredColour;\n"
			"}\n";

		const std::vector<Loom::ShaderMessage> messages = Loom::Shader::Check(text);

		REQUIRE_FALSE(messages.empty());
		CHECK(messages[0].error);
		CHECK(messages[0].text.find("undeclaredColour") != std::string::npos);

		for (const Loom::ShaderMessage& message : messages)
			CHECK(message.line == 9);
	};

	TEST_CASE("Check reports a mistake in COMMON once, though both stages have it")
	{
		const std::string text =
			"// ===COMMON===\n"
			"const float scale = undeclaredScale;\n"
			"// ===VERTEX===\n"
			"void main() { gl_Position = vec4(scale); }\n"
			"// ===FRAGMENT===\n"
			"out vec4 FragColor;\n"
			"void main() { FragColor = vec4(scale); }\n";

		const std::vector<Loom::ShaderMessage> messages = Loom::Shader::Check(text);

		const auto undeclared = [](const Loom::ShaderMessage& message) { return message.text.find("undeclaredScale") != std::string::npos; };

		CHECK(std::count_if(messages.begin(), messages.end(), undeclared) == 1);

		for (const Loom::ShaderMessage& message : messages)
			CHECK(message.line == 2);
	};

	TEST_CASE("Check reports a stage with no main against no line")
	{
		const std::string text =
			"// ===VERTEX===\n"
			"void main() { gl_Position = vec4(0.0); }\n"
			"// ===FRAGMENT===\n"
			"out vec4 FragColor;\n";

		const std::vector<Loom::ShaderMessage> messages = Loom::Shader::Check(text);

		REQUIRE_FALSE(messages.empty());
		CHECK(messages[0].error);
		CHECK(messages[0].line == 0);
	};

	TEST_CASE("Check compiles a shaded shader with its shadow pass as the engine would, settings left out")
	{
		CHECK(Loom::Shader::Check("// ===SETTINGS===\nshading = on\nshadows = on\n" + VERTEX + FRAGMENT).empty());
	};

	TEST_CASE("Check puts a mistake in a shaded stage on the file's line, past the code shading adds")
	{
		const std::string text =
			"// ===SETTINGS===\n"
			"shading = on\n"
			"// ===FRAGMENT===\n"
			"out vec4 FragColor;\n"
			"void main() { FragColor = vec4(missingTint); }\n";

		const std::vector<Loom::ShaderMessage> messages = Loom::Shader::Check(text);

		REQUIRE_FALSE(messages.empty());
		CHECK(messages[0].text.find("missingTint") != std::string::npos);

		for (const Loom::ShaderMessage& message : messages)
			CHECK(message.line == 5);
	};

	// Renaming a main written over two lines keeps both, or every line after
	// it would be numbered one short.
	TEST_CASE("Check numbers the lines after a main split over two as the file does")
	{
		const std::string text =
			"// ===SETTINGS===\n"
			"shading = on\n"
			"// ===FRAGMENT===\n"
			"out vec4 FragColor;\n"
			"void\n"
			"main()\n"
			"{\n"
			"\tFragColor = vec4(missingTint);\n"
			"}\n";

		const std::vector<Loom::ShaderMessage> messages = Loom::Shader::Check(text);

		REQUIRE_FALSE(messages.empty());

		for (const Loom::ShaderMessage& message : messages)
			CHECK(message.line == 8);
	};

	TEST_CASE("Check puts a mistake in a compute stage on the file's line")
	{
		const std::vector<Loom::ShaderMessage> messages = Loom::Shader::Check(COMPUTE + "nothing;\n");

		REQUIRE_FALSE(messages.empty());
		CHECK(messages[0].error);
		CHECK(messages[0].line == 5);
	};

	TEST_CASE("Check has nothing to say about a compute shader that compiles")
	{
		CHECK(Loom::Shader::Check(COMPUTE).empty());
	};

	TEST_CASE("Check refuses what compiles but no backend can bind, against no line")
	{
		const std::string writableVertexBlock =
			"// ===VERTEX===\n"
			"layout(std430) buffer Positions { vec4 positions[]; };\n"
			"void main() { positions[0] = vec4(1.0); gl_Position = positions[0]; }\n"
			+ FRAGMENT;

		const std::string floatImage =
			"// ===COMPUTE===\n"
			"layout(local_size_x = 1) in;\n"
			"layout(rgba32f) writeonly uniform image2D u_image;\n"
			"void main() { imageStore(u_image, ivec2(0), vec4(1.0)); }\n";

		for (const std::string& text : { writableVertexBlock, floatImage })
		{
			const std::vector<Loom::ShaderMessage> messages = Loom::Shader::Check(text);

			REQUIRE(messages.size() == 1);
			CHECK(messages[0].error);
			CHECK(messages[0].line == 0);
		};
	};

	TEST_CASE("Check reports a setting it does not know against no line")
	{
		const std::vector<Loom::ShaderMessage> messages = Loom::Shader::Check("// ===SETTINGS===\nglow = on\n" + FRAGMENT);

		REQUIRE(messages.size() == 1);
		CHECK(messages[0].error);
		CHECK(messages[0].line == 0);
	};
#endif

	#pragma endregion

	#pragma region Shading

	TEST_CASE("Shader is a plain resource handle, not a component")
	{
		// Materials hold a Shader*; a shader is not attached to a GameObject and
		// has no lifecycle callbacks of its own.
		CHECK(std::is_final_v<Loom::Shader>);

		// ~Shader deletes its program, so a copy would delete it twice; nothing stops one.
		CHECK(std::is_copy_constructible_v<Loom::Shader>);
		CHECK_FALSE(std::is_copy_assignable_v<Loom::Shader>);
	};

	TEST_CASE("a file with only a fragment stage is given the engine's vertex stage, and nothing else")
	{
		const Loom::Shader::Stages stages = Loom::Shader::Assemble(FRAGMENT);

		CHECK(stages.vertex.find("gl_Position = u_viewProjection * u_model * vec4(aPos, 1.0);") != std::string::npos);
		CHECK(stages.fragment == "#line 2 0\nout vec4 FragColor;\nvoid main() { FragColor = vec4(1.0); }\n");
		CHECK(stages.shadowVertex.empty());
		CHECK(stages.shadowFragment.empty());
		CHECK_FALSE(stages.settings.shading);
		CHECK_FALSE(stages.settings.shadows);
	};

	TEST_CASE("with its settings off, a file's stages compile as written")
	{
		const Loom::Shader::Stages stages = Loom::Shader::Assemble(
			"// ===SETTINGS===\n"
			"// Nothing on yet.\n"
			"shading = off\n"
			"\n" +
			VERTEX + FRAGMENT);

		CHECK(stages.vertex == "#line 6 0\nlayout(location = 0) in vec3 aPos;\nuniform mat4 u_model;\nvoid main() { gl_Position = u_model * vec4(aPos, 1.0); }\n");
		CHECK(stages.fragment == "#line 10 0\nout vec4 FragColor;\nvoid main() { FragColor = vec4(1.0); }\n");
	};

	TEST_CASE("shading wraps each stage's main and lights the colour the fragment stage writes")
	{
		const Loom::Shader::Stages stages = Loom::Shader::Assemble("// ===SETTINGS===\nshading = on\n" + VERTEX + FRAGMENT);

		CHECK(stages.settings.shading);

		// The stage's own main still runs, first.
		CHECK(stages.vertex.find("void loom_main() { gl_Position") != std::string::npos);
		CHECK(stages.vertex.find("out vec3 loom_World;") != std::string::npos);
		CHECK(stages.fragment.find("void loom_main() { FragColor") != std::string::npos);
		CHECK(stages.fragment.find("FragColor.rgb *= LoomLight(loom_normal);") != std::string::npos);

		// Lit by the mesh's normals when it has them, by each face's own when not.
		CHECK(stages.vertex.find("loom_Normal = transpose(inverse(mat3(u_model))) * aNormal;") != std::string::npos);
		CHECK(stages.fragment.find("dot(loom_Normal, loom_Normal) > 0.0 ? normalize(loom_Normal) : loom_face") != std::string::npos);

		// Calling LoomLight brings the light's GLSL in.
		CHECK(stages.fragment.find("uniform vec3 u_lightDirection;") != std::string::npos);

		// What the stage declares itself is not declared again.
		CHECK(Count(stages.vertex, "in vec3 aPos;") == 1);
		CHECK(Count(stages.vertex, "uniform mat4 u_model;") == 1);

		CHECK(stages.vertex.find("loom_LightSpace") == std::string::npos);
		CHECK(stages.shadowVertex.empty());
	};

	TEST_CASE("shading a vertex stage that never declared its inputs declares them")
	{
		const Loom::Shader::Stages stages = Loom::Shader::Assemble(
			"// ===SETTINGS===\nshading = on\n"
			"// ===VERTEX===\nvoid main() { gl_Position = vec4(0.0); }\n" +
			FRAGMENT);

		CHECK(Count(stages.vertex, "layout(location = 0) in vec3 aPos;") == 1);
		CHECK(Count(stages.vertex, "layout(location = 2) in vec3 aNormal;") == 1);
		CHECK(Count(stages.vertex, "uniform mat4 u_model;") == 1);
	};

	TEST_CASE("shadows add a shadow pass made of the vertex stage, and shade by the shadow map")
	{
		const Loom::Shader::Stages stages = Loom::Shader::Assemble("// ===SETTINGS===\nshading = on\nshadows = on\n" + FRAGMENT);

		CHECK(stages.vertex.find("loom_LightSpace = LoomLightSpace(loom_world);") != std::string::npos);
		CHECK(stages.vertex.find("uniform mat4 u_lightViewProjection;") != std::string::npos);
		// LoomLight offsets the lookup along the normal that lights the fragment, face or vertex.
		CHECK(stages.fragment.find("FragColor.rgb *= LoomLight(loom_normal, loom_LightSpace);") != std::string::npos);
		CHECK(stages.fragment.find("LoomLightSpace(vec4(loom_World") == std::string::npos);
		CHECK(Count(stages.fragment, "uniform mat4 u_lightViewProjection;") == 1);

		// The pass is the vertex stage as it was before shading wrapped it.
		CHECK(stages.shadowVertex.find("void main()\n{\n\tgl_Position = u_viewProjection * u_model") != std::string::npos);
		CHECK(stages.shadowVertex.find("loom_") == std::string::npos);
		CHECK(stages.shadowFragment.find("void main()") != std::string::npos);
	};

	TEST_CASE("a fragment stage that calls LoomLight is not shaded a second time")
	{
		const std::string selfLit = "// ===FRAGMENT===\nout vec4 FragColor;\nvoid main() { FragColor = vec4(vec3(1.0) * LoomLight(vec3(0.0, 1.0, 0.0)), 1.0); }\n";

		for (const std::string extra : { "", "shadows = on\n" })
		{
			INFO("settings: ", extra);

			const Loom::Shader::Stages on = Loom::Shader::Assemble("// ===SETTINGS===\nshading = on\n" + extra + VERTEX + selfLit);
			const Loom::Shader::Stages off = Loom::Shader::Assemble("// ===SETTINGS===\nshading = off\n" + extra + VERTEX + selfLit);

			CHECK(on.vertex == off.vertex);
			CHECK(on.fragment == off.fragment);
			CHECK(on.vertex.find("loom_main") == std::string::npos);
			CHECK(on.fragment.find("loom_main") == std::string::npos);
			CHECK(on.vertex.find("loom_World") == std::string::npos);
			CHECK(on.fragment.find("loom_World") == std::string::npos);
		};
	};

	TEST_CASE("a fragment stage that does not call LoomLight is still lit by the engine")
	{
		const Loom::Shader::Stages stages = Loom::Shader::Assemble("// ===SETTINGS===\nshading = on\n" + VERTEX + FRAGMENT);

		CHECK(stages.fragment.find("FragColor.rgb *= LoomLight(") != std::string::npos);
		CHECK(stages.vertex.find("loom_main") != std::string::npos);
	};

	TEST_CASE("a transparent shader's shadow pass runs its fragment stage and dithers out by its alpha")
	{
		const std::string source = "// ===SETTINGS===\nshading = on\nshadows = on\ntransparency = on\n" + FRAGMENT;
		const Loom::Shader::Stages stages = Loom::Shader::Assemble(source);

		CHECK(stages.shadowFragment.find("FragColor = vec4(1.0);") != std::string::npos);
		CHECK(stages.shadowFragment.find("out vec4 FragColor;") == std::string::npos);
		CHECK(stages.shadowFragment.find("if (LoomDitheredOut(FragColor.a))") != std::string::npos);
#ifndef __EMSCRIPTEN__
		CHECK(Loom::Shader::Check(source).empty());
#endif
	};

	TEST_CASE("a transparent shader's shadow pass drops the layout qualifier along with the out")
	{
		const std::string source =
			"// ===SETTINGS===\nshadows = on\ntransparency = on\n"
			"// ===FRAGMENT===\n"
			"layout(location = 0) out vec4 FragColor;\n"
			"void main() { FragColor = vec4(1.0); }\n";

		CHECK(Loom::Shader::Assemble(source).shadowFragment.find("layout(location = 0)") == std::string::npos);
#ifndef __EMSCRIPTEN__
		CHECK(Loom::Shader::Check(source).empty());
#endif
	};

	TEST_CASE("shadows without shading cast them, and leave the colour as written")
	{
		const Loom::Shader::Stages stages = Loom::Shader::Assemble("// ===SETTINGS===\nshadows = on\n" + FRAGMENT);

		CHECK(stages.fragment == "#line 4 0\nout vec4 FragColor;\nvoid main() { FragColor = vec4(1.0); }\n");
		CHECK_FALSE(stages.shadowVertex.empty());
	};

	TEST_CASE("shading a stage it has nothing to add to is refused")
	{
		// No colour to light.
		CHECK_THROWS_AS(
			Loom::Shader::Assemble("// ===SETTINGS===\nshading = on\n// ===FRAGMENT===\nvoid main() { }\n"),
			std::runtime_error);

		// No main to call.
		CHECK_THROWS_AS(
			Loom::Shader::Assemble("// ===SETTINGS===\nshading = on\n// ===VERTEX===\nfloat Helper() { return 1.0; }\n" + FRAGMENT),
			std::runtime_error);
	};

	TEST_CASE("a settings line that is not a setting is refused")
	{
		for (const char* line : { "bloom = on\n", "shading = maybe\n", "shading on\n" })
			CHECK_THROWS_AS(Loom::Shader::Assemble(std::string("// ===SETTINGS===\n") + line + FRAGMENT), std::runtime_error);

		// The same words outside the section are the stages' business.
		CHECK_NOTHROW(Loom::Shader::Assemble("bloom = on\n" + FRAGMENT));
	};

	#pragma endregion

	#pragma region Pixel Shaders

	TEST_CASE("a .shader file's pixel pass section is refused, since a pass is a .loompixel file of its own")
	{
		CHECK_THROWS_AS(
			Loom::Shader::Assemble(FRAGMENT + "// ===PIXEL PASS===\nout vec4 PassColour;\nvoid main() { PassColour = vec4(1.0); }\n"),
			std::runtime_error);
	};

	TEST_CASE("a pixel shader is a file with the .loompixel extension, in any case")
	{
		CHECK(Loom::Shader::IsPixel("Assets/Inked.loompixel"));
		CHECK(Loom::Shader::IsPixel("Assets/Inked.LoomPixel"));
		CHECK_FALSE(Loom::Shader::IsPixel("Assets/Inked.shader"));
		CHECK_FALSE(Loom::Shader::IsPixel("Assets/loompixel"));
	};

	TEST_CASE("a pixel shader gets each kernel it names once, and its global kernels filled in for the pixel before its main runs")
	{
		const Loom::Shader::PixelStages stages = Loom::Shader::AssemblePixel(
			"out vec4 PassColour;\n"
			"PixelKernel_3x3 around;\n"
			"void main()\n"
			"{\n"
			"\tNormalKernel_3x3 normals = LoomNormalKernel_3x3(LoomScreenPixel());\n"
			"\tPixelKernel_3x3 again = LoomPixelKernel_3x3(LoomScreenPixel());\n"
			"\tPassColour = around.centre + again.centre + vec4(normals.centre, 0.0);\n"
			"}\n");

		CHECK(Count(stages.fragment, "struct PixelKernel_3x3") == 1);
		CHECK(Count(stages.fragment, "struct NormalKernel_3x3") == 1);
		CHECK(Count(stages.fragment, "struct PositionKernel") == 0);
		CHECK(Count(stages.fragment, "const float LOOM_WEIGHTS_3x3[9]") == 1);
		CHECK(Count(stages.fragment, "around = LoomPixelKernel_3x3(loom_pixel);") == 1);
		CHECK(Count(stages.fragment, "again = LoomPixelKernel_3x3(loom_pixel);") == 0);
		CHECK(stages.fragment.find("around = LoomPixelKernel_3x3(loom_pixel);") < stages.fragment.find("\tloom_main();"));
		CHECK(stages.fragment.find("PassColour.a = 1.0;") > stages.fragment.find("\tloom_main();"));
		CHECK(stages.vertex.find("loom_InverseViewProjection") != std::string::npos);
	};

	TEST_CASE("a kernel's weights are the binomial ones, which sum to one, about its centre")
	{
		const Loom::Shader::PixelStages stages = Loom::Shader::AssemblePixel(
			"out vec4 PassColour;\n"
			"PixelKernel_3x1 around;\n"
			"void main() { PassColour = around.centre; }\n");

		CHECK(stages.fragment.find("float[3](0.25, 0.5, 0.25)") != std::string::npos);
		CHECK(stages.fragment.find("ivec2(i % 3 - 1, i / 3 - 0)") != std::string::npos);
	};

	TEST_CASE("a kernel's size run straight onto its kind declares no kernel")
	{
		const Loom::Shader::PixelStages stages = Loom::Shader::AssemblePixel(
			"out vec4 PassColour;\n"
			"PixelKernel3x3 around;\n"
			"void main() { PassColour = vec4(1.0); }\n");

		CHECK(Count(stages.fragment, "struct PixelKernel") == 0);
	};

	TEST_CASE("a kernel with no centre, or too big, is refused")
	{
		for (const char* kernel : { "PixelKernel_4x4", "NormalKernel_3x2", "PositionKernel_17x17" })
			CHECK_THROWS_AS(
				Loom::Shader::AssemblePixel(
					std::string("out vec4 PassColour;\n") + kernel +
					" around;\nvoid main() { PassColour = vec4(1.0); }\n"),
				std::runtime_error);
	};

	TEST_CASE("a pixel shader that writes no colour is refused")
	{
		CHECK_THROWS_AS(Loom::Shader::AssemblePixel("void main() { }\n"), std::runtime_error);
	};

#ifndef __EMSCRIPTEN__
	TEST_CASE("CheckPixel compiles a pixel shader with every kind of kernel, and the scene's own uniforms declared again")
	{
		const std::string text =
			"uniform sampler2D u_scene;\n"
			"out vec4 PassColour;\n"
			"PixelKernel_5x5 around;\n"
			"// PositionKernel_4x4 in a comment is no kernel.\n"
			"float Strength() { return 0.5; }\n"
			"void main()\n"
			"{\n"
			"\tNormalKernel_3x3 normals = LoomNormalKernel_3x3(LoomScreenPixel());\n"
			"\tPositionKernel_3x3 positions = LoomPositionKernel_3x3(LoomScreenPixel());\n"
			"\tvec4 blurred = vec4(0.0);\n"
			"\tfor (int i = 0; i < around.count; i++)\n"
			"\t\tblurred += around.pixels[i] * around.weights[i];\n"
			"\tfloat edge = 1.0 - dot(normals.centre, normals.normals[0]);\n"
			"\tPassColour = blurred * edge * Strength() + vec4(positions.centre * LoomSceneDepth(LoomScreenPixel()), 0.0);\n"
			"}\n";

		CHECK(Loom::Shader::CheckPixel(text).empty());
	};

	TEST_CASE("CheckPixel puts a mistake on the file's line, past the code the pass adds")
	{
		const std::string text =
			"out vec4 PassColour;\n"
			"PixelKernel_3x3 around;\n"
			"void main()\n"
			"{\n"
			"\tPassColour = undeclaredColour;\n"
			"}\n";

		const std::vector<Loom::ShaderMessage> messages = Loom::Shader::CheckPixel(text);

		REQUIRE_FALSE(messages.empty());
		CHECK(messages[0].text.find("undeclaredColour") != std::string::npos);

		for (const Loom::ShaderMessage& message : messages)
			CHECK(message.line == 5);
	};

	TEST_CASE("CheckPixel reports a pixel shader it cannot assemble against no line")
	{
		const std::vector<Loom::ShaderMessage> messages = Loom::Shader::CheckPixel("void main() { }\n");

		REQUIRE(messages.size() == 1);
		CHECK(messages[0].line == 0);
	};
#endif

	#pragma endregion

	#pragma region UV Layers

	TEST_CASE("a vertex stage's UV layer reads its fields from raw words, past four of them in a second attribute")
	{
		const std::string source =
			"// ===VERTEX===\n"
			"layout(location = 0) in vec3 aPos;\n"
			"UV_1<float weight, bool lit, ivec3 cell>;\n"
			"UV_4<vec2>;\n"
			"out vec4 v_color;\n"
			"void main() { v_color = vec4(UV_1.weight, UV_1.lit ? 1.0 : 0.0, float(UV_1.cell.z), UV_4.y); gl_Position = vec4(aPos, 1.0); }\n" +
			FRAGMENT;

		const Loom::Shader::Stages stages = Loom::Shader::Assemble(source);

		CHECK(stages.vertex.find("layout(location = 4) in uvec4 loom_UV_1_0;\n") != std::string::npos);
		CHECK(stages.vertex.find("layout(location = 5) in uvec4 loom_UV_1_1;\n") != std::string::npos);
		CHECK(stages.vertex.find("layout(location = 6) in uvec4 loom_UV_4_0;\n") != std::string::npos);
		CHECK(stages.vertex.find("struct loom_UVLayer1 { float weight; bool lit; ivec3 cell; };") != std::string::npos);
		CHECK(stages.vertex.find(
			"#define UV_1 loom_UVLayer1(uintBitsToFloat(loom_UV_1_0.x), (loom_UV_1_0.y != 0u), "
			"ivec3(int(loom_UV_1_0.z), int(loom_UV_1_0.w), int(loom_UV_1_1.x)))\n") != std::string::npos);
		CHECK(stages.vertex.find("#define UV_4 vec2(uintBitsToFloat(loom_UV_4_0.x), uintBitsToFloat(loom_UV_4_0.y))\n") != std::string::npos);

		// The lines after a declaration keep their numbers in the file.
		CHECK(stages.vertex.find("#line 4 0\nlayout(location = 6)") != std::string::npos);
		CHECK(stages.vertex.find("#line 5 0\nout vec4 v_color;") != std::string::npos);
#ifndef __EMSCRIPTEN__
		CHECK(Loom::Shader::Check(source).empty());
#endif
	};

	TEST_CASE("a UV layer declared wrongly is refused")
	{
		const std::string wrong[] = {
			"UV_1<double weight>;\n",
			"UV_1<vec5>;\n",
			"UV_1<float weight, vec3>;\n",
			"UV_1<float, vec3>;\n",
			"UV_1<>;\n",
			"UV_1<float>;\nUV_1<int>;\n",
			"UV_1<vec4 a, vec4 b, vec4 c, vec4 d>;\nUV_2<vec4 a, vec4 b, vec4 c, float d>;\n",
		};

		for (const std::string& declared : wrong)
			CHECK_THROWS_AS(Loom::Shader::Assemble("// ===VERTEX===\n" + declared + "void main() { }\n" + FRAGMENT), std::runtime_error);

		// Seven attributes' worth is as many as a stage reads.
		CHECK_NOTHROW(Loom::Shader::Assemble("// ===VERTEX===\nUV_1<vec4 a, vec4 b, vec4 c, vec4 d>;\nUV_2<vec4 a, vec4 b, vec4 c>;\nvoid main() { }\n" + FRAGMENT));

		// A fragment stage's UV_ is its own business.
		const Loom::Shader::Stages stages = Loom::Shader::Assemble(VERTEX + "// ===FRAGMENT===\nUV_1<double weight>;\nvoid main() { }\n");

		CHECK(stages.fragment.find("UV_1<double weight>;") != std::string::npos);
	};

	#pragma endregion

	TEST_CASE("a file with a COMPUTE section is that stage with COMMON in front, and no draw stages")
	{
		const Loom::Shader::Stages stages = Loom::Shader::Assemble("// ===COMMON===\nconst float SCALE = 2.0;\n" + COMPUTE);

		CHECK(stages.compute.find("const float SCALE") < stages.compute.find("void main"));
		CHECK(stages.vertex.empty());
		CHECK(stages.fragment.empty());
		CHECK(stages.shadowVertex.empty());
	};

	TEST_CASE("a COMPUTE section beside a VERTEX or FRAGMENT one is refused")
	{
		CHECK_THROWS_AS(Loom::Shader::Assemble(COMPUTE + FRAGMENT), std::runtime_error);
		CHECK_THROWS_AS(Loom::Shader::Assemble(VERTEX + COMPUTE), std::runtime_error);
	};
};
