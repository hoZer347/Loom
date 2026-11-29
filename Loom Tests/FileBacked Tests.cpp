#include "doctest.h"

#include "Test Support.h"

#include "ComponentRegistry.h"
#include "FileBacked.h"
#include "GameObject.h"
#include "LoomObject.h"
#include "Scene.h"
#include "SceneSerializer.h"
#include "SerializedField.h"

#include <array>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>

using LoomTests::Pump;

#pragma region Helpers

namespace
{
	const std::filesystem::path FOLDER = std::filesystem::temp_directory_path() / "Loom FileBacked Tests";
	const std::string NOTE_PATH = "Assets/Notes/First.note";
	const std::string MISSING_PATH = "Assets/Notes/Missing.note";
	const std::string BROKEN_PATH = "Assets/Notes/Broken.note";
	const std::string BROKEN_TEXT = "broken";

	// Text kept in its own file, refusing a file that holds BROKEN_TEXT.
	struct Note final : Loom::FileBacked
	{
		static constexpr std::array<const char*, 1> fileBackedExtensions{ ".note" };

		void Save(const std::filesystem::path& file) const override
		{
			std::filesystem::create_directories(file.parent_path());
			std::ofstream(file, std::ios::binary) << text;
		};

		void Load(const std::filesystem::path& file) override
		{
			std::ifstream stream(file, std::ios::binary);
			const std::string read{ std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>() };

			if (read == BROKEN_TEXT)
				throw std::runtime_error("not a note");

			text = read;
		};

		std::string text;
	};

	struct Notebook final : Loom::Component<Notebook>
	{
		Loom::Serial<Note, "Note"> note;
		Loom::Serial<int> pages = 1;
	};

	const Loom::SerializedField& Field(const Loom::LoomObject& object, size_t index)
	{
		return object.GetFields().at(index);
	};

	void WriteFile(const std::string& path, const std::string& text)
	{
		std::filesystem::create_directories(std::filesystem::path(path).parent_path());
		std::ofstream(path, std::ios::binary) << text;
	};
};

#pragma endregion

TEST_SUITE("FileBacked")
{
	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a file-backed value is its own field type, accepting files of its extensions")
	{
		Notebook object;
		Pump();

		const Loom::SerializedField& note = Field(object, 0);

		CHECK(note.type == Loom::FieldType::FileBacked);
		CHECK(note.extensions == std::vector<std::string>{ ".note" });
		CHECK(note.AcceptsFile(NOTE_PATH));
		CHECK_FALSE(note.AcceptsFile("Assets/Notes/First.txt"));
		CHECK(Field(object, 1).type == Loom::FieldType::Int);
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "it is written as the string of its path, never its contents")
	{
		Notebook object;
		Pump();

		object.note->path = NOTE_PATH;
		object.note->text = "kept in the file";

		CHECK(Field(object, 0).Write() == "\"" + NOTE_PATH + "\"");
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "reading its path loads the file there")
	{
		LoomTests::InFolder folder(FOLDER, true);
		WriteFile(NOTE_PATH, "from the file");

		Notebook object;
		Pump();

		REQUIRE(Field(object, 0).Read("\"" + NOTE_PATH + "\""));

		CHECK(object.note->path == NOTE_PATH);
		CHECK(object.note->text == "from the file");
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a path whose file is missing is kept and leaves the value as it was")
	{
		LoomTests::InFolder folder(FOLDER, true);

		Notebook object;
		Pump();

		object.note->text = "unchanged";

		REQUIRE(Field(object, 0).Read("\"" + MISSING_PATH + "\""));

		CHECK(object.note->path == MISSING_PATH);
		CHECK(object.note->text == "unchanged");
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a file its Load refuses keeps the path and throws nothing")
	{
		LoomTests::InFolder folder(FOLDER, true);
		WriteFile(BROKEN_PATH, BROKEN_TEXT);

		Notebook object;
		Pump();

		object.note->text = "unchanged";

		CHECK_NOTHROW(Field(object, 0).Read("\"" + BROKEN_PATH + "\""));

		CHECK(object.note->path == BROKEN_PATH);
		CHECK(object.note->text == "unchanged");
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "Save and Load reach the derived type through the field")
	{
		LoomTests::InFolder folder(FOLDER, true);

		Notebook object;
		Pump();

		object.note->path = NOTE_PATH;
		object.note->text = "saved through the base";

		Loom::FileBacked& backed = *static_cast<Loom::FileBacked*>(Field(object, 0).data);
		backed.Save(backed.path);
		object.note->text.clear();
		backed.Load(backed.path);

		CHECK(object.note->text == "saved through the base");
	};

	TEST_CASE_FIXTURE(LoomTests::EngineFixture, "a scene saved and opened again brings the value back from its file")
	{
		LoomTests::InFolder folder(FOLDER, true);
		Loom::ComponentRegistry::Register<Notebook>("Notebook");

		Loom::Scene scene("notes");
		Pump();

		Notebook* object = scene.GetRoot().Attach<Notebook>();
		Pump();

		object->note->path = NOTE_PATH;
		object->note->text = "round trip";
		object->note->Save(object->note->path);
		object->pages = 3;

		const std::string text = Loom::SceneSerializer::Serialize(scene.GetRoot());

		CHECK(text.find("round trip") == std::string::npos);

		Loom::GameObject* loaded = Loom::SceneSerializer::Deserialize(text, scene.GetRoot());
		Pump();

		REQUIRE(loaded != nullptr);

		const Notebook* copy = loaded->FindComponent<Notebook>();

		REQUIRE(copy != nullptr);
		CHECK(copy->note->path == NOTE_PATH);
		CHECK(copy->note->text == "round trip");
		CHECK(*copy->pages == 3);
	};
};
