#include "doctest.h"

// The editor runs on Windows and Linux, but the web test build compiles this too.
#ifndef __EMSCRIPTEN__

#include "Test Support.h"

#include "EditorLog.h"
#include "ProjectTemplate.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <string>
#include <utility>
#include <vector>


#pragma region Helpers

namespace
{
	// An empty folder under the temp directory, gone again afterwards.
	struct Folder
	{
		std::filesystem::path path;

		explicit Folder(const std::string& name)
			: path(std::filesystem::temp_directory_path() / name)
		{
			std::filesystem::remove_all(path);
			std::filesystem::create_directories(path);
		};

		~Folder()
		{
			std::error_code code;
			std::filesystem::remove_all(path, code);
		};
	};

	std::string ReadAll(const std::filesystem::path& path)
	{
		std::ifstream in(path);
		return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
	};

	// A folder with a project file in it and nothing else, gone afterwards.
	struct ProjectFolder
	{
		std::filesystem::path root;
		std::filesystem::path file;

		ProjectFolder(const std::string& folder, const std::string& text)
			: root(std::filesystem::temp_directory_path() / folder),
			  file(root / "Game.loomproject")
		{
			std::filesystem::remove_all(root);
			std::filesystem::create_directories(root);

			std::ofstream(file) << text;
		};

		~ProjectFolder()
		{
			std::error_code code;
			std::filesystem::remove_all(root, code);
		};

		void Add(const std::filesystem::path& relative, const std::string& text) const
		{
			std::filesystem::create_directories((root / relative).parent_path());
			std::ofstream(root / relative) << text;
		};

		std::string Ensure(std::string* error = nullptr) const
		{
			return Loom::ProjectTemplate::EnsureScripts(file.string(), error);
		};

		std::string Text() const
		{
			std::ifstream in(file);
			return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
		};
	};

	const char* const script_module = "<Project><PreprocessorDefinitions>LOOM_SCRIPT_MODULE</PreprocessorDefinitions>"
		"<TargetName>Found</TargetName></Project>";

	// The parts of a scripts project the template wrote before it precompiled
	// the engine's header, with the engine named relative to the project.
	const char* const unprecompiled =
		"<Project>\r\n"
		"  <ItemDefinitionGroup>\r\n"
		"    <ClCompile>\r\n"
		"      <PreprocessorDefinitions>LOOM_SCRIPT_MODULE;%(PreprocessorDefinitions)</PreprocessorDefinitions>\r\n"
		"      <AdditionalIncludeDirectories>..\\Engine\\Loom WASM;..\\Engine\\Loom ImGui</AdditionalIncludeDirectories>\r\n"
		"    </ClCompile>\r\n"
		"  </ItemDefinitionGroup>\r\n"
		"  <ItemGroup>\r\n"
		"    <ClCompile Include=\"**\\*.hpp\">\r\n"
		"      <CompileAs>CompileAsCpp</CompileAs>\r\n"
		"    </ClCompile>\r\n"
		"  </ItemGroup>\r\n"
		"</Project>\r\n";

	std::string ReadBytes(const std::filesystem::path& path)
	{
		std::ifstream in(path, std::ios::binary);
		return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
	};

	size_t CountFiles(const std::filesystem::path& root, const std::string& extension)
	{
		size_t count = 0;

		for (const auto& entry : std::filesystem::recursive_directory_iterator(root))
		{
			if (entry.is_regular_file() && entry.path().extension() == extension)
				count++;
		};

		return count;
	};

	size_t Count(const std::string& text, const std::string& part)
	{
		size_t count = 0;

		for (size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + part.size()))
			count++;

		return count;
	};
};

#pragma endregion


TEST_SUITE("ProjectTemplate")
{
	#pragma region Project Files

	TEST_CASE("a project without a project file gets one pointing at new scripts")
	{
		const Folder project("loom template My Game");

		std::string error;

		const std::string scripts = Loom::ProjectTemplate::AddScripts(project.path.string(), "My Game", &error);

		REQUIRE_MESSAGE(!scripts.empty(), error);

		CHECK(scripts == (project.path / "Scripts" / "MyGameScripts.vcxproj").string());
		CHECK(scripts == Loom::ProjectTemplate::ScriptsProject(project.path.string(), "My Game"));
		CHECK(std::filesystem::exists(project.path / "Scripts" / "MyGameScripts.sln"));
		CHECK(ReadAll(scripts).find("<RootNamespace>MyGameScripts</RootNamespace>") != std::string::npos);

		const std::string vcxproj = ReadAll(scripts);

		CHECK(vcxproj.find("<PrecompiledHeader>Use</PrecompiledHeader>") != std::string::npos);
		CHECK(vcxproj.find("<ForcedIncludeFiles>Loom.h;") != std::string::npos);
		CHECK(vcxproj.find("<ClCompile Include=\"" + Loom::ProjectTemplate::EngineRoot() + "\\Loom WASM\\Loom.h\">") != std::string::npos);
		CHECK(vcxproj.find("<PrecompiledHeader>Create</PrecompiledHeader>") != std::string::npos);
		CHECK(vcxproj.find("<ObjectFileName>$(IntDir)Loom.h.obj</ObjectFileName>") != std::string::npos);
		CHECK(vcxproj.find("{PCH_") == std::string::npos);
		CHECK(vcxproj.find("{HEADERS}") == std::string::npos);
		CHECK(vcxproj.find("<ProjectConfiguration Include=\"Final|x64\">") != std::string::npos);
		CHECK(vcxproj.find("<Import Project=\"" + Loom::ProjectTemplate::EngineRoot() + "\\Property Files\\Final.props\"") != std::string::npos);
		CHECK(vcxproj.find("<Import Project=\"" + Loom::ProjectTemplate::EngineRoot() + "\\Property Files\\Clang.props\" />") != std::string::npos);
		CHECK(vcxproj.find("<PlatformToolset>") == std::string::npos);
		CHECK(ReadAll(project.path / "Scripts" / "MyGameScripts.sln").find("Final|x64 = Final|x64") != std::string::npos);
		CHECK(CountFiles(project.path, ".hpp") == 0);
		CHECK_FALSE(std::filesystem::exists(project.path / "Scripts" / "SpinningTriangle.hpp"));
		CHECK(ReadAll(project.path / "Scripts" / "Directory.Build.props").find("<ReadOnlyProject>true</ReadOnlyProject>") != std::string::npos);

		const std::string file = ReadAll(project.path / "MyGame.loomproject");

		CHECK(file.find("name=MyGame\n") != std::string::npos);
		CHECK(file.find("scripts=Scripts/MyGameScripts.vcxproj\n") != std::string::npos);
		CHECK(file.find("library=Build/MyGameScripts.dll\n") != std::string::npos);
	};

	TEST_CASE("a project named with a hyphen declares its scripts in a namespace that is an identifier")
	{
		const Folder folder("loom template hyphen");

		std::string error;

		REQUIRE_MESSAGE(!Loom::ProjectTemplate::Create(folder.path.string(), "Project-Name", &error).empty(), error);

		const std::filesystem::path scripts = folder.path / "Project-Name" / "Scripts";

		std::string vcxproj;

		for (const auto& entry : std::filesystem::directory_iterator(scripts))
		{
			if (entry.path().extension() == ".vcxproj")
				vcxproj = ReadAll(entry.path());
		};

		CHECK(vcxproj.find("<RootNamespace>Project_NameScripts</RootNamespace>") != std::string::npos);
		CHECK(vcxproj.find("<RootNamespace>Project-Name") == std::string::npos);
	};

	TEST_CASE("a new project has no starter script or shader of its own and its scene uses the built-in Lit")
	{
		const Folder folder("loom template no starter");

		std::string error;

		REQUIRE_MESSAGE(!Loom::ProjectTemplate::Create(folder.path.string(), "Starter", &error).empty(), error);

		const std::filesystem::path project = folder.path / "Starter";
		const std::string readme = ReadAll(project / "README.txt");
		const std::string scene = ReadAll(project / "Scenes" / "Main.loomscene");

		CHECK(CountFiles(project, ".hpp") == 0);
		CHECK(CountFiles(project, ".shader") == 0);
		CHECK_FALSE(std::filesystem::exists(project / "Assets" / "Lit.shader"));
		CHECK_FALSE(readme.empty());
		CHECK(readme.find("SpinningTriangle") == std::string::npos);
		CHECK(readme.find("Lit.shader") == std::string::npos);
		CHECK(scene.find("Loom/Lit.shader") != std::string::npos);
		CHECK(scene.find("Assets/Lit.shader") == std::string::npos);
	};

	TEST_CASE("an existing project file keeps what it had and is pointed at the scripts once")
	{
		const Folder project("loom template existing");

		std::ofstream(project.path / "Game.loomproject") << "name=Game";

		REQUIRE_FALSE(Loom::ProjectTemplate::AddScripts(project.path.string(), "Game").empty());
		REQUIRE_FALSE(Loom::ProjectTemplate::AddScripts(project.path.string(), "Game").empty());

		CHECK(ReadAll(project.path / "Game.loomproject") ==
			"name=Game\n"
			"scripts=Scripts/GameScripts.vcxproj\n"
			"library=Build/GameScripts.dll\n");
	};

	TEST_CASE("an extension line is read by its key, relative or absolute, and other lines are not")
	{
		CHECK(Loom::ProjectTemplate::ValueOf("extension=../Build/Ext.dll", Loom::ProjectTemplate::extension_key) == "../Build/Ext.dll");
		CHECK(Loom::ProjectTemplate::ValueOf("extension=C:/Ext/Ext.dll", Loom::ProjectTemplate::extension_key) == "C:/Ext/Ext.dll");
		CHECK(Loom::ProjectTemplate::ValueOf("extension=", Loom::ProjectTemplate::extension_key).empty());
		CHECK(Loom::ProjectTemplate::ValueOf("library=Build/A.dll", Loom::ProjectTemplate::extension_key).empty());
		CHECK(Loom::ProjectTemplate::ValueOf("extensions=A.dll", Loom::ProjectTemplate::extension_key).empty());
	};

	TEST_CASE("a project file keeps its extension lines when it is pointed at the scripts")
	{
		const Folder project("loom template extensions");

		std::ofstream(project.path / "Game.loomproject") << "name=Game\nextension=../One.dll\nextension=Two.dll\n";

		REQUIRE_FALSE(Loom::ProjectTemplate::AddScripts(project.path.string(), "Game").empty());

		const std::string text = ReadAll(project.path / "Game.loomproject");

		CHECK(text.find("extension=../One.dll\n") != std::string::npos);
		CHECK(text.find("extension=Two.dll\n") != std::string::npos);
	};

	TEST_CASE("a name MSBuild cannot take is made into one it can")
	{
		CHECK(Loom::ProjectTemplate::UsableName("My Game!") == "MyGame");
		CHECK(Loom::ProjectTemplate::UsableName("3D") == "Project3D");
		CHECK(Loom::ProjectTemplate::UsableName("   ") == "Project");
		CHECK(Loom::ProjectTemplate::UsableName(std::string(Loom::ProjectTemplate::maxNameLength * 2, 'a')).size() ==
			Loom::ProjectTemplate::maxNameLength);
	};

	TEST_CASE("a project file that names its scripts project is left alone")
	{
		const ProjectFolder project("loom template named", "name=Game\nscripts=Code/Game.vcxproj\nlibrary=Out/Game.dll\n");
		project.Add("Code/Game.vcxproj", script_module);

		const std::string before = project.Text();

		CHECK(project.Ensure() == (project.root / "Code" / "Game.vcxproj").lexically_normal().string());
		CHECK(project.Text() == before);
	};

	#pragma endregion

	#pragma region Scripts Projects

	TEST_CASE("a scripts project anywhere under the folder is found and written in")
	{
		const ProjectFolder project("loom template found", "name=Game\n");
		project.Add("Source/Deep/Found.vcxproj", script_module);
		project.Add("Tools/Other.vcxproj", "<Project></Project>");

		CHECK(project.Ensure() == (project.root / "Source" / "Deep" / "Found.vcxproj").lexically_normal().string());

		const std::string text = project.Text();

		CHECK(text.find("name=Game\n") != std::string::npos);
		CHECK(text.find("scripts=Source/Deep/Found.vcxproj\n") != std::string::npos);
		CHECK(text.find("library=Build/Found.dll\n") != std::string::npos);
	};

	TEST_CASE("a found scripts project's library is where its OutDir builds it")
	{
		const ProjectFolder project("loom template out dir", "name=Game\n");
		project.Add("Source/Found.vcxproj",
			"<Project><PreprocessorDefinitions>LOOM_SCRIPT_MODULE</PreprocessorDefinitions>"
			"<OutDir>..\\Bin\\</OutDir><TargetName>Found</TargetName></Project>");

		REQUIRE_FALSE(project.Ensure().empty());

		CHECK(project.Text().find("library=Bin/Found.dll\n") != std::string::npos);
	};

	TEST_CASE("an OutDir made of macros leaves the library in the build folder")
	{
		const ProjectFolder project("loom template out dir macro", "name=Game\n");
		project.Add("Source/Found.vcxproj",
			"<Project><PreprocessorDefinitions>LOOM_SCRIPT_MODULE</PreprocessorDefinitions>"
			"<OutDir>$(SolutionDir)Out\\</OutDir><TargetName>Found</TargetName></Project>");

		REQUIRE_FALSE(project.Ensure().empty());

		CHECK(project.Text().find("library=Build/Found.dll\n") != std::string::npos);
	};

	TEST_CASE("a scripts project that is named but gone is looked for again")
	{
		const ProjectFolder project("loom template gone", "name=Game\nscripts=Old/Gone.vcxproj\nlibrary=Old/Gone.dll\n");
		project.Add("Scripts/Found.vcxproj", script_module);

		CHECK(project.Ensure() == (project.root / "Scripts" / "Found.vcxproj").lexically_normal().string());

		const std::string text = project.Text();

		CHECK(text.find("Gone") == std::string::npos);
		CHECK(text.find("scripts=Scripts/Found.vcxproj\n") != std::string::npos);
	};

	TEST_CASE("a scripts project from before the engine's header was precompiled is given it, once")
	{
		const Folder project("loom template precompile");
		const std::filesystem::path scripts = project.path / "Game.vcxproj";

		std::ofstream(scripts, std::ios::binary) << unprecompiled;

		REQUIRE(Loom::ProjectTemplate::Precompile(scripts.string()));
		REQUIRE(Loom::ProjectTemplate::Precompile(scripts.string()));

		const std::string text = ReadBytes(scripts);

		CHECK(Count(text, "      <PrecompiledHeader>Use</PrecompiledHeader>\r\n") == 1);
		CHECK(Count(text, "<ForcedIncludeFiles>Loom.h;") == 1);
		CHECK(Count(text, "    <ClCompile Include=\"..\\Engine\\Loom WASM\\Loom.h\">\r\n") == 1);
		CHECK(text.find("Loom WASM\\Loom.h\"") < text.find("<ClCompile Include=\"**"));
		CHECK(text.find("<PrecompiledHeader>Use") < text.find("<PreprocessorDefinitions>LOOM_SCRIPT_MODULE"));
		CHECK(Count(text, "\n") == Count(text, "\r\n"));
	};

	TEST_CASE("a scripts project from before Tests ran its cases is given async exceptions, once")
	{
		const Folder project("loom template catch crashes");
		const std::filesystem::path scripts = project.path / "Game.vcxproj";

		std::ofstream(scripts, std::ios::binary) << unprecompiled;

		REQUIRE(Loom::ProjectTemplate::CatchCrashes(scripts.string()));
		REQUIRE(Loom::ProjectTemplate::CatchCrashes(scripts.string()));

		const std::string text = ReadBytes(scripts);

		CHECK(Count(text, "      <ExceptionHandling>Async</ExceptionHandling>\r\n") == 1);
		CHECK(text.find("<ExceptionHandling>") < text.find("<PreprocessorDefinitions>LOOM_SCRIPT_MODULE"));
		CHECK(Count(text, "\n") == Count(text, "\r\n"));
	};

	TEST_CASE("a scripts project with exception handling of its own keeps it")
	{
		const Folder project("loom template own exceptions");
		const std::filesystem::path scripts = project.path / "Game.vcxproj";
		const std::string own = "<Project><ExceptionHandling>Sync</ExceptionHandling><PreprocessorDefinitions>LOOM_SCRIPT_MODULE</PreprocessorDefinitions></Project>";

		std::ofstream(scripts, std::ios::binary) << own;

		REQUIRE(Loom::ProjectTemplate::CatchCrashes(scripts.string()));

		CHECK(ReadBytes(scripts) == own);
	};

	// A scripts project from before the engine built with clang-cl.
	const char* const msvc_scripts =
		"<Project>\r\n"
		"  <Import Project=\"$(VCTargetsPath)\\Microsoft.Cpp.Default.props\" />\r\n"
		"  <PropertyGroup Condition=\"'$(Configuration)'=='Debug'\">\r\n"
		"    <PlatformToolset>v145</PlatformToolset>\r\n"
		"  </PropertyGroup>\r\n"
		"  <PropertyGroup Condition=\"'$(Configuration)'=='Release'\">\r\n"
		"    <PlatformToolset>v143</PlatformToolset>\r\n"
		"  </PropertyGroup>\r\n"
		"  <ItemDefinitionGroup>\r\n"
		"    <ClCompile>\r\n"
		"      <PreprocessorDefinitions>LOOM_SCRIPT_MODULE;%(PreprocessorDefinitions)</PreprocessorDefinitions>\r\n"
		"    </ClCompile>\r\n"
		"  </ItemDefinitionGroup>\r\n"
		"</Project>\r\n";

	TEST_CASE("a scripts project on an MSVC toolset is moved onto the engine's Clang.props, once")
	{
		const Folder project("loom template use clang");
		const std::filesystem::path scripts = project.path / "Game.vcxproj";

		std::ofstream(scripts, std::ios::binary) << msvc_scripts;

		REQUIRE(Loom::ProjectTemplate::UseClang(scripts.string()));
		REQUIRE(Loom::ProjectTemplate::UseClang(scripts.string()));

		const std::string text = ReadBytes(scripts);
		const std::string import = "  <Import Project=\"" + Loom::ProjectTemplate::EngineRoot() + "\\Property Files\\Clang.props\" />\r\n";

		CHECK(Count(text, import) == 1);
		CHECK(text.find("Microsoft.Cpp.Default.props\" />\r\n" + import) != std::string::npos);
		CHECK(text.find("<PlatformToolset>") == std::string::npos);
		CHECK(text.find("<PropertyGroup Condition=\"'$(Configuration)'=='Release'\">\r\n  </PropertyGroup>") != std::string::npos);
		CHECK(Count(text, "\n") == Count(text, "\r\n"));
	};

	TEST_CASE("a scripts project naming a toolset of its own keeps it")
	{
		const Folder project("loom template own toolset");
		const std::filesystem::path scripts = project.path / "Game.vcxproj";
		const std::string own = "<Project><Import Project=\"Microsoft.Cpp.Default.props\" />\n<PlatformToolset>v145</PlatformToolset>\n"
			"<PlatformToolset>ClangCL</PlatformToolset><PreprocessorDefinitions>LOOM_SCRIPT_MODULE</PreprocessorDefinitions></Project>";

		std::ofstream(scripts, std::ios::binary) << own;

		REQUIRE(Loom::ProjectTemplate::UseClang(scripts.string()));

		CHECK(ReadBytes(scripts) == own);
	};

	TEST_CASE("every engine and demo project builds with the engine's Clang.props")
	{
		const std::filesystem::path root = Loom::ProjectTemplate::EngineRoot();
		const std::string skipped[] = { "External Libraries", "x64", "Build", "node_modules", ".git", ".claude", "Demos" };
		size_t projects = 0;

		for (auto entry = std::filesystem::recursive_directory_iterator(root, std::filesystem::directory_options::skip_permission_denied);
			entry != std::filesystem::recursive_directory_iterator(); ++entry)
		{
			if (entry->is_directory() && std::ranges::find(skipped, entry->path().filename().string()) != std::end(skipped))
			{
				entry.disable_recursion_pending();
				continue;
			};

			if (entry->path().extension() != ".vcxproj")
				continue;

			const std::string text = ReadBytes(entry->path());

			projects++;
			CHECK_MESSAGE(text.find("Property Files\\Clang.props\" />") != std::string::npos, entry->path().string());
			CHECK_MESSAGE(text.find("<PlatformToolset>") == std::string::npos, entry->path().string());
		};

		CHECK(projects > 0);
	};

	TEST_CASE("a scripts project is marked read-only, and a props file of its own is kept")
	{
		const Folder project("loom template read only");
		const std::filesystem::path scripts = project.path / "Game.vcxproj";
		const std::filesystem::path props = project.path / "Directory.Build.props";

		std::ofstream(scripts, std::ios::binary) << unprecompiled;

		REQUIRE(Loom::ProjectTemplate::ReadOnly(scripts.string()));

		const std::string written = ReadBytes(props);

		CHECK(Count(written, "<ReadOnlyProject>true</ReadOnlyProject>") == 1);
		CHECK(written.find("<Import Project=\"$(ParentBuildProps)\"") < written.find("<ReadOnlyProject>"));

		const std::string own = "<Project />";

		std::ofstream(props, std::ios::binary) << own;

		REQUIRE(Loom::ProjectTemplate::ReadOnly(scripts.string()));

		CHECK(ReadBytes(props) == own);
	};

	TEST_CASE("a scripts project with no wildcard, or none at all, gets no props file")
	{
		const Folder project("loom template no wildcard");
		const std::filesystem::path scripts = project.path / "Game.vcxproj";
		const std::filesystem::path gone = project.path / "Gone" / "Gone.vcxproj";

		std::ofstream(scripts, std::ios::binary) << "<Project><ClCompile Include=\"Thing.hpp\" /></Project>";

		REQUIRE(Loom::ProjectTemplate::ReadOnly(scripts.string()));
		REQUIRE(Loom::ProjectTemplate::ReadOnly(gone.string()));

		CHECK_FALSE(std::filesystem::exists(project.path / "Directory.Build.props"));
		CHECK_FALSE(std::filesystem::exists(gone.parent_path()));
	};

	TEST_CASE("a scripts project gets an editorconfig, and one of its own is kept")
	{
		const Folder project("loom template indent");
		const std::filesystem::path scripts = project.path / "Game.vcxproj";
		const std::filesystem::path config = project.path / ".editorconfig";

		std::ofstream(scripts, std::ios::binary) << unprecompiled;

		REQUIRE(Loom::ProjectTemplate::Indent(scripts.string()));

		const std::string written = ReadBytes(config);

		CHECK(Count(written, "root = true") == 1);
		CHECK(Count(written, "indent_style = tab") == 1);
		CHECK(Count(written, "cpp_new_line_before_open_brace_function = new_line") == 1);

		const std::string own = "root = true\n";

		std::ofstream(config, std::ios::binary) << own;

		REQUIRE(Loom::ProjectTemplate::Indent(scripts.string()));

		CHECK(ReadBytes(config) == own);
	};

	TEST_CASE("a scripts project that is not there gets no editorconfig")
	{
		const Folder project("loom template indent gone");
		const std::filesystem::path gone = project.path / "Gone" / "Gone.vcxproj";

		REQUIRE(Loom::ProjectTemplate::Indent(gone.string()));

		CHECK_FALSE(std::filesystem::exists(gone.parent_path()));
	};

	TEST_CASE("a scripts project changed past recognising is not precompiled")
	{
		const Folder project("loom template precompile unknown");
		const std::filesystem::path scripts = project.path / "Game.vcxproj";

		std::ofstream(scripts, std::ios::binary) << script_module;

		REQUIRE(Loom::ProjectTemplate::Precompile(scripts.string()));

		CHECK(ReadBytes(scripts) == script_module);
	};

	TEST_CASE("a project with no scripts project anywhere is given one")
	{
		const ProjectFolder project("loom template created", "name=Game\n");

		const std::filesystem::path scripts = project.root / "Scripts" / "GameScripts.vcxproj";

		CHECK(project.Ensure() == scripts.lexically_normal().string());

		CHECK(std::filesystem::is_regular_file(scripts));
		CHECK(ReadBytes(scripts).find("<ExceptionHandling>Async</ExceptionHandling>") != std::string::npos);
		CHECK(std::filesystem::is_regular_file(project.root / "Scripts" / "GameScripts.sln"));
		CHECK(std::filesystem::is_regular_file(project.root / "Scripts" / ".editorconfig"));
		CHECK(CountFiles(project.root, ".hpp") == 0);

		const std::string text = project.Text();

		CHECK(text.find("scripts=Scripts/GameScripts.vcxproj\n") != std::string::npos);
		CHECK(text.find("library=Build/GameScripts.dll\n") != std::string::npos);

		// What it wrote is what the next open finds, rather than a second one.
		CHECK(project.Ensure() == scripts.lexically_normal().string());
	};

	TEST_CASE("giving a project its scripts and precompiling them prints nothing")
	{
		const ProjectFolder project("loom template quiet", "name=Game\n");

		std::ostringstream captured;
		std::streambuf* const previous = std::cout.rdbuf(captured.rdbuf());

		const std::string scripts = project.Ensure();
		const bool precompiled = Loom::ProjectTemplate::Precompile(scripts);

		std::cout.rdbuf(previous);

		CHECK(!scripts.empty());
		CHECK(precompiled);
		CHECK(captured.str().empty());
	};

	#pragma endregion

	#pragma region Names and Engines

	TEST_CASE("a project file with no name names its scripts after itself")
	{
		const ProjectFolder project("loom template unnamed", "");

		CHECK(project.Ensure() == (project.root / "Scripts" / "GameScripts.vcxproj").lexically_normal().string());
	};

	TEST_CASE("another project where the new one would go is not written over")
	{
		const ProjectFolder project("loom template in the way", "name=Game\n");
		project.Add("Scripts/GameScripts.vcxproj", "<Project></Project>");

		std::string error;

		CHECK(project.Ensure(&error).empty());
		CHECK(error.find("GameScripts.vcxproj") != std::string::npos);
		CHECK(project.Text() == "name=Game\n");
	};

	TEST_CASE("an engine is a worktree only when its .git is a file")
	{
		const Folder main("loom template main checkout");
		const Folder worktree("loom template worktree");
		const Folder plain("loom template no git");

		std::filesystem::create_directory(main.path / ".git");
		std::ofstream(worktree.path / ".git") << "gitdir: C:/Loom/.git/worktrees/Loom-1\n";

		CHECK_FALSE(Loom::ProjectTemplate::IsWorktree(main.path.string()));
		CHECK(Loom::ProjectTemplate::IsWorktree(worktree.path.string()));
		CHECK_FALSE(Loom::ProjectTemplate::IsWorktree(plain.path.string()));
	};

	TEST_CASE("a script build's line is shown without its indent and the project it came from")
	{
		const std::string error = "C:\\Games\\Raycasts\\Scripts\\Laser.hpp(111,1): error C2059: syntax error: 'this'";

		CHECK(Loom::ProjectTemplate::BuildLine("  " + error + " [C:\\Games\\Raycasts\\Scripts\\RaycastsScripts.vcxproj]") == error);
		CHECK(Loom::ProjectTemplate::BuildLine("\t" + error) == error);
		CHECK(Loom::ProjectTemplate::BuildLine("   ").empty());
	};

	TEST_CASE("a build's errors are told from its warnings and other lines")
	{
		CHECK(Loom::ProjectTemplate::IsBuildError("C:\\Loom\\Loom WASM\\Loom.h(1,1): error C1083: Cannot open source file: 'Loom.h'"));
		CHECK(Loom::ProjectTemplate::IsBuildError("C:\\Games\\Raycasts\\Scripts\\Laser.hpp(111,1): fatal error C1004: unexpected end-of-file found"));
		CHECK(Loom::ProjectTemplate::IsBuildError("LINK : fatal error LNK1104: cannot open file 'Loom Editor.lib'"));
		CHECK(Loom::ProjectTemplate::IsBuildError("C:\\Program Files\\MSBuild\\Microsoft.Cpp.targets(10,5): error MSB3073: The command exited with code 1."));
		CHECK_FALSE(Loom::ProjectTemplate::IsBuildError("C:\\Games\\Raycasts\\Scripts\\Laser.hpp(12): warning C4100: 'x': unreferenced parameter"));
		CHECK(Loom::ProjectTemplate::IsBuildError("Laser.hpp(111,1): error: expected unqualified-id"));
		CHECK(Loom::ProjectTemplate::IsBuildError("Laser.hpp(1,10): fatal error: 'Gone.h' file not found"));
		CHECK_FALSE(Loom::ProjectTemplate::IsBuildError("Laser.hpp(12,14): warning: unused parameter 'x' [-Wunused-parameter]"));
		CHECK_FALSE(Loom::ProjectTemplate::IsBuildError("Laser.hpp"));
		CHECK_FALSE(Loom::ProjectTemplate::IsBuildError("Scripts: no errors in Errors.hpp"));
	};

	TEST_CASE("a build's error lines reach the console as errors, and its warnings do not")
	{
		const LoomTests::Captured out(std::cout);
		const LoomTests::Captured err(std::cerr);

		Loom::EditorLog::Get().Install();
		Loom::EditorLog::Get().Clear();

		Loom::ProjectTemplate::PrintBuildLine("  C:\\Loom\\Loom WASM\\Loom.h(1,1): error C1083: Cannot open source file [C:\\Games\\Cutscene\\Scripts\\CutsceneScripts.vcxproj]");
		Loom::ProjectTemplate::PrintBuildLine("  C:\\Games\\Cutscene\\Scripts\\Director.hpp(12): warning C4100: 'x': unreferenced parameter");
		Loom::ProjectTemplate::PrintBuildLine("   ");

		std::vector<Loom::EditorLog::Line> lines;
		Loom::EditorLog::Get().ForEach([&](size_t, const Loom::EditorLog::Line& line) { lines.push_back(line); });

		Loom::EditorLog::Get().Clear();
		Loom::EditorLog::Get().Uninstall();

		REQUIRE(lines.size() == 2);
		CHECK(lines[0].text == "  C:\\Loom\\Loom WASM\\Loom.h(1,1): error C1083: Cannot open source file");
		CHECK(lines[0].is_error);
		CHECK_FALSE(lines[1].is_error);
	};

#ifdef _WIN32
	TEST_CASE("a scripts build names its project and configuration, and keeps quiet about building in the temporary folder")
	{
		const std::string msbuild = "C:\\MSBuild.exe";
		const std::string project = "C:\\Games\\Raycasts\\Scripts\\RaycastsScripts.vcxproj";
		const std::string build = Loom::ProjectTemplate::BuildCommand(msbuild, project, "Release", false);
		const std::string rebuild = Loom::ProjectTemplate::BuildCommand(msbuild, project, "Release", true);

		CHECK(build.starts_with("\"" + msbuild + "\" \"" + project + "\""));
		CHECK(build.find("-p:Configuration=Release") != std::string::npos);
		CHECK(build.find("-p:IgnoreWarnIntDirInTempDetected=true") != std::string::npos);
		CHECK(build.find("-t:Rebuild") == std::string::npos);
		CHECK(rebuild.find("-t:Rebuild") != std::string::npos);
	};
#else
	TEST_CASE("a scripts build configures the engine's scripts project for the shared object beside the Windows library")
	{
		const std::string cmake = "/usr/bin/cmake";
		const std::string project = "/games/Raycasts/Scripts/RaycastsScripts.vcxproj";
		const std::string build = Loom::ProjectTemplate::BuildCommand(cmake, project, "Release", false);
		const std::string rebuild = Loom::ProjectTemplate::BuildCommand(cmake, project, "Release", true);

		CHECK(build.starts_with("\"" + cmake + "\" -S \""));
		CHECK(build.find("Linux Scripts\"") != std::string::npos);
		CHECK(build.find("\"-DLOOM_SCRIPTS=/games/Raycasts/Scripts\"") != std::string::npos);
		CHECK(build.find("\"-DLOOM_LIBRARY=/games/Raycasts/Build/RaycastsScripts.so\"") != std::string::npos);
		CHECK(build.find("-DCMAKE_BUILD_TYPE=Release") != std::string::npos);
		CHECK(build.find("--clean-first") == std::string::npos);
		CHECK(rebuild.ends_with("--clean-first"));
	};
#endif

	#pragma endregion

	#pragma region Engine Projects

	TEST_CASE("the engine's Release projects link with full LTCG and no object file")
	{
		const std::string release = "<ItemDefinitionGroup Condition=\"'$(Configuration)|$(Platform)'=='Release|x64'\">";
		const std::string not_debug = "<ItemDefinitionGroup Condition=\"'$(Configuration)'!='Debug'\">";
		const std::pair<std::string, std::string> projects[] = { { "Loom Editor", release }, { "Loom Player", not_debug }, { "Loom Tests", release } };

		for (const auto& entry : projects)
		{
			const std::string& project = entry.first;

			CAPTURE(project);

			const std::string vcxproj = ReadAll(std::filesystem::path(Loom::ProjectTemplate::EngineRoot()) / project / (project + ".vcxproj"));
			const size_t start = vcxproj.find(entry.second);

			REQUIRE(start != std::string::npos);

			const std::string group = vcxproj.substr(start, vcxproj.find("</ItemDefinitionGroup>", start) - start);

			CHECK(group.find("<LinkTimeCodeGeneration>UseLinkTimeCodeGeneration</LinkTimeCodeGeneration>") != std::string::npos);
			CHECK(group.find("<LinkTimeCodeGenerationObjectFile />") != std::string::npos);
			CHECK(group.find("UseFastLinkTimeCodeGeneration") == std::string::npos);
		}
	};

	TEST_CASE("a demo's scripts project finds the engine from wherever it is copied in the engine's tree")
	{
		const std::filesystem::path demos = std::filesystem::path(Loom::ProjectTemplate::EngineRoot()) / "Demo Sources";
		const std::string found_above = "<LoomRoot>$([MSBuild]::GetDirectoryNameOfFileAbove('$(MSBuildThisFileDirectory)', 'Loom.sln'))\\</LoomRoot>";
		size_t checked = 0;

		for (const auto& demo : std::filesystem::directory_iterator(demos))
		{
			const std::filesystem::path scripts = demo.path() / "Scripts" / (demo.path().filename().string() + "Scripts.vcxproj");

			if (!std::filesystem::is_regular_file(scripts))
				continue;

			CAPTURE(scripts.string());

			const std::string vcxproj = ReadAll(scripts);

			CHECK(vcxproj.find(found_above) != std::string::npos);
			CHECK(vcxproj.find("$(MSBuildThisFileDirectory)..\\..\\") == std::string::npos);
			CHECK(vcxproj.find("<ClCompile Include=\"$(LoomRoot)Loom WASM\\Loom.h\">") != std::string::npos);
			checked++;
		}

		CHECK(checked > 0);
	};

	#pragma endregion
};

#endif
