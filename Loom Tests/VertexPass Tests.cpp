#include "doctest.h"

#include "OpenGL.h"

#include "Render Support.h"
#include "Test Support.h"

#include "Renderer.h"

#include <bit>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

using LoomTests::RecordingRenderer;


#pragma region Helpers

namespace
{
	constexpr uint32_t LAYER = 1;
	constexpr uint32_t OTHER_LAYER = 3;
	constexpr uint32_t LAYER_WORDS = 2;
	constexpr float TEXEL = 0.25f;
	constexpr float SCALE = 2.0f;
	constexpr float MARKER = 0.5f;

	// The first word is where the vertex lies across the window, the second the
	// data texture's first texel times a uniform.
	const std::string PASS =
		"uniform sampler2D u_data;\n"
		"uniform float u_scale;\n"
		"uvec4 VertexPass(vec3 position, uvec4 words)\n"
		"{\n"
		"	float texel = texelFetch(u_data, ivec2(0, 0), 0).r;\n"
		"	return uvec4(floatBitsToUint(position.x * 0.5 + 0.5), floatBitsToUint(texel * u_scale), 7u, 7u);\n"
		"}\n";

	// Layer 1's words as red and green, layer 3's as blue.
	const std::string VERTEX =
		"layout(location = 0) in vec3 aPos;\n"
		"layout(location = 4) in uvec4 loom_UV_1_0;\n"
		"layout(location = 5) in uvec4 loom_UV_3_0;\n"
		"out vec3 v_color;\n"
		"void main()\n"
		"{\n"
		"	v_color = vec3(uintBitsToFloat(loom_UV_1_0.x), uintBitsToFloat(loom_UV_1_0.y), uintBitsToFloat(loom_UV_3_0.x));\n"
		"	gl_Position = vec4(aPos, 1.0);\n"
		"}\n";

	const std::string FRAGMENT =
		"in vec3 v_color;\n"
		"out vec4 FragColor;\n"
		"void main() { FragColor = vec4(v_color, 1.0); }\n";

	float Bits(uint32_t word)
	{
		return std::bit_cast<float>(word);
	};

	// A window-filling quad of position, UV, then layer 3's one word and layer 1's two.
	std::vector<float> Quad()
	{
		const float corners[][2] = { { -1.0f, -1.0f }, { 1.0f, -1.0f }, { 1.0f, 1.0f }, { -1.0f, -1.0f }, { 1.0f, 1.0f }, { -1.0f, 1.0f } };
		std::vector<float> vertices;

		for (const auto& corner : corners)
			vertices.insert(vertices.end(), { corner[0], corner[1], 0.0f, 0.0f, 0.0f, MARKER, Bits(0), Bits(0) });

		return vertices;
	};

	Loom::VertexLayout Layout()
	{
		Loom::VertexLayout layout(Loom::VertexFormat::PositionUV);
		layout.layers = { { OTHER_LAYER, 1 }, { LAYER, LAYER_WORDS } };

		return layout;
	};

	constexpr int ROW = 5;
	constexpr int TOLERANCE = 3;

	bool Near(uint8_t channel, float expected)
	{
		return std::abs((int)channel - (int)std::lround(expected * 255.0f)) <= TOLERANCE;
	};

	// Puts the transform feedback switch back as it was.
	struct FeedbackForced
	{
		explicit FeedbackForced(bool forced) : m_previous(Loom::Renderer::forceTransformFeedback) { Loom::Renderer::forceTransformFeedback = forced; };
		~FeedbackForced() { Loom::Renderer::forceTransformFeedback = m_previous; };

		FeedbackForced(const FeedbackForced&) = delete;
		FeedbackForced& operator=(const FeedbackForced&) = delete;

	private:
		bool m_previous;
	};
};

#pragma endregion


TEST_SUITE("VertexPass")
{
	TEST_CASE("a recording renderer notes the passes, runs and data textures it is given")
	{
		RecordingRenderer renderer;

		const uint32_t pass = renderer.CreateVertexPass("Fog", PASS);
		CHECK(renderer.vertexPassNames.at(pass) == "Fog");
		CHECK(renderer.vertexPassCodes.at(pass) == PASS);
		CHECK_THROWS_AS(renderer.CreateVertexPass("Broken", "BROKEN"), std::runtime_error);

		const uint32_t vertices = renderer.CreateVertices();
		const std::vector<float> quad = Quad();
		renderer.SetVertices(vertices, quad.data(), 6, 0, Layout());
		renderer.RunVertexPass(pass, vertices, LAYER);

		REQUIRE(renderer.passRuns.size() == 1);
		CHECK(renderer.passRuns[0].pass == pass);
		CHECK(renderer.passRuns[0].vertices == vertices);
		CHECK(renderer.passRuns[0].layer == LAYER);
		CHECK(renderer.passRuns[0].count == 6);

		const uint32_t texture = renderer.CreateDataTexture();
		const std::vector<float> texels = { 1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 7.0f, 8.0f };
		renderer.SetDataTexture(texture, 2, 1, texels.data());

		CHECK(renderer.dataTextures.at(texture).width == 2);
		CHECK(renderer.dataTextures.at(texture).height == 1);
		CHECK(renderer.dataTextures.at(texture).texels == texels);

		renderer.DeleteVertexPass(pass);
		CHECK(renderer.deletedPasses == std::vector<uint32_t>{ pass });
	};

#ifndef __EMSCRIPTEN__
	// A pass rewrites a layer from position and a data texture, and what is drawn after reads it.
	void CheckPassDraws(bool feedback)
	{
		FeedbackForced forced(feedback);
		LoomTests::RenderFixture fixture;
		Loom::Renderer& renderer = *Loom::Renderer::Get();

		const uint32_t program = renderer.CreateProgram("VertexPass draw", VERTEX, FRAGMENT);
		const uint32_t pass = renderer.CreateVertexPass("VertexPass test", PASS);
		const uint32_t data = renderer.CreateDataTexture();
		const uint32_t vertices = renderer.CreateVertices();

		const std::vector<float> quad = Quad();
		renderer.SetVertices(vertices, quad.data(), 6, GL_STATIC_DRAW, Layout());

		std::vector<float> texels = { TEXEL, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
		renderer.SetDataTexture(data, 2, 1, texels.data());
		renderer.SetTexture(pass, "u_data", data);
		renderer.SetUniform(pass, "u_scale", SCALE);

		const auto run = [&]()
		{
			return fixture.Draw(
				[&]()
				{
					renderer.RunVertexPass(pass, vertices, LAYER);
					renderer.DrawVertices(program, GL_TRIANGLES, vertices);
				});
		};

		const LoomTests::Image first = run();
		const int width = first.width;

		CHECK(Near(first.At(width / 4, ROW).x, 0.25f));
		CHECK(Near(first.At(width * 3 / 4, ROW).x, 0.75f));
		CHECK(Near(first.At(width / 2, ROW).y, TEXEL * SCALE));
		CHECK(Near(first.At(width / 2, ROW).z, MARKER));

		texels[0] = MARKER;
		renderer.SetDataTexture(data, 2, 1, texels.data());

		const LoomTests::Image second = run();

		CHECK(Near(second.At(width / 2, ROW).y, MARKER * SCALE));
		CHECK(Near(second.At(width / 2, ROW).z, MARKER));

		renderer.DestroyVertices(vertices);
		renderer.DestroyTexture(data);
		renderer.DeleteVertexPass(pass);
		renderer.DeleteProgram(program);
	};

	TEST_CASE("a vertex pass rewrites a layer the next draw reads, and leaves the other words alone")
	{
		CheckPassDraws(false);
	};

	TEST_CASE("a vertex pass run by transform feedback does the same")
	{
		CheckPassDraws(true);
	};

	TEST_CASE("a vertex pass that does not compile throws with the compiler's log")
	{
		LoomTests::RenderFixture fixture;

		CHECK_THROWS_AS(Loom::Renderer::Get()->CreateVertexPass("Broken", "uvec4 VertexPass(vec3 position, uvec4 words) { return undeclared; }\n"), std::runtime_error);

		FeedbackForced forced(true);
		CHECK_THROWS_AS(Loom::Renderer::Get()->CreateVertexPass("Broken", "uvec4 VertexPass(vec3 position, uvec4 words) { return undeclared; }\n"), std::runtime_error);
	};
#endif
};
