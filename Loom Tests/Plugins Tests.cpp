#include "doctest.h"

// The editor runs on Windows and Linux, but the web test build compiles this too.
#ifndef __EMSCRIPTEN__

#include "HiddenProcess.h"
#include "Plugins.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>


namespace
{
	constexpr const char* LIBRARY_EXTENSION =
#ifdef _WIN32
		".dll";
#else
		".so";
#endif

	struct TempFolder final
	{
		TempFolder() :
			path(std::filesystem::temp_directory_path() / "Loom Plugins Tests")
		{
			std::filesystem::remove_all(path);
			std::filesystem::create_directories(path);
		};

		~TempFolder()
		{
			std::error_code code;
			std::filesystem::remove_all(path, code);
		};

		std::filesystem::path path;
	};

	void WriteFile(const std::filesystem::path& file, const std::string& text)
	{
		std::filesystem::create_directories(file.parent_path());
		std::ofstream(file, std::ios::binary) << text;
	};

	std::string ReadFile(const std::filesystem::path& file)
	{
		std::ifstream in(file, std::ios::binary);

		return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
	};

	std::string Escaped(const std::filesystem::path& path)
	{
		std::string text;

		for (const char letter : path.generic_string())
		{
			if (letter == '\\' || letter == '"')
				text += '\\';

			text += letter;
		};

		return text;
	};

	void WriteManifest(const std::filesystem::path& file, const std::filesystem::path& source, const std::filesystem::path& library)
	{
		std::string text = "{ \"Source\": \"" + Escaped(source) + "\", \"LoomRoot\": \"C:/Loom\"";

		if (!library.empty())
			text += ", \"Library\": \"" + Escaped(library) + "\"";

		WriteFile(file, text + " }");
	};

	const Loom::Plugins::Plugin* Named(const std::vector<Loom::Plugins::Plugin>& plugins, const std::string& name)
	{
		const auto found = std::find_if(
			plugins.begin(),
			plugins.end(),
			[&name](const Loom::Plugins::Plugin& plugin) { return plugin.name == name; });

		return found == plugins.end() ? nullptr : &*found;
	};

	bool Same(const std::filesystem::path& a, const std::filesystem::path& b)
	{
		return a.lexically_normal() == b.lexically_normal();
	};

	constexpr long long EDITOR_TIME = 1'800'000'000;
	constexpr long long AN_HOUR = 3600;

	std::chrono::sys_seconds Seconds(const long long since_epoch)
	{
		return std::chrono::sys_seconds(std::chrono::seconds(since_epoch));
	};

#ifdef _WIN32
	constexpr const char* COMMIT = "-c user.name=Test -c user.email=test@example.invalid commit -q --allow-empty -m ";

	std::string Quote(const std::filesystem::path& path)
	{
		return "\"" + path.string() + "\"";
	};

	std::string Git(const std::filesystem::path& folder)
	{
		return "git -C " + Quote(folder) + " ";
	};

	bool Run(const std::string& command_line, std::string* output = nullptr)
	{
		return Loom::HiddenProcess::Run(
			command_line,
			[output](const std::string& line)
			{
				if (output != nullptr)
					*output += line + '\n';
			});
	};
#endif
};

TEST_SUITE("Plugins")
{
	#pragma region Installed

	TEST_CASE("a library in the user folder loads in every project")
	{
		const TempFolder temp;
		const std::filesystem::path library = temp.path / (std::string("Alpha") + LIBRARY_EXTENSION);
		WriteFile(library, "x");

		const std::vector<Loom::Plugins::Plugin> plugins = Loom::Plugins::Installed(temp.path, { });

		REQUIRE(plugins.size() == 1);
		CHECK(plugins[0].name == "Alpha");
		CHECK(plugins[0].user);
		CHECK_FALSE(plugins[0].project);
		CHECK(Same(plugins[0].library, library));
		CHECK(plugins[0].manifest.empty());
	};

	TEST_CASE("a manifest names its source and the library it builds elsewhere")
	{
		const TempFolder temp;
		const std::filesystem::path user = temp.path / "Extensions";
		const std::filesystem::path source = temp.path / "Map Source";
		const std::filesystem::path library = source / "Build" / (std::string("Map") + LIBRARY_EXTENSION);
		const std::filesystem::path manifest = user / (std::string("Loom Map Editor") + Loom::Plugins::manifest_extension);
		WriteManifest(manifest, source, library);

		const std::vector<Loom::Plugins::Plugin> plugins = Loom::Plugins::Installed(user, { });

		REQUIRE(plugins.size() == 1);
		CHECK(plugins[0].name == "Loom Map Editor");
		CHECK(Same(plugins[0].source, source));
		CHECK(Same(plugins[0].library, library));
		CHECK(Same(plugins[0].manifest, manifest));
		CHECK_FALSE(plugins[0].user);
		CHECK_FALSE(plugins[0].project);
	};

	TEST_CASE("a manifest with no Library and the library of its name are one plugin")
	{
		const TempFolder temp;
		const std::filesystem::path library = temp.path / (std::string("Fixture") + LIBRARY_EXTENSION);
		WriteFile(library, "x");
		WriteManifest(temp.path / (std::string("Fixture") + Loom::Plugins::manifest_extension), temp.path / "Src", { });

		const std::vector<Loom::Plugins::Plugin> plugins = Loom::Plugins::Installed(temp.path, { });

		REQUIRE(plugins.size() == 1);
		CHECK(plugins[0].user);
		CHECK(Same(plugins[0].library, library));
		CHECK_FALSE(plugins[0].manifest.empty());
	};

	TEST_CASE("a project line naming a manifest's library marks it in the project")
	{
		const TempFolder temp;
		const std::filesystem::path user = temp.path / "Extensions";
		const std::filesystem::path library = temp.path / "Src" / (std::string("Map") + LIBRARY_EXTENSION);
		WriteManifest(user / (std::string("Map") + Loom::Plugins::manifest_extension), temp.path / "Src", library);

		const std::string unnormal = (temp.path / "Src" / "." / (std::string("Map") + LIBRARY_EXTENSION)).string();
		const std::vector<Loom::Plugins::Plugin> plugins = Loom::Plugins::Installed(user, { unnormal });

		REQUIRE(plugins.size() == 1);
		CHECK(plugins[0].project);
	};

	TEST_CASE("a project line no installed plugin builds is a plugin of its own, named by its stem")
	{
		const TempFolder temp;
		const std::filesystem::path line = temp.path / "Project" / "Extension" / (std::string("Own") + LIBRARY_EXTENSION);

		const std::vector<Loom::Plugins::Plugin> plugins = Loom::Plugins::Installed(temp.path / "Extensions", { line.string() });

		REQUIRE(plugins.size() == 1);
		CHECK(plugins[0].name == "Own");
		CHECK(plugins[0].project);
		CHECK_FALSE(plugins[0].user);
		CHECK(Same(plugins[0].library, line));
	};

	TEST_CASE("plugins sort by name whatever its case, and other files and folders are not plugins")
	{
		const TempFolder temp;
		WriteFile(temp.path / (std::string("beta") + LIBRARY_EXTENSION), "x");
		WriteFile(temp.path / (std::string("Alpha") + LIBRARY_EXTENSION), "x");
		WriteFile(temp.path / (std::string("Gamma") + LIBRARY_EXTENSION), "x");
		WriteFile(temp.path / "notes.txt", "x");
		WriteFile(temp.path / "Alpha.pdb", "x");
		WriteFile(temp.path / Loom::Plugins::sources_folder / "Delta" / (std::string("Delta") + LIBRARY_EXTENSION), "x");

		const std::vector<Loom::Plugins::Plugin> plugins = Loom::Plugins::Installed(temp.path, { });

		REQUIRE(plugins.size() == 3);
		CHECK(plugins[0].name == "Alpha");
		CHECK(plugins[1].name == "beta");
		CHECK(plugins[2].name == "Gamma");
	};

	TEST_CASE("a missing user folder has no plugins, and a broken manifest is skipped")
	{
		const TempFolder temp;
		CHECK(Loom::Plugins::Installed(temp.path / "Nowhere", { }).empty());

		WriteFile(temp.path / (std::string("Broken") + Loom::Plugins::manifest_extension), "{ not json");
		CHECK(Named(Loom::Plugins::Installed(temp.path, { }), "Broken") == nullptr);
	};

	#pragma endregion

	#pragma region Catalogue

	TEST_CASE("the catalogue lists each entry with a name and repository, in its order")
	{
		const TempFolder temp;
		const std::filesystem::path file = temp.path / Loom::Plugins::catalogue_file;
		WriteFile(file,
			"[ { \"name\": \"B\", \"description\": \"Bee\", \"repository\": \"https://x/b.git\" },"
			"  { \"name\": \"No Repo\" },"
			"  { \"repository\": \"https://x/no-name.git\" },"
			"  { \"name\": \"A\", \"repository\": \"https://x/a.git\" } ]");

		const std::vector<Loom::Plugins::Listing> listings = Loom::Plugins::Catalogue(file);

		REQUIRE(listings.size() == 2);
		CHECK(listings[0].name == "B");
		CHECK(listings[0].description == "Bee");
		CHECK(listings[0].repository == "https://x/b.git");
		CHECK(listings[1].name == "A");
		CHECK(listings[1].description.empty());
	};

	TEST_CASE("a missing, broken or non-array catalogue lists nothing")
	{
		const TempFolder temp;
		CHECK(Loom::Plugins::Catalogue(temp.path / "none.json").empty());

		WriteFile(temp.path / "broken.json", "[ {");
		CHECK(Loom::Plugins::Catalogue(temp.path / "broken.json").empty());

		WriteFile(temp.path / "object.json", "{ \"name\": \"A\", \"repository\": \"r\" }");
		CHECK(Loom::Plugins::Catalogue(temp.path / "object.json").empty());
	};

	TEST_CASE("the catalogue lives with the editor's sources")
	{
		CHECK(Same(Loom::Plugins::CatalogueFile("C:/Loom"), std::filesystem::path("C:/Loom") / "Loom Editor" / Loom::Plugins::catalogue_file));
	};

	TEST_CASE("the catalogue the editor ships reads, and names repositories")
	{
		const std::filesystem::path shipped = std::filesystem::path(__FILE__).parent_path().parent_path() / "Loom Editor" / Loom::Plugins::catalogue_file;
		const std::vector<Loom::Plugins::Listing> listings = Loom::Plugins::Catalogue(shipped);

		REQUIRE_FALSE(listings.empty());

		for (const Loom::Plugins::Listing& listing : listings)
			CHECK_FALSE(listing.repository.empty());
	};

	#pragma endregion

	#pragma region Names and folders

	TEST_CASE("a repository is named by its last segment, without .git")
	{
		CHECK(Loom::Plugins::NameOf("https://github.com/someone/loom-map-editor.git") == "loom-map-editor");
		CHECK(Loom::Plugins::NameOf("https://github.com/someone/loom-map-editor/") == "loom-map-editor");
		CHECK(Loom::Plugins::NameOf("C:\\Repos\\Tool") == "Tool");
		CHECK(Loom::Plugins::NameOf("git@github.com:someone/tool.git") == "tool");
	};

	TEST_CASE("a repository git would read as more than one argument, or as an option, is refused")
	{
		CHECK(Loom::Plugins::IsRepository("https://github.com/someone/tool.git"));
		CHECK(Loom::Plugins::IsRepository("file:///C:/Repos/Tool"));
		CHECK_FALSE(Loom::Plugins::IsRepository(""));
		CHECK_FALSE(Loom::Plugins::IsRepository("\"file:///C:/Repos/Tool\""));
		CHECK_FALSE(Loom::Plugins::IsRepository("--upload-pack=evil"));
		CHECK_FALSE(Loom::Plugins::IsRepository("https://host/a\nb"));
	};

	TEST_CASE("a plugin name is a folder that stays in Sources")
	{
		CHECK(Loom::Plugins::IsFolderName("loom-map-editor"));
		CHECK_FALSE(Loom::Plugins::IsFolderName(""));
		CHECK_FALSE(Loom::Plugins::IsFolderName("."));
		CHECK_FALSE(Loom::Plugins::IsFolderName(".."));
		CHECK_FALSE(Loom::Plugins::IsFolderName("Tool\""));
		CHECK_FALSE(Loom::Plugins::IsFolderName("a/b"));
		CHECK_FALSE(Loom::Plugins::IsFolderName("a\\b"));
		CHECK_FALSE(Loom::Plugins::IsFolderName("C:"));
		CHECK_FALSE(Loom::Plugins::IsFolderName("tool "));
	};

	TEST_CASE("a download goes in the user folder's Sources, under its name")
	{
		CHECK(Same(
			Loom::Plugins::SourceFolder("C:/Ext", "Map"),
			std::filesystem::path("C:/Ext") / Loom::Plugins::sources_folder / "Map"));
	};

	#pragma endregion

	#pragma region Project lines

	TEST_CASE("project lines resolve against the project folder, and other lines are not extensions")
	{
		const std::filesystem::path project = std::filesystem::temp_directory_path() / "Game";
		const std::filesystem::path absolute = std::filesystem::temp_directory_path() / "Elsewhere" / "B.dll";
		const std::string text =
			"name=Game\r\n"
			"extension=Extension/A.dll\r\n"
			"scripts=Scripts/Game.vcxproj\r\n"
			"extension=" + absolute.string() + "\r\n";

		const std::vector<std::string> lines = Loom::Plugins::ProjectExtensions(text, project);

		REQUIRE(lines.size() == 2);
		CHECK(Same(lines[0], project / "Extension" / "A.dll"));
		CHECK(Same(lines[1], absolute));
	};

	TEST_CASE("adding a library to a project appends a relative line and keeps every other line")
	{
		const std::filesystem::path project = std::filesystem::temp_directory_path() / "Game";
		const std::filesystem::path library = project.parent_path() / "Map" / "Map.dll";
		const std::string text = "name=Game\nscripts=Scripts/Game.vcxproj";

		const std::string added = Loom::Plugins::WithExtension(text, library, project);

		CHECK(added == "name=Game\nscripts=Scripts/Game.vcxproj\nextension=../Map/Map.dll\n");

		const std::vector<std::string> lines = Loom::Plugins::ProjectExtensions(added, project);
		REQUIRE(lines.size() == 1);
		CHECK(Same(lines[0], library));
	};

	TEST_CASE("adding a library a line already names, relative or absolute, changes nothing")
	{
		const std::filesystem::path project = std::filesystem::temp_directory_path() / "Game";
		const std::filesystem::path library = project / "Extension" / "A.dll";
		const std::string relative = "name=Game\nextension=Extension/A.dll\n";
		const std::string absolute = "name=Game\nextension=" + library.string() + "\n";

		CHECK(Loom::Plugins::WithExtension(relative, library, project) == relative);
		CHECK(Loom::Plugins::WithExtension(absolute, library, project) == absolute);
	};

	TEST_CASE("removing a library takes every line naming it and leaves the rest")
	{
		const std::filesystem::path project = std::filesystem::temp_directory_path() / "Game";
		const std::filesystem::path library = project / "Extension" / "A.dll";
		const std::string text =
			"name=Game\n"
			"extension=Extension/A.dll\n"
			"extension=Extension/B.dll\n"
			"extension=" + library.string() + "\n"
			"component=Map:Terrain\n";

		CHECK(Loom::Plugins::WithoutExtension(text, library, project) ==
			"name=Game\n"
			"extension=Extension/B.dll\n"
			"component=Map:Terrain\n");
	};

	TEST_CASE("adding then removing a library gives the project text back")
	{
		const std::filesystem::path project = std::filesystem::temp_directory_path() / "Game";
		const std::filesystem::path library = project.parent_path() / "Tool" / "Tool.dll";
		const std::string text = "name=Game\nextension=Extension/B.dll\n";

		CHECK(Loom::Plugins::WithoutExtension(Loom::Plugins::WithExtension(text, library, project), library, project) == text);
	};

	#pragma endregion

	#pragma region Files

	TEST_CASE("adding a library copies it into the user folder, over one of its name")
	{
		const TempFolder temp;
		const std::filesystem::path original = temp.path / "Built" / (std::string("Tool") + LIBRARY_EXTENSION);
		const std::filesystem::path user = temp.path / "Extensions";
		WriteFile(original, "new");
		WriteFile(user / original.filename(), "old");

		std::string error;
		const std::filesystem::path copy = Loom::Plugins::AddLibrary(original, user, &error);

		CHECK(error.empty());
		CHECK(Same(copy, user / original.filename()));
		CHECK(ReadFile(copy) == "new");
		CHECK(std::filesystem::exists(original));
	};

	TEST_CASE("adding a library that is not there says why and copies nothing")
	{
		const TempFolder temp;
		std::string error;

		CHECK(Loom::Plugins::AddLibrary(temp.path / "none.dll", temp.path / "Extensions", &error).empty());
		CHECK_FALSE(error.empty());
		CHECK_FALSE(std::filesystem::exists(temp.path / "Extensions" / "none.dll"));
	};

	TEST_CASE("removing a downloaded plugin deletes its manifest, its library and its download")
	{
		const TempFolder temp;
		const std::filesystem::path source = Loom::Plugins::SourceFolder(temp.path, "Map");
		const std::filesystem::path library = temp.path / (std::string("Map") + LIBRARY_EXTENSION);
		WriteFile(source / "update-extension.ps1", "x");
		WriteFile(library, "x");
		WriteManifest(temp.path / (std::string("Map") + Loom::Plugins::manifest_extension), source, { });

		const std::vector<Loom::Plugins::Plugin> plugins = Loom::Plugins::Installed(temp.path, { });
		REQUIRE(plugins.size() == 1);

		std::string error;
		CHECK(Loom::Plugins::Remove(plugins[0], temp.path, &error));
		CHECK(error.empty());
		CHECK(Loom::Plugins::Installed(temp.path, { }).empty());
		CHECK_FALSE(std::filesystem::exists(source));
		CHECK_FALSE(std::filesystem::exists(library));
	};

	TEST_CASE("removing a plugin built elsewhere leaves its source and library where they are")
	{
		const TempFolder temp;
		const std::filesystem::path user = temp.path / "Extensions";
		const std::filesystem::path source = temp.path / "My Tool";
		const std::filesystem::path library = source / "Build" / (std::string("Tool") + LIBRARY_EXTENSION);
		WriteFile(library, "x");
		WriteManifest(user / (std::string("Tool") + Loom::Plugins::manifest_extension), source, library);

		const std::vector<Loom::Plugins::Plugin> plugins = Loom::Plugins::Installed(user, { });
		REQUIRE(plugins.size() == 1);

		std::string error;
		CHECK(Loom::Plugins::Remove(plugins[0], user, &error));
		CHECK(Loom::Plugins::Installed(user, { }).empty());
		CHECK(std::filesystem::exists(library));
	};

	TEST_CASE("removing a plugin only a project names deletes nothing")
	{
		const TempFolder temp;
		const std::filesystem::path library = temp.path / "Project" / (std::string("Own") + LIBRARY_EXTENSION);
		WriteFile(library, "x");

		const std::vector<Loom::Plugins::Plugin> plugins = Loom::Plugins::Installed(temp.path / "Extensions", { library.string() });
		REQUIRE(plugins.size() == 1);

		std::string error;
		Loom::Plugins::Remove(plugins[0], temp.path / "Extensions", &error);
		CHECK(std::filesystem::exists(library));
	};

	#pragma endregion

	#pragma region Updates

	TEST_CASE("a plugin is up to date when built after its editor and its source's last commit, and not behind")
	{
		Loom::Plugins::Freshness freshness;
		freshness.editor = Seconds(EDITOR_TIME);
		freshness.commit = Seconds(EDITOR_TIME);
		freshness.library = Seconds(EDITOR_TIME + AN_HOUR);

		CHECK(Loom::Plugins::UpdateReason(freshness).empty());
	};

	TEST_CASE("a plugin with no library is not built, whatever else holds")
	{
		Loom::Plugins::Freshness freshness;
		freshness.editor = Seconds(EDITOR_TIME);
		freshness.behind = 3;

		CHECK(Loom::Plugins::UpdateReason(freshness) == "Not built");
	};

	TEST_CASE("a plugin behind its remote says by how many commits, before anything local")
	{
		Loom::Plugins::Freshness freshness;
		freshness.editor = Seconds(EDITOR_TIME + AN_HOUR);
		freshness.library = Seconds(EDITOR_TIME);
		freshness.behind = 1;

		CHECK(Loom::Plugins::UpdateReason(freshness) == "1 commit behind its remote");

		freshness.behind = 206;

		CHECK(Loom::Plugins::UpdateReason(freshness) == "206 commits behind its remote");
	};

	TEST_CASE("a source committed after its library was built needs an update, even when the editor is older")
	{
		Loom::Plugins::Freshness freshness;
		freshness.editor = Seconds(EDITOR_TIME - AN_HOUR);
		freshness.library = Seconds(EDITOR_TIME);
		freshness.commit = Seconds(EDITOR_TIME + AN_HOUR);

		CHECK(Loom::Plugins::UpdateReason(freshness) == "Source changed since it was built");
	};

	TEST_CASE("a library built before the editor needs an update, with or without a repository")
	{
		Loom::Plugins::Freshness freshness;
		freshness.editor = Seconds(EDITOR_TIME + AN_HOUR);
		freshness.library = Seconds(EDITOR_TIME);

		CHECK(Loom::Plugins::UpdateReason(freshness) == "Built before this editor");

		freshness.commit = Seconds(EDITOR_TIME - AN_HOUR);

		CHECK(Loom::Plugins::UpdateReason(freshness) == "Built before this editor");
	};

	TEST_CASE("a library's write time is read on the system clock, and a missing one has none")
	{
		const TempFolder temp;
		const std::filesystem::path library = temp.path / (std::string("Alpha") + LIBRARY_EXTENSION);
		const std::filesystem::path older = temp.path / (std::string("Beta") + LIBRARY_EXTENSION);
		WriteFile(library, "x");
		WriteFile(older, "x");
		std::filesystem::last_write_time(older, std::filesystem::last_write_time(library) - std::chrono::seconds(AN_HOUR));

		const std::optional<std::chrono::sys_seconds> read = Loom::Plugins::WriteTime(library);
		const std::optional<std::chrono::sys_seconds> read_older = Loom::Plugins::WriteTime(older);

		REQUIRE(read.has_value());
		REQUIRE(read_older.has_value());
		CHECK(std::chrono::abs(std::chrono::system_clock::now() - *read) < std::chrono::minutes(1));
		CHECK(std::chrono::abs((*read - *read_older) - std::chrono::seconds(AN_HOUR)) <= std::chrono::seconds(1));
		CHECK_FALSE(Loom::Plugins::WriteTime(temp.path / "Missing.dll").has_value());
	};

	TEST_CASE("a library's source is the nearest folder above it holding update-extension.ps1")
	{
		const TempFolder temp;
		const std::filesystem::path source = temp.path / "Corrin Code";
		const std::filesystem::path library = source / "Build" / "Loom Extension" / (std::string("Corrin Code Loom") + LIBRARY_EXTENSION);
		WriteFile(temp.path / "update-extension.ps1", "");
		WriteFile(source / "update-extension.ps1", "");
		WriteFile(library, "x");

		CHECK(Same(Loom::Plugins::SourceOf(library), source));
	};

	TEST_CASE("a library with no update-extension.ps1 above it has no source")
	{
		const TempFolder temp;
		const std::filesystem::path library = temp.path / "Loose" / (std::string("Alpha") + LIBRARY_EXTENSION);
		WriteFile(library, "x");

		CHECK(Loom::Plugins::SourceOf(library).empty());
	};

	TEST_CASE("a project extension with no manifest finds its source above its library")
	{
		const TempFolder temp;
		const std::filesystem::path source = temp.path / "Corrin Code";
		const std::filesystem::path library = source / "Build" / "Loom Extension" / (std::string("Corrin Code Loom") + LIBRARY_EXTENSION);
		WriteFile(source / "update-extension.ps1", "");
		WriteFile(library, "x");
		std::filesystem::create_directories(temp.path / "Extensions");

		const std::vector<Loom::Plugins::Plugin> plugins = Loom::Plugins::Installed(temp.path / "Extensions", { library.string() });

		REQUIRE(plugins.size() == 1);
		CHECK(plugins[0].project);
		CHECK(plugins[0].manifest.empty());
		CHECK(Same(plugins[0].source, source));
	};

	#pragma endregion

#ifdef _WIN32
	#pragma region Commands

	TEST_CASE("a download clones the repository, and a second one into the same folder fails")
	{
		const TempFolder temp;
		const std::filesystem::path repository = temp.path / "Origin";
		WriteFile(repository / "update-extension.ps1", "param([string] $LoomRoot)\n");

		const std::string git = "git -C \"" + repository.string() + "\" ";
		REQUIRE(Run(git + "init -q"));
		REQUIRE(Run(git + "add -A"));
		REQUIRE(Run(git + "-c user.name=Test -c user.email=test@example.invalid commit -q -m first"));

		const std::filesystem::path destination = Loom::Plugins::SourceFolder(temp.path / "Extensions", "Origin");
		const std::string url = "file:///" + repository.generic_string();

		CHECK(Run(Loom::Plugins::DownloadCommand(url, destination)));
		CHECK(std::filesystem::exists(destination / "update-extension.ps1"));
		CHECK_FALSE(Run(Loom::Plugins::DownloadCommand(url, destination)));
	};

	TEST_CASE("a build runs the source's update-extension.ps1 against the editor's tree")
	{
		const TempFolder temp;
		const std::filesystem::path source = temp.path / "Source Folder";
		const std::filesystem::path marker = temp.path / "built.txt";
		WriteFile(source / "update-extension.ps1",
			"param([Parameter(Mandatory)] [string] $LoomRoot)\n"
			"Set-Content -LiteralPath '" + marker.string() + "' -Value $LoomRoot -NoNewline\n");

		const std::string root = (temp.path / "Loom Root").string();

		CHECK(Run(Loom::Plugins::BuildCommand(source, root, temp.path / "Extensions")));
		CHECK(ReadFile(marker) == root);
	};

	TEST_CASE("a build tells update-extension.ps1 the editor's extensions folder, where it writes its manifest")
	{
		const TempFolder temp;
		const std::filesystem::path source = temp.path / "Source Folder";
		const std::filesystem::path extensions = temp.path / "Editor's Extensions";
		const std::filesystem::path marker = temp.path / "built.txt";
		WriteFile(source / "update-extension.ps1",
			"param([Parameter(Mandatory)] [string] $LoomRoot, [string] $Extensions = 'the default folder')\n"
			"Set-Content -LiteralPath '" + marker.string() + "' -Value $Extensions -NoNewline\n");

		CHECK(Run(Loom::Plugins::BuildCommand(source, "C:/Loom", extensions)));
		CHECK(ReadFile(marker) == extensions.string());
	};

	TEST_CASE("a build of an update-extension.ps1 with no Extensions parameter still runs")
	{
		const TempFolder temp;
		const std::filesystem::path marker = temp.path / "built.txt";
		WriteFile(temp.path / "update-extension.ps1",
			"param([Parameter(Mandatory)] [string] $LoomRoot)\n"
			"Set-Content -LiteralPath '" + marker.string() + "' -Value ran -NoNewline\n");

		CHECK(Run(Loom::Plugins::BuildCommand(temp.path, "C:/Loom", temp.path / "Extensions")));
		CHECK(ReadFile(marker) == "ran");
	};

	TEST_CASE("a failing build fails")
	{
		const TempFolder temp;
		WriteFile(temp.path / "update-extension.ps1", "param([string] $LoomRoot)\nthrow 'no'\n");

		CHECK_FALSE(Run(Loom::Plugins::BuildCommand(temp.path, "C:/Loom", temp.path / "Extensions")));
	};

	TEST_CASE("installing into a project runs install.ps1 with the project, and -Uninstall to take it out")
	{
		const TempFolder temp;
		const std::filesystem::path marker = temp.path / "installed.txt";
		const std::filesystem::path project = temp.path / "My Game";
		WriteFile(temp.path / "install.ps1",
			"param([string] $Project, [switch] $Uninstall)\n"
			"Set-Content -LiteralPath '" + marker.string() + "' -Value \"$Project|$Uninstall\" -NoNewline\n");

		CHECK(Run(Loom::Plugins::InstallCommand(temp.path, project, false)));
		CHECK(ReadFile(marker) == project.string() + "|False");

		CHECK(Run(Loom::Plugins::InstallCommand(temp.path, project, true)));
		CHECK(ReadFile(marker) == project.string() + "|True");
	};

	TEST_CASE("an install.ps1 with no Project parameter, or none at all, is left alone")
	{
		const TempFolder temp;
		const std::filesystem::path marker = temp.path / "ran.txt";

		CHECK(Run(Loom::Plugins::InstallCommand(temp.path / "Nothing Here", temp.path, false)));

		WriteFile(temp.path / "install.ps1",
			"param()\n"
			"Set-Content -LiteralPath '" + marker.string() + "' -Value ran\n");

		CHECK(Run(Loom::Plugins::InstallCommand(temp.path, temp.path / "Game", false)));
		CHECK_FALSE(std::filesystem::exists(marker));
	};

	TEST_CASE("a repository reports its last commit, how far behind its upstream it is, and fast-forwards")
	{
		const TempFolder temp;
		const std::filesystem::path origin = temp.path / "Origin";
		const std::filesystem::path clone = temp.path / "Clone";

		REQUIRE(Run("git init -q -b main " + Quote(origin)));
		REQUIRE(Run(Git(origin) + COMMIT + "first"));
		REQUIRE(Run("git clone -q " + Quote(origin) + " " + Quote(clone)));
		REQUIRE(Run(Git(origin) + COMMIT + "second"));
		REQUIRE(Run(Git(origin) + COMMIT + "third"));

		std::string behind;
		REQUIRE(Run(Loom::Plugins::BehindCommand(clone), &behind));
		CHECK(std::stoi(behind) == 0);

		REQUIRE(Run(Loom::Plugins::FetchCommand(clone)));
		behind.clear();
		REQUIRE(Run(Loom::Plugins::BehindCommand(clone), &behind));
		CHECK(std::stoi(behind) == 2);

		std::string last;
		std::string expected;
		REQUIRE(Run(Loom::Plugins::LastCommitCommand(clone), &last));
		REQUIRE(Run(Git(clone) + "log -1 --format=%ct", &expected));
		CHECK(std::stoll(last) == std::stoll(expected));

		REQUIRE(Run(Loom::Plugins::PullCommand(clone)));
		behind.clear();
		REQUIRE(Run(Loom::Plugins::BehindCommand(clone), &behind));
		CHECK(std::stoi(behind) == 0);
	};

	TEST_CASE("a repository with commits of its own cannot fast-forward onto its upstream")
	{
		const TempFolder temp;
		const std::filesystem::path origin = temp.path / "Origin";
		const std::filesystem::path clone = temp.path / "Clone";

		REQUIRE(Run("git init -q -b main " + Quote(origin)));
		REQUIRE(Run(Git(origin) + COMMIT + "first"));
		REQUIRE(Run("git clone -q " + Quote(origin) + " " + Quote(clone)));
		REQUIRE(Run(Git(origin) + COMMIT + "theirs"));
		REQUIRE(Run(Git(clone) + COMMIT + "ours"));
		REQUIRE(Run(Loom::Plugins::FetchCommand(clone)));

		CHECK_FALSE(Run(Loom::Plugins::PullCommand(clone)));
	};

	TEST_CASE("a folder that is not a repository fails the git commands rather than reporting nothing to do")
	{
		const TempFolder temp;

		CHECK_FALSE(Run(Loom::Plugins::LastCommitCommand(temp.path)));
		CHECK_FALSE(Run(Loom::Plugins::BehindCommand(temp.path)));
	};

	TEST_CASE("a failing install fails")
	{
		const TempFolder temp;
		WriteFile(temp.path / "install.ps1", "param([string] $Project)\nthrow 'no'\n");

		CHECK_FALSE(Run(Loom::Plugins::InstallCommand(temp.path, temp.path / "Game", false)));
	};

	#pragma endregion
#endif
};

#endif
