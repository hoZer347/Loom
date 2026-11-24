#include "doctest.h"

#include "Test Support.h"

#ifndef __EMSCRIPTEN__
#include "FieldNames.h"
#endif
#include "Asset.h"
#include "ComponentRegistry.h"
#include "GameObject.h"
#include "LoomObject.h"
#include "Material.h"
#include "Mesh.h"
#include "Scene.h"
#include "SceneSerializer.h"
#include "SerializedField.h"
#include "Ui.h"

#include "Utilities/AttributeFields.h"

#include <bit>
#include <limits>
#include <string>
#include <utility>
#include <vector>

using LoomTests::Pump;

#pragma region Helpers

namespace
{
	// One member of every type the format knows about, so a single object can
	// stand in for all of them.
	struct EveryField final : Loom::Component<EveryField>
	{
		Loom::Serial<bool> flag;
		Loom::Serial<int> count;
		Loom::Serial<unsigned int> unsigned_count;
		Loom::Serial<long long> big;
		Loom::Serial<unsigned long long> unsigned_big;
		Loom::Serial<float> ratio;
		Loom::Serial<double> precise;
		Loom::Serial<std::string> label;
		Loom::Serial<glm::vec2> pair;
		Loom::Serial<glm::vec3> triple;
		Loom::Serial<glm::vec4> quad;
		Loom::Serial<std::vector<float>> numbers;
	};

	// A shader file, and the plain path a scene saved before it was one.
	struct Files final : Loom::Component<Files>
	{
		Loom::Serial<Loom::Asset<".shader">> shader;
		Loom::Serial<std::string> path;
		Loom::Serial<Loom::Folder> folder;
	};

	struct FileList final : Loom::Component<FileList>
	{
		Loom::Serial<Loom::AssetList<".shader">> shaders;
	};

	// Text of several lines, and a plain string saved before it was.
	struct Message final : Loom::Component<Message>
	{
		Loom::Serial<Loom::MultilineText> text;
		Loom::Serial<std::string> line;
	};

	struct Pointer final : Loom::Component<Pointer>
	{
		Loom::Serial<Loom::GameObject*> target;
	};

	// One reference of each kind the editor fills by dragging.
	struct Slots final : Loom::Component<Slots>
	{
		Loom::Serial<Loom::Scene*> scene;
		Loom::Serial<Loom::GameObject*> gameObject;
		Loom::Serial<Loom::Material*> material;
	};

	// A field belongs to the object being built around it, whichever class in
	// the hierarchy declared it.
	struct Base : Loom::LoomObject
	{
		Loom::Serial<int> first = 1;
	};

	struct Derived final : Base
	{
		Loom::Serial<int> second = 2;
	};

	// The shape Scene has: a LoomObject of its own, declared after the fields of
	// the object that owns it.
	struct Host final : Loom::LoomObject
	{
		Loom::Serial<int> mine = 3;

		Derived owned;
	};

	// The same object the other way round, which is the rule Serial documents:
	// everything declared after the LoomObject member belongs to that member.
	struct LateHost final : Loom::LoomObject
	{
		Derived owned;

		Loom::Serial<int> late;
	};

	// Serials in a plain struct member belong to the object holding it.
	struct Settings
	{
		Loom::Serial<float> m_strength = 1.0f;
	};

	struct Nested final : Loom::LoomObject
	{
		Loom::Serial<int> m_before;
		Settings settings;
	};

	enum Shade : int { Light = -1, Medium, DarkGrey = 7 };

	enum struct Size : unsigned int { Small = 10, ExtraLarge = 4000000000 };

	struct Enumerated final : Loom::LoomObject
	{
		Loom::Serial<Shade> m_shade = Medium;
		Loom::Serial<Size> size = Size::Small;
		Loom::Serial<int> m_plain;
	};

	// A field with no name, one named, and two named under categories, one
	// of them nested in the other.
	struct Named final : Loom::LoomObject
	{
		Loom::Serial<int> loose = 1;
		Loom::Serial<float, "Wide"> width = 2.0f;
		Loom::Serial<float, "Size/Tall"> height = 3.0f;
		Loom::Serial<glm::vec3, "Size/Colour/Tint"> tint;
	};

	// Names after none, a nested category, another of those and a field with no name.
	struct Continued final : Loom::LoomObject
	{
		Loom::Serial<int, ".../First"> first;
		Loom::Serial<int, "Size/Colour/Tint"> tint;
		Loom::Serial<int, ".../Shade"> shade;
		Loom::Serial<int, ".../Hue"> hue;
		Loom::Serial<int> loose;
		Loom::Serial<int, ".../After"> after;
	};

	// Buttons among fields, one taking the category before it and passing it
	// on to the field after.
	struct Pressing final : Loom::LoomObject
	{
		Loom::Serial<int, "Size/Wide"> width = 2;
		Loom::Button<".../Grow"> grow{ [this] { width = width + 1; } };
		Loom::Serial<int, ".../Tall"> height = 3;
		Loom::Button<"Reset"> reset{ [this] { width = 0; } };
	};

	struct Counted final : Loom::LoomObject
	{
		Loom::Serial<std::vector<float>> values;
	};

	struct Raw final : Loom::LoomObject
	{
		Loom::Serial<std::vector<unsigned int>> words;
	};

	struct AddFloat final : Loom::TypedModifier<float>
	{
		explicit AddFloat(float amount) : amount(amount) { };

		void Apply(float& value) const override { value += amount; };

		float amount;
	};

	// The field as it was, and as it became.
	struct PlainRange final : Loom::Component<PlainRange>
	{
		Loom::Serial<float> range = 8.0f;
		Loom::Serial<int> charges = 3;
	};

	struct AttributeRange final : Loom::Component<AttributeRange>, Loom::AttributeOwner
	{
		Loom::Serial<Loom::Attribute<float>> range = 8.0f;
		Loom::Serial<Loom::Attribute<int>> charges = 3;

		int changes = 0;
		const void* changedData = nullptr;

		void OnFieldChanged(const Loom::SerializedField& field) override
		{
			changes++;
			changedData = field.data;
		};

		HOZER_ATTRIBUTES(&range, &charges)
	};

	// Fields are numbered by declaration order; these are EveryField's.
	enum Every { Flag, Count, UnsignedCount, Big, UnsignedBig, Ratio, Precise, Label, Pair, Triple, Quad, Numbers };

	const Loom::SerializedField& Field(const Loom::LoomObject& object, size_t index)
	{
		REQUIRE(index < object.GetFields().size());

		return object.GetFields()[index];
	};
};

#pragma endregion


TEST_SUITE("SerializedField")
{
	#pragma region Labels

	TEST_CASE("an identifier reads as words")
	{
		CHECK(Loom::NameFromIdentifier("position") == "Position");
		CHECK(Loom::NameFromIdentifier("m_fieldOfView") == "Field Of View");
		CHECK(Loom::NameFromIdentifier("m_inherit_thread_id") == "Inherit Thread Id");
		CHECK(Loom::NameFromIdentifier("m_threadID") == "Thread ID");
	};

#ifndef __EMSCRIPTEN__
	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "the editor labels a field after its member")
	{
		EveryField object;
		Pump();

		const std::vector<std::string> labels = Loom::FieldNames::Of(object);

		REQUIRE(labels.size() == object.GetFields().size());

		CHECK(labels[Flag] == "Flag");
		CHECK(labels[UnsignedCount] == "Unsigned Count");
		CHECK(labels[Numbers] == "Numbers");
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a named field is labelled by its name, and the rest by their members")
	{
		Named object;
		Pump();

		CHECK(Loom::FieldNames::Of(object) == std::vector<std::string>{ "Loose", "Wide", "Tall", "Tint" });
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a field declared in a base class is labelled after its member")
	{
		Derived object;
		Pump();

		CHECK(Loom::FieldNames::Of(object) == std::vector<std::string>{ "First", "Second" });
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a field inside a struct member is labelled after its own member")
	{
		Nested object;
		Pump();

		CHECK(Loom::FieldNames::Of(object) == std::vector<std::string>{ "Before", "Strength" });
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a field that is not one of the object's members is numbered")
	{
		// late is LateHost's, but registered with owned, which was built last.
		LateHost host;
		Pump();

		CHECK(Loom::FieldNames::Of(host.owned) == std::vector<std::string>{ "First", "Second", "Field 2" });
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "an enum field offers its enumerators, labelled like members")
	{
		Enumerated object;
		Pump();

		const std::vector<const std::vector<Loom::FieldNames::Enumerator>*> enumerators = Loom::FieldNames::EnumeratorsOf(object);

		REQUIRE(enumerators.size() == 3);
		REQUIRE(enumerators[0] != nullptr);
		REQUIRE(enumerators[1] != nullptr);

		const std::vector<Loom::FieldNames::Enumerator>& shades = *enumerators[0];
		const std::vector<Loom::FieldNames::Enumerator>& sizes = *enumerators[1];

		REQUIRE(shades.size() == 3);
		REQUIRE(sizes.size() == 2);

		CHECK(shades[0].label == "Light");
		CHECK(shades[0].value == Light);
		CHECK(shades[2].label == "Dark Grey");
		CHECK(shades[2].value == DarkGrey);
		CHECK(sizes[1].label == "Extra Large");
		CHECK(sizes[1].value == (long long)Size::ExtraLarge);
		CHECK(enumerators[2] == nullptr);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a mesh's primitive and draw type are dropdowns")
	{
		Loom::Mesh mesh;
		Pump();

		const std::vector<std::string> labels = Loom::FieldNames::Of(mesh);
		const std::vector<const std::vector<Loom::FieldNames::Enumerator>*> enumerators = Loom::FieldNames::EnumeratorsOf(mesh);

		// Material, primitive, draw type, vertices, per-instance variables,
		// texture coordinates, normals, colours, UV layers.
		REQUIRE(labels.size() == 9);
		REQUIRE(enumerators[1] != nullptr);
		REQUIRE(enumerators[2] != nullptr);

		CHECK(labels[1] == "Primitive Id");
		CHECK(enumerators[1]->size() == 7);
		CHECK(labels[2] == "Draw Type");
		CHECK(enumerators[2]->size() == 3);
		CHECK(labels[5] == "Texture Coordinates");
		CHECK(labels[6] == "Normals");
		CHECK(labels[7] == "Colors");
		CHECK(labels[8] == "UV Layers");
	};
#endif

	#pragma endregion

	#pragma region Declaration and Names

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "an enum is written as its underlying integer")
	{
		Enumerated object;
		Pump();

		CHECK(Field(object, 0).type == Loom::FieldType::Int);
		CHECK(Field(object, 1).type == Loom::FieldType::UInt);

		object.m_shade = Light;
		object.size = Size::ExtraLarge;

		CHECK(Field(object, 0).Write() == "-1");
		CHECK(Field(object, 1).Write() == "4000000000");

		REQUIRE(Field(object, 0).Read("7"));
		REQUIRE(Field(object, 1).Read("10"));

		CHECK(*object.m_shade == DarkGrey);
		CHECK(*object.size == Size::Small);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "fields are declared in the order they are registered")
	{
		EveryField object;
		Pump();

		REQUIRE(object.GetFields().size() == 12);

		CHECK(Field(object, Flag).type == Loom::FieldType::Bool);
		CHECK(Field(object, Ratio).type == Loom::FieldType::Float);
		CHECK(Field(object, Numbers).type == Loom::FieldType::FloatArray);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a number is written with just enough digits to read back the same")
	{
		EveryField object;
		Pump();

		object.ratio = 0.1f;
		CHECK(Field(object, Ratio).Write() == "0.100000001");

		object.ratio = -0.0f;
		CHECK(Field(object, Ratio).Write() == "-0");

		object.ratio = 1e20f;
		CHECK(Field(object, Ratio).Write() == "1.00000002e+20");

		object.ratio = std::numeric_limits<float>::denorm_min();
		CHECK(Field(object, Ratio).Write() == "1.40129846e-45");

		object.ratio = std::numeric_limits<float>::infinity();
		CHECK(Field(object, Ratio).Write() == "inf");

		object.precise = 0.1;
		CHECK(Field(object, Precise).Write() == "0.10000000000000001");

		object.numbers = { 0.1f, 2.0f };
		CHECK(Field(object, Numbers).Write() == "[0.100000001, 2]");
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a field keeps the name its Serial was given")
	{
		Named object;
		Pump();

		REQUIRE(object.GetFields().size() == 4);

		CHECK(Field(object, 0).name.empty());
		CHECK(Field(object, 1).name == "Wide");
		CHECK(Field(object, 2).name == "Size/Tall");
		CHECK(Field(object, 3).name == "Size/Colour/Tint");
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a name is displayed after its categories")
	{
		Named object;
		Pump();

		CHECK(Field(object, 0).Display().empty());
		CHECK(Field(object, 0).Category().empty());
		CHECK(Field(object, 1).Display() == "Wide");
		CHECK(Field(object, 1).Category().empty());
		CHECK(Field(object, 2).Display() == "Tall");
		CHECK(Field(object, 2).Category() == "Size");
		CHECK(Field(object, 3).Display() == "Tint");
		CHECK(Field(object, 3).Category() == "Size/Colour");
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a name starting .../ takes the category of the field before it")
	{
		Continued object;
		Pump();

		REQUIRE(object.GetFields().size() == 6);

		CHECK(Field(object, 0).name == "First");
		CHECK(Field(object, 1).name == "Size/Colour/Tint");
		CHECK(Field(object, 2).name == "Size/Colour/Shade");
		CHECK(Field(object, 3).name == "Size/Colour/Hue");
		CHECK(Field(object, 4).name.empty());
		CHECK(Field(object, 5).name == "After");
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a Button is not a field, and passes its category on as a field would")
	{
		Pressing object;
		Pump();

		REQUIRE(object.GetFields().size() == 2);

		CHECK(Field(object, 0).name == "Size/Wide");
		CHECK(Field(object, 1).name == "Size/Tall");
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a Button keeps its name, its place among the fields, and what it runs")
	{
		Pressing object;
		Pump();

		const std::vector<Loom::LoomObject::FieldButton>& buttons = object.GetButtons();

		REQUIRE(buttons.size() == 2);

		CHECK(buttons[0].name == "Size/Grow");
		CHECK(buttons[0].fieldsBefore == 1);
		CHECK(buttons[1].name == "Reset");
		CHECK(buttons[1].fieldsBefore == 2);

		REQUIRE(buttons[0].press != nullptr);
		(*buttons[0].press)();

		CHECK(Field(object, 0).Write() == "3");

		(*buttons[1].press)();

		CHECK(Field(object, 0).Write() == "0");
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a named field keeps its place and value as an unnamed one would")
	{
		Named object;
		Pump();

		CHECK(Field(object, 0).Write() == "1");
		CHECK(Field(object, 1).Write() == "2");
		CHECK(Field(object, 2).Write() == "3");
		CHECK(Field(object, 3).type == Loom::FieldType::Vec3);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a base class and the type deriving from it declare onto the same object")
	{
		Derived object;
		Pump();

		REQUIRE(object.GetFields().size() == 2);

		// The base's field is numbered first, because it was built first.
		CHECK(Field(object, 0).Write() == "1");
		CHECK(Field(object, 1).Write() == "2");

		REQUIRE(Field(object, 1).Read("9"));
		CHECK(object.second == 9);
	};

	// Which is what keeps a Scene's root GameObject from taking the fields of
	// the object that owns it.
	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "an object that owns another keeps its own fields")
	{
		Host host;
		Pump();

		REQUIRE(host.GetFields().size() == 1);
		CHECK(Field(host, 0).Write() == "3");

		CHECK(host.owned.GetFields().size() == 2);
	};

	// Documented rather than fixed: nothing marks the end of a constructor.
	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a field declared after a LoomObject member lands on that member")
	{
		LateHost host;
		Pump();

		CHECK(host.GetFields().empty());
		CHECK(host.owned.GetFields().size() == 3);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a field points at the member it was declared from")
	{
		EveryField object;
		Pump();

		object.count = 7;
		CHECK(Field(object, Count).Write() == "7");

		REQUIRE(Field(object, Count).Read("12"));
		CHECK(object.count == 12);
	};

	#pragma endregion

	#pragma region Round Trips

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "every type survives being written and read back")
	{
		EveryField written;
		Pump();

		written.flag = true;
		written.count = -42;
		written.unsigned_count = 4000000000u;
		written.big = -9000000000LL;
		written.unsigned_big = 18000000000000000000ull;
		written.ratio = 0.1f;
		written.precise = 0.1;
		written.label = "a name with spaces";
		written.pair = { 1.5f, -2.5f };
		written.triple = { 1.0f, 2.0f, 3.0f };
		written.quad = { 0.25f, 0.0f, 0.0f, 4.0f };
		written.numbers = { -1.0f, 0.0f, 0.5f, 2.0f };

		EveryField read;
		Pump();

		for (size_t i = 0; i < written.GetFields().size(); i++)
			REQUIRE(Field(read, i).Read(Field(written, i).Write()));

		CHECK(read.flag == written.flag);
		CHECK(read.count == written.count);
		CHECK(read.unsigned_count == written.unsigned_count);
		CHECK(read.big == written.big);
		CHECK(read.unsigned_big == written.unsigned_big);
		CHECK(read.ratio == doctest::Approx(written.ratio));
		CHECK(read.precise == doctest::Approx(written.precise));
		CHECK(*read.label == *written.label);
		CHECK(read.pair->y == doctest::Approx(-2.5f));
		CHECK(read.triple->z == doctest::Approx(3.0f));
		CHECK(read.quad->w == doctest::Approx(4.0f));
		CHECK(*read.numbers == *written.numbers);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "text a field cannot hold is refused and leaves it as it was")
	{
		constexpr size_t flag = 0;
		constexpr size_t count = 1;
		constexpr size_t unsigned_count = 2;
		constexpr size_t ratio = 5;
		constexpr size_t precise = 6;
		constexpr size_t triple = 9;

		EveryField object;
		Pump();

		object.flag = true;
		object.count = 7;
		object.unsigned_count = 7u;
		object.ratio = 0.5f;
		object.precise = 0.5;
		object.triple = { 1.0f, 2.0f, 3.0f };

		const std::vector<std::pair<size_t, std::string>> refused = {
			{ flag, "banana" },
			{ count, "abc" }, { count, "12abc" }, { count, "" }, { count, "99999999999" },
			{ unsigned_count, "-1" },
			{ ratio, "abc" }, { ratio, "" }, { ratio, "1.5x" },
			{ precise, "abc" },
			{ triple, "(9, x, 9)" }, { triple, "(9, 9" } };

		for (const auto& [index, text] : refused)
		{
			CAPTURE(text);
			CHECK_FALSE(Field(object, index).Read(text));
		};

		CHECK(*object.flag);
		CHECK(*object.count == 7);
		CHECK(*object.unsigned_count == 7u);
		CHECK(*object.ratio == 0.5f);
		CHECK(*object.precise == 0.5);
		CHECK(*object.triple == glm::vec3(1.0f, 2.0f, 3.0f));
	};

	// The value has to come back exactly, not nearly: a scene saved and loaded
	// twice should not drift.
	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "floating point round trips exactly")
	{
		EveryField object;
		Pump();

		object.ratio = 3.14159274f;
		object.precise = 2.718281828459045;

		const std::string ratio = Field(object, Ratio).Write();
		const std::string precise = Field(object, Precise).Write();

		object.ratio = 0.0f;
		object.precise = 0.0;

		REQUIRE(Field(object, Ratio).Read(ratio));
		REQUIRE(Field(object, Precise).Read(precise));

		CHECK(object.ratio == 3.14159274f);
		CHECK(object.precise == 2.718281828459045);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a string keeps the characters that would break the format")
	{
		EveryField object;
		Pump();

		object.label = "tab\there \"quoted\" and\nnewline";

		const std::string written = Field(object, Label).Write();

		CHECK(written.find('\n') == std::string::npos);
		CHECK(written.find('\t') == std::string::npos);

		object.label->clear();

		REQUIRE(Field(object, Label).Read(written));

		CHECK(*object.label == "tab\there \"quoted\" and\nnewline");
	};

	#pragma endregion

	#pragma region Assets

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "an asset list is files of its extension, written as their quoted paths in brackets")
	{
		FileList object;
		Pump();

		const Loom::SerializedField& field = Field(object, 0);

		CHECK(field.type == Loom::FieldType::AssetList);
		CHECK(field.extensions == std::vector<std::string>{ ".shader" });
		CHECK(field.Write() == "[]");

		object.shaders = { "Assets/Lit.shader", "Assets/Odd \"quoted\".shader" };

		const std::string written = field.Write();

		object.shaders->clear();

		REQUIRE(field.Read(written));

		CHECK(*object.shaders == std::vector<std::string>{ "Assets/Lit.shader", "Assets/Odd \"quoted\".shader" });

		REQUIRE(field.Read("[]"));

		CHECK(object.shaders->empty());
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "an asset is a file of its extension, written as the string of its path")
	{
		Files object;
		Pump();

		CHECK(Field(object, 0).type == Loom::FieldType::Asset);
		CHECK(Field(object, 0).extensions == std::vector<std::string>{ ".shader" });
		CHECK(Field(object, 1).type == Loom::FieldType::String);
		CHECK(Field(object, 1).extensions.empty());

		object.shader = "Assets/Lit.shader";

		CHECK(*object.shader == "Assets/Lit.shader");
		CHECK(Field(object, 0).Write() == "\"Assets/Lit.shader\"");

		object.shader->clear();

		REQUIRE(Field(object, 0).Read("\"Assets/Lit.shader\""));

		CHECK(*object.shader == "Assets/Lit.shader");
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "an asset of several extensions accepts a file ending in any of them, in any case")
	{
		Loom::UiText text;
		Pump();

		const Loom::SerializedField& font = Field(text, 1);

		CHECK(font.type == Loom::FieldType::Asset);
		CHECK(font.extensions.front() == ".ttf");
		CHECK(font.AcceptsFile("Assets/Fonts/Body.ttf"));
		CHECK(font.AcceptsFile("Assets/Fonts/Title.OTF"));
		CHECK(font.AcceptsFile("Assets/Fonts/Family.ttc"));
		CHECK_FALSE(font.AcceptsFile("Assets/Fonts/Body.png"));
		CHECK_FALSE(font.AcceptsFile("ttf"));
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "an asset reads the path a string field saved")
	{
		Files object;
		Pump();

		object.path = "Assets/Old \"quoted\".shader";

		REQUIRE(Field(object, 0).Read(Field(object, 1).Write()));

		CHECK(*object.shader == "Assets/Old \"quoted\".shader");
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a folder is an asset of no extensions, accepting no file, written as the string of its path")
	{
		Files object;
		Pump();

		const Loom::SerializedField& folder = Field(object, 2);

		CHECK(folder.type == Loom::FieldType::Asset);
		CHECK(folder.extensions.empty());
		CHECK_FALSE(folder.AcceptsFile("Assets/Prefabs/Tank.loomprefab"));

		object.folder = "Assets/Prefabs";

		CHECK(folder.Write() == "\"Assets/Prefabs\"");

		object.path = "Assets/Prefabs/Mechs";

		REQUIRE(folder.Read(Field(object, 1).Write()));

		CHECK(*object.folder == "Assets/Prefabs/Mechs");
	};

	#pragma endregion

	#pragma region Text and Lists

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "text is written as a string, its new lines kept, and reads what a string field saved")
	{
		Message object;
		Pump();

		const Loom::SerializedField& message = Field(object, 0);

		CHECK(message.type == Loom::FieldType::MultilineText);

		object.text = "first\nsecond";

		CHECK(message.Write() == "\"first\\nsecond\"");

		object.line = "one\ntwo";

		REQUIRE(message.Read(Field(object, 1).Write()));

		CHECK(*object.text == "one\ntwo");
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a UiText's text is multiline text")
	{
		Loom::UiText text;
		Pump();

		CHECK(Field(text, 0).type == Loom::FieldType::MultilineText);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "an empty float list is still a float list")
	{
		EveryField object;
		Pump();

		CHECK(Field(object, Numbers).Write() == "[]");

		object.numbers = { 1.0f };

		REQUIRE(Field(object, Numbers).Read("[]"));
		CHECK(object.numbers->empty());
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a long float list writes what it holds now, however it was changed")
	{
		EveryField object;
		Pump();

		constexpr size_t long_list = 4096;

		object.numbers = std::vector<float>(long_list, 1.0f);

		const std::string first = Field(object, Numbers).Write();

		CHECK(Field(object, Numbers).Write() == first);

		// Behind the Serial's back, as a reference held onto would.
		std::vector<float>& held = *(std::vector<float>*)Field(object, Numbers).data;
		held.back() = 2.0f;

		CHECK(Field(object, Numbers).Write().ends_with(", 2]"));

		held.back() = -0.0f;
		CHECK(Field(object, Numbers).Write().ends_with(", -0]"));

		held.back() = 0.0f;
		CHECK(Field(object, Numbers).Write().ends_with(", 0]"));

		held.push_back(3.0f);
		CHECK(Field(object, Numbers).Write().ends_with(", 0, 3]"));
	};

	#pragma endregion

	#pragma region References

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a reference is written as the guid of what it points at")
	{
		Loom::Scene scene("references");
		Pump();

		Pointer* pointer = scene.GetRoot().Attach<Pointer>();
		Pump();

		CHECK(Field(*pointer, 0).Write() == "null");

		pointer->target = &scene.GetRoot();

		CHECK(Field(*pointer, 0).Write() == scene.GetRoot().GetGuid().ToString());

		pointer->target = nullptr;

		REQUIRE(Field(*pointer, 0).Read(scene.GetRoot().GetGuid().ToString()));
		CHECK(pointer->target == &scene.GetRoot());

		REQUIRE(Field(*pointer, 0).Read("null"));
		CHECK(pointer->target == nullptr);
	};

	// The loader leans on this: a reference to something further down the file
	// is not an error, it is a fixup to come back to.
	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a reference to nothing yet reads as unresolved")
	{
		Loom::Scene scene("unresolved");
		Pump();

		Pointer* pointer = scene.GetRoot().Attach<Pointer>();
		Pump();

		CHECK_FALSE(Field(*pointer, 0).Read(Loom::Guid::New().ToString()));
		CHECK(pointer->target == nullptr);
	};

	// A reference left behind is read the next frame by the serializer and the inspector.
	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "detaching a component clears references to it")
	{
		Loom::Scene scene("detached target");
		Pump();

		Pointer* pointer = scene.GetRoot().Attach<Pointer>();
		Loom::GameObject* target = scene.AddChild("Target");
		Pump();

		pointer->target = target;

		REQUIRE(pointer->target == target);

		target->Destroy();
		Pump();

		CHECK(pointer->target == nullptr);
		CHECK(Field(*pointer, 0).Write() == "null");
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a component pointed at by another clears it on the way out")
	{
		Loom::Scene scene("detached component");
		Pump();

		Loom::Mesh* mesh = scene.GetRoot().Attach<Loom::Mesh>(Loom::Mesh::Triangles);
		Loom::Material* material = scene.GetRoot().Attach<Loom::Material>();
		Pump();

		mesh->material = material;

		scene.GetRoot().DetachComponent(material);
		Pump();

		CHECK(mesh->material == nullptr);

		// The mesh declares its material first, so the field is number zero.
		CHECK(Loom::SceneSerializer::Serialize(scene).find("0 = null") != std::string::npos);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a reference only accepts what it can point at")
	{
		Loom::Scene scene("wrong type");
		Pump();

		Pointer* pointer = scene.GetRoot().Attach<Pointer>();
		Pump();

		pointer->target = &scene.GetRoot();

		// The scene is a LoomObject, but it is not a GameObject: the field
		// declines rather than handing back something of the wrong type.
		CHECK_FALSE(Field(*pointer, 0).Read(scene.GetGuid().ToString()));
		CHECK(pointer->target == nullptr);
	};

	// What the editor's inspector does with a dragged scene or GameObject.
	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a reference takes a dropped object, or the component of it that fits")
	{
		Loom::Scene scene("drops");
		Pump();

		Slots* slots = scene.GetRoot().Attach<Slots>();
		Loom::GameObject* plain = scene.AddChild("Plain");
		Loom::GameObject* textured = scene.AddChild("Textured");
		Loom::Material* material = textured->Attach<Loom::Material>();
		Loom::Material* rootMaterial = scene.GetRoot().Attach<Loom::Material>();
		Pump();

		const Loom::SerializedField& sceneField = Field(*slots, 0);
		const Loom::SerializedField& gameObjectField = Field(*slots, 1);
		const Loom::SerializedField& materialField = Field(*slots, 2);

		CHECK(sceneField.ReferenceFor(&scene) == &scene);
		CHECK(sceneField.ReferenceFor(plain) == nullptr);

		CHECK(gameObjectField.ReferenceFor(plain) == plain);

		// The hierarchy draws the root as the scene, so the scene is how the
		// root and its components get dragged.
		CHECK(gameObjectField.ReferenceFor(&scene) == &scene.GetRoot());
		CHECK(materialField.ReferenceFor(&scene) == rootMaterial);

		CHECK(materialField.ReferenceFor(textured) == material);
		CHECK(materialField.ReferenceFor(plain) == nullptr);

		CHECK(gameObjectField.ReferenceFor(nullptr) == nullptr);

		EveryField values;
		Pump();

		CHECK(Field(values, Count).ReferenceFor(plain) == nullptr);
	};

	// What the editor's inspector offers to pick for a reference.
	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a reference lists what it could hold under a scene, in hierarchy order")
	{
		Loom::Scene scene("choices");
		Pump();

		Slots* slots = scene.GetRoot().Attach<Slots>();
		Loom::GameObject* first = scene.AddChild("First");
		Loom::GameObject* nested = first->AddChild("Nested");
		Loom::GameObject* second = scene.AddChild("Second");
		Loom::Material* rootMaterial = scene.GetRoot().Attach<Loom::Material>();
		Loom::Material* nestedMaterial = nested->Attach<Loom::Material>();
		Loom::Material* secondMaterial = second->Attach<Loom::Material>();
		Pump();

		using Found = std::vector<Loom::LoomObject*>;

		CHECK(Field(*slots, 0).ReferencesUnder(scene) == Found{ &scene });
		CHECK(Field(*slots, 1).ReferencesUnder(scene) == Found{ &scene.GetRoot(), first, nested, second });
		CHECK(Field(*slots, 2).ReferencesUnder(scene) == Found{ rootMaterial, nestedMaterial, secondMaterial });

		// Under a GameObject, as a prefab's root is.
		CHECK(Field(*slots, 1).ReferencesUnder(*first) == Found{ first, nested });
		CHECK(Field(*slots, 2).ReferencesUnder(*first) == Found{ nestedMaterial });

		EveryField values;
		Pump();

		CHECK(Field(values, Count).ReferencesUnder(scene).empty());
	};

	#pragma endregion

	#pragma region Counts and Raw Words

	TEST_CASE("a Serial is the size of what it wraps")
	{
		CHECK(sizeof(Loom::Serial<float>) == sizeof(float));
		CHECK(sizeof(Loom::Serial<glm::vec3>) == sizeof(glm::vec3));
		CHECK(sizeof(Loom::Serial<std::string>) == sizeof(std::string));
		CHECK(sizeof(Loom::Serial<std::vector<float>>) == sizeof(std::vector<float>));
		CHECK(sizeof(Loom::Serial<Loom::LoomObject*>) == sizeof(Loom::LoomObject*));
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "an object counts every change to its fields, and looking at one is not a change")
	{
		struct Numbers final : Loom::LoomObject
		{
			Loom::Serial<std::vector<float>> first;
			Loom::Serial<std::vector<float>> second;
		};

		Numbers numbers;
		Pump();

		const unsigned long long fresh = numbers.Changes();

		CHECK(std::as_const(numbers.first)->empty());
		CHECK(numbers.Changes() == fresh);

		numbers.first = { 1.0f };
		CHECK(numbers.Changes() == fresh + 1);

		Field(numbers, 1).Changed();
		CHECK(numbers.Changes() == fresh + 2);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a number is counted while changes are watched, or written through its field")
	{
		struct Number final : Loom::LoomObject
		{
			Loom::Serial<float> value;
		};

		Number number;
		Pump();

		const unsigned long long fresh = number.VersionOf(&number.value);

		number.value = 1.0f;
		CHECK(number.VersionOf(&number.value) == fresh);

		Field(number, 0).Changed();
		CHECK(number.VersionOf(&number.value) == fresh + 1);

		Loom::LoomObject::Watch(true);
		number.value = 2.0f;
		Loom::LoomObject::Watch(false);

		CHECK(number.VersionOf(&number.value) == fresh + 2);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a field counts its changes, and looking at it through const is not one")
	{
		Counted counted;
		Pump();

		const unsigned long long fresh = counted.VersionOf(&counted.values);

		CHECK(std::as_const(counted.values)->empty());
		CHECK(counted.VersionOf(&counted.values) == fresh);

		counted.values = { 1.0f };
		CHECK(counted.VersionOf(&counted.values) == fresh + 1);

		counted.values->push_back(2.0f);
		CHECK(counted.VersionOf(&counted.values) == fresh + 2);

		CHECK(Field(counted, 0).Read("[3]"));
		CHECK(counted.VersionOf(&counted.values) == fresh + 3);

		Field(counted, 0).Changed();
		CHECK(counted.VersionOf(&counted.values) == fresh + 4);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a field made where another was does not take up its count")
	{
		unsigned long long first = 0;

		{
			Counted counted;
			Pump();

			counted.values = { 1.0f };
			first = counted.VersionOf(&counted.values);
		};

		Counted again;
		Pump();

		again.values = { 1.0f };
		CHECK(again.VersionOf(&again.values) != first);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "raw words are written as integers and read back bit for bit")
	{
		Raw object;
		Pump();

		REQUIRE(Field(object, 0).type == Loom::FieldType::UIntArray);

		const std::vector<unsigned int> words = { 0u, std::numeric_limits<unsigned int>::max(), std::bit_cast<unsigned int>(-0.0f) };
		object.words = words;

		const std::string text = Field(object, 0).Write();

		CHECK(text == "[0, 4294967295, 2147483648]");

		object.words = std::vector<unsigned int>();

		REQUIRE(Field(object, 0).Read(text));
		CHECK(*object.words == words);

		CHECK_FALSE(Field(object, 0).Read("[1, 2.5]"));
		CHECK_FALSE(Field(object, 0).Read("[-1]"));
	};

	#pragma endregion

	#pragma region Attributes

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "an Attribute field is a full Attribute that writes only its base, as a Float or Int does")
	{
		Loom::Scene scene("attributes");
		Pump();

		AttributeRange* object = scene.GetRoot().Attach<AttributeRange>();
		Pump();

		REQUIRE(object->GetFields().size() == 2);
		CHECK(Field(*object, 0).type == Loom::FieldType::AttributeFloat);
		CHECK(Field(*object, 1).type == Loom::FieldType::AttributeInt);
		CHECK(Field(*object, 0).data == &*object->range);
		CHECK(Field(*object, 1).data == &*object->charges);

		CHECK(Field(*object, 0).Write() == "8");
		CHECK(Field(*object, 1).Write() == "3");

		object->range->AddModifier<AddFloat>(4.5f);

		CHECK(object->range->Base() == 8.0f);
		CHECK(object->range->Value() == 12.5f);
		CHECK(Field(*object, 0).Write() == "8");

		REQUIRE(Field(*object, 0).Read("2.5"));
		CHECK(object->range->Base() == 2.5f);
		CHECK(object->range->Value() == 7.0f);
		CHECK(Field(*object, 0).Write() == "2.5");

		REQUIRE(Field(*object, 1).Read("7"));
		CHECK(object->charges->Base() == 7);

		CHECK_FALSE(Field(*object, 0).Read("fast"));
		CHECK_FALSE(Field(*object, 1).Read("1.5"));
		CHECK(object->range->Base() == 2.5f);
		CHECK(object->charges->Base() == 7);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "reading an Attribute field sets its base, so listeners hear of it")
	{
		Loom::Scene scene("listening");
		Pump();

		AttributeRange* object = scene.GetRoot().Attach<AttributeRange>();
		Pump();

		int heard = 0;
		const Loom::Subscription subscription = object->range->Subscribe([&heard] { heard++; });

		REQUIRE(Field(*object, 0).Read("5"));

		CHECK(heard == 1);
		CHECK(object->range->Value() == 5.0f);

		object->range = 9.0f;

		CHECK(heard == 2);
		CHECK(object->range->Base() == 9.0f);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "reaching into an Attribute field is not a change to the scene")
	{
		Loom::Scene scene("reaching");
		Pump();

		AttributeRange* object = scene.GetRoot().Attach<AttributeRange>();
		Pump();

		const unsigned long long version = object->VersionOf(&*object->range);

		object->range->AddModifier<AddFloat>(1.0f);
		(void)object->range->Value();

		CHECK(object->VersionOf(&*object->range) == version);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "an Attribute owner can list a Serial's attribute by the Serial's address")
	{
		Loom::Scene scene("owner");
		Pump();

		AttributeRange* object = scene.GetRoot().Attach<AttributeRange>();
		Pump();

		const std::vector<Loom::AttributeField>& attributes = object->Attributes();

		REQUIRE(attributes.size() == 2);
		CHECK(attributes[0].Name == "range");
		CHECK(attributes[0].Attribute == &*object->range);
		CHECK(attributes[1].Name == "charges");
		CHECK(attributes[1].Attribute == &*object->charges);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a scene saves an Attribute's base and not its modifiers, and loads it back")
	{
		Loom::ComponentRegistry::Register<AttributeRange>("AttributeRange");

		Loom::Scene scene("saved");
		Pump();

		AttributeRange* object = scene.GetRoot().Attach<AttributeRange>();
		Pump();

		object->range = 4.25f;
		object->charges = 6;
		object->range->AddModifier<AddFloat>(100.0f);

		const std::string text = Loom::SceneSerializer::Serialize(scene.GetRoot());

		CHECK(text.find("4.25") != std::string::npos);
		CHECK(text.find("104.25") == std::string::npos);

		Loom::GameObject* loaded = Loom::SceneSerializer::Deserialize(text, scene.GetRoot());
		Pump();

		REQUIRE(loaded != nullptr);

		AttributeRange* copy = loaded->FindComponent<AttributeRange>();

		REQUIRE(copy != nullptr);
		CHECK(copy->range->Base() == 4.25f);
		CHECK(copy->range->Value() == 4.25f);
		CHECK(copy->range->ModifierCount() == 0);
		CHECK(copy->charges->Base() == 6);

		Loom::ComponentRegistry::Unregister("AttributeRange");
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a Serial<float> and Serial<int> from a saved scene load into Attributes")
	{
		Loom::ComponentRegistry::Register<PlainRange>("Ranged");

		Loom::Scene scene("before");
		Pump();

		PlainRange* plain = scene.GetRoot().Attach<PlainRange>();
		Pump();

		plain->range = 3.5f;
		plain->charges = 12;

		const std::string text = Loom::SceneSerializer::Serialize(scene.GetRoot());

		Loom::ComponentRegistry::Unregister("Ranged");
		Loom::ComponentRegistry::Register<AttributeRange>("Ranged");

		Loom::GameObject* loaded = Loom::SceneSerializer::Deserialize(text, scene.GetRoot());
		Pump();

		REQUIRE(loaded != nullptr);

		AttributeRange* grown = loaded->FindComponent<AttributeRange>();

		REQUIRE(grown != nullptr);
		CHECK(grown->range->Base() == 3.5f);
		CHECK(grown->charges->Base() == 12);

		Loom::ComponentRegistry::Unregister("Ranged");
	};

	TEST_CASE("copying an Attribute carries the base, and neither its listeners nor its modifiers")
	{
		Loom::Attribute<float> original(3.0f);
		int heard = 0;

		original.AddModifier<AddFloat>(2.0f);

		const Loom::Subscription subscription = original.Subscribe([&heard] { heard++; });

		Loom::Attribute<float> copy = original;

		CHECK(copy.Base() == 3.0f);
		CHECK(copy.Value() == 3.0f);
		CHECK(copy.ModifierCount() == 0);

		copy.SetBase(5.0f);

		CHECK(heard == 0);
		CHECK(original.Base() == 3.0f);

		original = copy;

		CHECK(heard == 1);
		CHECK(original.Base() == 5.0f);
		CHECK(original.Value() == 7.0f);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "writing one component's Attribute field into another's moves the base only")
	{
		Loom::Scene scene("instancing");
		Pump();

		AttributeRange* from = scene.GetRoot().Attach<AttributeRange>();
		AttributeRange* to = scene.GetRoot().Attach<AttributeRange>();
		Pump();

		from->range = 11.0f;
		from->range->AddModifier<AddFloat>(1.0f);
		to->range->AddModifier<AddFloat>(2.0f);

		int heard = 0;
		const Loom::Subscription subscription = to->range->Subscribe([&heard] { heard++; });

		REQUIRE(Field(*to, 0).Read(Field(*from, 0).Write()));

		CHECK(to->range->Base() == 11.0f);
		CHECK(to->range->Value() == 13.0f);
		CHECK(heard == 1);
	};

	#pragma endregion
};
