#include "doctest.h"

#include "Render Support.h"

#ifndef __EMSCRIPTEN__

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

using LoomTests::Image;
using LoomTests::RenderFixture;


#pragma region Helpers

namespace
{
	constexpr uint32_t TRIANGLES_MODE = 0x0004;
	constexpr uint32_t STATIC_DRAW_USAGE = 0x88E4;

	constexpr uint32_t UNTOUCHED_LAYER = 2;
	constexpr uint32_t PASSED_LAYER = 1;
	constexpr uint32_t PASSED_WORDS = 2;
	constexpr size_t FLOATS_PER_VERTEX = 3 + 1 + PASSED_WORDS;

	constexpr float UNTOUCHED_VALUE = 0.75f;
	constexpr float DATA_VALUE = 0.5f;

	// Tolerance, in 8 bit steps, for a colour that went through interpolation.
	constexpr int CHANNEL_SLACK = 3;

	// Colour from the layers: red and green from the pass's, blue from the one it leaves alone.
	const std::string VERTEX_SHADER =
		"layout(location = 0) in vec3 aPos;\n"
		"layout(location = 4) in uvec4 loom_UV_1_0;\n"
		"layout(location = 5) in uvec4 loom_UV_2_0;\n"
		"out vec4 v_color;\n"
		"void main()\n"
		"{\n"
		"	v_color = vec4(uintBitsToFloat(loom_UV_1_0.x), uintBitsToFloat(loom_UV_1_0.y), uintBitsToFloat(loom_UV_2_0.x), 1.0);\n"
		"	gl_Position = vec4(aPos, 1.0);\n"
		"}\n";

	const std::string COUNTING_VERTEX_SHADER =
		"layout(location = 0) in vec3 aPos;\n"
		"layout(location = 4) in uvec4 loom_UV_1_0;\n"
		"out vec4 v_color;\n"
		"void main()\n"
		"{\n"
		"	v_color = vec4(float(loom_UV_1_0.x) / 4.0, 0.0, 0.0, 1.0);\n"
		"	gl_Position = vec4(aPos, 1.0);\n"
		"}\n";

	const std::string FRAGMENT_SHADER =
		"in vec4 v_color;\n"
		"out vec4 FragColor;\n"
		"void main() { FragColor = v_color; }\n";

	// Red from the data texture's second texel, green from how high the vertex lies.
	const std::string DATA_PASS =
		"uniform sampler2D u_data;\n"
		"uvec4 VertexPass(vec3 position, uvec4 words)\n"
		"{\n"
		"	float fromTexture = texelFetch(u_data, ivec2(1, 0), 0).r;\n"
		"	return uvec4(floatBitsToUint(fromTexture), floatBitsToUint(position.y > 0.0 ? 1.0 : 0.0), 7u, 7u);\n"
		"}\n";

	const std::string COUNTING_PASS =
		"uvec4 VertexPass(vec3 position, uvec4 words)\n"
		"{\n"
		"	return uvec4(words.x + 1u, words.yzw);\n"
		"}\n";

	// Clip space, so no camera is needed.
	const float QUAD[] =
	{
		-1.0f, -1.0f, 0.0f,  1.0f, -1.0f, 0.0f,  1.0f, 1.0f, 0.0f,
		-1.0f, -1.0f, 0.0f,  1.0f,  1.0f, 0.0f, -1.0f, 1.0f, 0.0f,
	};

	constexpr size_t QUAD_VERTICES = std::size(QUAD) / 3;

	uint32_t Bits(float value)
	{
		uint32_t bits = 0;
		memcpy(&bits, &value, sizeof(bits));

		return bits;
	};

	float FromBits(uint32_t bits)
	{
		float value = 0.0f;
		memcpy(&value, &bits, sizeof(value));

		return value;
	};

	// The quad, each vertex's position then the untouched layer's word then the passed layer's.
	std::vector<float> QuadVertices(bool withUntouched)
	{
		std::vector<float> data;

		for (size_t i = 0; i < QUAD_VERTICES; i++)
		{
			data.insert(data.end(), QUAD + i * 3, QUAD + i * 3 + 3);
			data.push_back(FromBits(withUntouched ? Bits(UNTOUCHED_VALUE) : 0));
			data.push_back(0.0f);
			data.push_back(0.0f);
		};

		return data;
	};

	Loom::VertexLayout QuadLayout()
	{
		Loom::VertexLayout layout(Loom::VertexFormat::Position);
		layout.layers = { { UNTOUCHED_LAYER, 1 }, { PASSED_LAYER, PASSED_WORDS } };

		return layout;
	};

	bool Near(int actual, int expected)
	{
		return std::abs(actual - expected) <= CHANNEL_SLACK;
	};

	struct VulkanPassFixture : RenderFixture
	{
		VulkanPassFixture() : RenderFixture(DEFAULT_SIZE, Loom::Backend::Vulkan) { };
	};
};

#pragma endregion


TEST_SUITE("VertexPass Vulkan")
{
	TEST_CASE_FIXTURE(VulkanPassFixture, "a pass writes a layer's words from the position and a data texture, and leaves the other layers alone")
	{
		REQUIRE(Loom::Engine::backend == Loom::Backend::Vulkan);

		Loom::Renderer& renderer = *Loom::Renderer::Get();

		const uint32_t program = renderer.CreateProgram("VertexPass drawing", VERTEX_SHADER, FRAGMENT_SHADER);
		const uint32_t pass = renderer.CreateVertexPass("VertexPass data", DATA_PASS);

		const uint32_t data = renderer.CreateDataTexture();
		const float small[] = { 0.0f, 0.0f, 0.0f, 0.0f };
		const float texels[] = { 0.0f, 0.0f, 0.0f, 0.0f, DATA_VALUE, 0.0f, 0.0f, 0.0f };

		renderer.SetDataTexture(data, 1, 1, small);
		renderer.SetDataTexture(data, 2, 1, texels);
		renderer.SetTexture(pass, "u_data", data);

		const std::vector<float> vertices = QuadVertices(true);
		const uint32_t kept = renderer.CreateVertices();
		renderer.SetVertices(kept, vertices.data(), QUAD_VERTICES, STATIC_DRAW_USAGE, QuadLayout());

		const Image image = Draw(
			[&]()
			{
				renderer.RunVertexPass(pass, kept, PASSED_LAYER);
				renderer.DrawVertices(program, TRIANGLES_MODE, kept);
			});

		image.Save("VertexPass Vulkan data");

		const glm::u8vec3 top = image.At(image.width / 2, 1);
		const glm::u8vec3 bottom = image.At(image.width / 2, image.height - 2);

		CHECK(Near(top.r, (int)(DATA_VALUE * 255.0f)));
		CHECK(Near(bottom.r, (int)(DATA_VALUE * 255.0f)));
		CHECK(top.g > 220);
		CHECK(bottom.g < 35);
		CHECK(Near(top.b, (int)(UNTOUCHED_VALUE * 255.0f)));
		CHECK(Near(bottom.b, (int)(UNTOUCHED_VALUE * 255.0f)));

		renderer.DestroyVertices(kept);
		renderer.DestroyTexture(data);
		renderer.DeleteVertexPass(pass);
		renderer.DeleteProgram(program);
	};

	TEST_CASE_FIXTURE(VulkanPassFixture, "a pass run on consecutive frames builds on what the last one left on the GPU")
	{
		REQUIRE(Loom::Engine::backend == Loom::Backend::Vulkan);

		Loom::Renderer& renderer = *Loom::Renderer::Get();

		const uint32_t program = renderer.CreateProgram("VertexPass counting", COUNTING_VERTEX_SHADER, FRAGMENT_SHADER);
		const uint32_t pass = renderer.CreateVertexPass("VertexPass counting", COUNTING_PASS);

		const std::vector<float> vertices = QuadVertices(false);
		Loom::VertexLayout layout(Loom::VertexFormat::Position);
		layout.layers = { { PASSED_LAYER, PASSED_WORDS } };

		std::vector<float> counted;

		for (size_t i = 0; i < QUAD_VERTICES; i++)
		{
			counted.insert(counted.end(), QUAD + i * 3, QUAD + i * 3 + 3);
			counted.push_back(0.0f);
			counted.push_back(0.0f);
		};

		const uint32_t kept = renderer.CreateVertices();
		renderer.SetVertices(kept, counted.data(), QUAD_VERTICES, STATIC_DRAW_USAGE, layout);

		const auto frame = [&](bool run)
		{
			const Image image = Draw(
				[&]()
				{
					if (run)
						renderer.RunVertexPass(pass, kept, PASSED_LAYER);

					renderer.DrawVertices(program, TRIANGLES_MODE, kept);
				});

			return image.At(image.width / 2, image.height / 2).r;
		};

		const int quarter = 255 / 4;

		CHECK(Near(frame(true), quarter));
		CHECK(Near(frame(true), quarter * 2));
		CHECK(Near(frame(false), quarter * 2));
		CHECK(Near(frame(true), quarter * 3));

		renderer.DestroyVertices(kept);
		renderer.DeleteVertexPass(pass);
		renderer.DeleteProgram(program);
	};

	TEST_CASE_FIXTURE(VulkanPassFixture, "a pass that does not compile throws with the compiler's log")
	{
		REQUIRE(Loom::Engine::backend == Loom::Backend::Vulkan);

		CHECK_THROWS_AS(Loom::Renderer::Get()->CreateVertexPass("broken", "uvec4 VertexPass(vec3 p, uvec4 w) { return nothing; }"), std::runtime_error);
	};
};

#endif
