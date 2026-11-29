#include "ProjectTemplate.h"

// The editor runs on Windows and Linux, but the web test build compiles this too.
#ifndef __EMSCRIPTEN__

#include "ProjectAssets.h"

#include "BuiltInShaders.h"
#include "Engine.h"
#include "Executable.h"
#include "Guid.h"
#include "RenderingObjects.h"
#include "Scene.h"
#include "SceneSerializer.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string_view>
#include <vector>


namespace Loom
{
	namespace
	{
		#pragma region Templates

#ifndef _WIN32
		// The CMake project that builds a project's scripts off Windows, under the engine's root.
		const char* const linux_scripts_folder = "Loom Editor/Linux Scripts";
#endif

		const char* const loomproject = R"(name={NAME}
)";

		const char* const scripts_entries = R"(scripts=Scripts/{NAME}Scripts.vcxproj
library=Build/{NAME}Scripts.dll
)";

		// Every scripts project the template writes defines this.
		constexpr const char* script_module_define = "LOOM_SCRIPT_MODULE";

		// For the template and for scripts projects from before it precompiled.
		const char* const pch_settings = R"(      <PrecompiledHeader>Use</PrecompiledHeader>
      <PrecompiledHeaderFile>Loom.h</PrecompiledHeaderFile>
      <ForcedIncludeFiles>Loom.h;%(ForcedIncludeFiles)</ForcedIncludeFiles>
)";

		// Named apart from the object a script called Loom.hpp would get.
		const char* const pch_item = R"(    <ClCompile Include="{HEADERS}\Loom.h">
      <CompileAs>CompileAsCpp</CompileAs>
      <PrecompiledHeader>Create</PrecompiledHeader>
      <ObjectFileName>$(IntDir)Loom.h.obj</ObjectFileName>
    </ClCompile>
)";

		const char* const vcxproj = R"(<?xml version="1.0" encoding="utf-8"?>
<Project DefaultTargets="Build" xmlns="http://schemas.microsoft.com/developer/msbuild/2003">
  <ItemGroup Label="ProjectConfigurations">
    <ProjectConfiguration Include="Debug|x64">
      <Configuration>Debug</Configuration>
      <Platform>x64</Platform>
    </ProjectConfiguration>
    <ProjectConfiguration Include="Release|x64">
      <Configuration>Release</Configuration>
      <Platform>x64</Platform>
    </ProjectConfiguration>
    <ProjectConfiguration Include="Final|x64">
      <Configuration>Final</Configuration>
      <Platform>x64</Platform>
    </ProjectConfiguration>
  </ItemGroup>
  <PropertyGroup Label="Globals">
    <VCProjectVersion>18.0</VCProjectVersion>
    <Keyword>Win32Proj</Keyword>
    <ProjectGuid>{PROJECT_GUID}</ProjectGuid>
    <RootNamespace>{NAMESPACE}</RootNamespace>
    <WindowsTargetPlatformVersion>10.0</WindowsTargetPlatformVersion>
    <ProjectName>{NAME}Scripts</ProjectName>
  </PropertyGroup>
  <Import Project="$(VCTargetsPath)\Microsoft.Cpp.Default.props" />
  <Import Project="{ENGINE}\Property Files\Clang.props" />
  <PropertyGroup Condition="'$(Configuration)'=='Debug'" Label="Configuration">
    <ConfigurationType>DynamicLibrary</ConfigurationType>
    <UseDebugLibraries>true</UseDebugLibraries>
    <CharacterSet>Unicode</CharacterSet>
  </PropertyGroup>
  <PropertyGroup Condition="'$(Configuration)'=='Release'" Label="Configuration">
    <ConfigurationType>DynamicLibrary</ConfigurationType>
    <UseDebugLibraries>false</UseDebugLibraries>
    <CharacterSet>Unicode</CharacterSet>
  </PropertyGroup>
  <PropertyGroup Condition="'$(Configuration)'=='Final'" Label="Configuration">
    <ConfigurationType>DynamicLibrary</ConfigurationType>
    <UseDebugLibraries>false</UseDebugLibraries>
    <CharacterSet>Unicode</CharacterSet>
  </PropertyGroup>
  <Import Project="$(VCTargetsPath)\Microsoft.Cpp.props" />
  <PropertyGroup>
    <OutDir>{PROJECT}\Build\</OutDir>
    <IntDir>{PROJECT}\Build\Intermediate\$(Configuration)\</IntDir>
    <TargetName>{NAME}Scripts</TargetName>
  </PropertyGroup>
  <!-- Here rather than in a .vcxproj.user, which is per-user and is not
       written out with the project: these are what F5 does on a fresh
       checkout, and the Debugging property page shadows them. -->
  <PropertyGroup>
    <DebuggerFlavor>WindowsLocalDebugger</DebuggerFlavor>
    <LocalDebuggerCommand>{ENGINE}\x64\$(Configuration)\Loom Editor.exe</LocalDebuggerCommand>
    <LocalDebuggerCommandArguments>"{PROJECT}" --play</LocalDebuggerCommandArguments>
  </PropertyGroup>
  <ItemDefinitionGroup>
    <ClCompile>
      <WarningLevel>Level3</WarningLevel>
      <LanguageStandard>stdcpplatest</LanguageStandard>
      <ConformanceMode>true</ConformanceMode>
      <MultiProcessorCompilation>true</MultiProcessorCompilation>
      <ExceptionHandling>Async</ExceptionHandling>
      <DisableSpecificWarnings>4251;4275</DisableSpecificWarnings>
{PCH_SETTINGS}      <PreprocessorDefinitions>LOOM_SCRIPT_MODULE;_WIN32_WINNT=0x0601;WIN32;_WINDOWS;_USRDLL;%(PreprocessorDefinitions)</PreprocessorDefinitions>
      <AdditionalIncludeDirectories>{ENGINE}\Loom WASM;{ENGINE}\Loom ImGui;{ENGINE}\Loom UI;{ENGINE}\External Libraries\glm;{ENGINE}\External Libraries\glew\include;{ENGINE}\External Libraries\glfw\include;%(AdditionalIncludeDirectories)</AdditionalIncludeDirectories>
    </ClCompile>
    <Link>
      <SubSystem>Windows</SubSystem>
      <GenerateDebugInformation>true</GenerateDebugInformation>
      <AdditionalLibraryDirectories>{ENGINE}\x64\$(Configuration);{ENGINE}\External Libraries\glew\lib\Release\x64;{ENGINE}\External Libraries\glfw\lib-vc2022;%(AdditionalLibraryDirectories)</AdditionalLibraryDirectories>
      <AdditionalDependencies>Loom Editor.lib;%(AdditionalDependencies)</AdditionalDependencies>
    </Link>
  </ItemDefinitionGroup>
  <ItemDefinitionGroup Condition="'$(Configuration)'=='Debug'">
    <ClCompile>
      <PreprocessorDefinitions>_DEBUG;%(PreprocessorDefinitions)</PreprocessorDefinitions>
    </ClCompile>
  </ItemDefinitionGroup>
  <ItemDefinitionGroup Condition="'$(Configuration)'=='Release'">
    <ClCompile>
      <PreprocessorDefinitions>NDEBUG;%(PreprocessorDefinitions)</PreprocessorDefinitions>
      <FunctionLevelLinking>true</FunctionLevelLinking>
      <IntrinsicFunctions>true</IntrinsicFunctions>
    </ClCompile>
  </ItemDefinitionGroup>
  <ItemDefinitionGroup Condition="'$(Configuration)'=='Final'">
    <ClCompile>
      <PreprocessorDefinitions>NDEBUG;%(PreprocessorDefinitions)</PreprocessorDefinitions>
    </ClCompile>
  </ItemDefinitionGroup>
  <!-- Each component is a header, compiled on its own so that a new one is
       built (and registers itself) without being listed here. The engine's
       header is precompiled once and forced into each of them. -->
  <ItemGroup>
{PCH_ITEM}    <ClCompile Include="**\*.hpp">
      <CompileAs>CompileAsCpp</CompileAs>
    </ClCompile>
  </ItemGroup>
  <Import Project="{ENGINE}\Property Files\Final.props" Condition="'$(Configuration)'=='Final'" />
  <Import Project="$(VCTargetsPath)\Microsoft.Cpp.targets" />
</Project>
)";

		const char* const filters = R"(<?xml version="1.0" encoding="utf-8"?>
<Project ToolsVersion="4.0" xmlns="http://schemas.microsoft.com/developer/msbuild/2003">
  <ItemGroup>
    <ClCompile Include="**\*.hpp" />
  </ItemGroup>
</Project>
)";

		const char* const read_only = R"props(<Project>
  <PropertyGroup>
    <ParentBuildProps>$([MSBuild]::GetPathOfFileAbove('Directory.Build.props', '$(MSBuildThisFileDirectory)../'))</ParentBuildProps>
  </PropertyGroup>
  <Import Project="$(ParentBuildProps)" Condition="'$(ParentBuildProps)' != ''" />
  <PropertyGroup>
    <ReadOnlyProject>true</ReadOnlyProject>
  </PropertyGroup>
</Project>
)props";

		const char* const editor_config = R"(root = true

[*.{hpp,h,cpp}]
indent_style = tab
indent_size = 4
tab_width = 4
cpp_indent_braces = false
cpp_indent_multi_line_relative_to = innermost_parenthesis
cpp_indent_within_parentheses = indent
cpp_indent_preserve_within_parentheses = true
cpp_indent_case_contents = true
cpp_indent_case_labels = false
cpp_indent_case_contents_when_block = false
cpp_indent_lambda_braces_when_parameter = false
cpp_indent_goto_labels = one_left
cpp_indent_preprocessor = leftmost_column
cpp_indent_access_specifiers = false
cpp_indent_namespace_contents = true
cpp_indent_preserve_comments = false
cpp_new_line_before_open_brace_namespace = new_line
cpp_new_line_before_open_brace_type = new_line
cpp_new_line_before_open_brace_function = new_line
cpp_new_line_before_open_brace_block = new_line
cpp_new_line_before_open_brace_lambda = new_line
cpp_new_line_scope_braces_on_separate_lines = true
cpp_new_line_close_brace_same_line_empty_type = false
cpp_new_line_close_brace_same_line_empty_function = false
cpp_new_line_before_catch = true
cpp_new_line_before_else = true
cpp_new_line_before_while_in_do_while = true
cpp_wrap_preserve_blocks = one_liners
)";

		const char* const solution = R"(
Microsoft Visual Studio Solution File, Format Version 12.00
# Visual Studio Version 18
Project("{8BC9CEB8-8B4A-11D0-8D11-00A0C91BC942}") = "{NAME}Scripts", "{NAME}Scripts.vcxproj", "{PROJECT_GUID}"
EndProject
Global
	GlobalSection(SolutionConfigurationPlatforms) = preSolution
		Debug|x64 = Debug|x64
		Release|x64 = Release|x64
		Final|x64 = Final|x64
	EndGlobalSection
	GlobalSection(ProjectConfigurationPlatforms) = postSolution
		{PROJECT_GUID}.Debug|x64.ActiveCfg = Debug|x64
		{PROJECT_GUID}.Debug|x64.Build.0 = Debug|x64
		{PROJECT_GUID}.Release|x64.ActiveCfg = Release|x64
		{PROJECT_GUID}.Release|x64.Build.0 = Release|x64
		{PROJECT_GUID}.Final|x64.ActiveCfg = Final|x64
		{PROJECT_GUID}.Final|x64.Build.0 = Final|x64
	EndGlobalSection
	GlobalSection(SolutionProperties) = preSolution
		HideSolutionNode = FALSE
	EndGlobalSection
EndGlobal
)";

		const char* const readme = R"({NAME}
{UNDERLINE}

A Loom project. The editor opens the folder; the scenes are in Scenes/ and the
scripts are an ordinary C++ project in Scripts/.

    Scenes/Main{SCENE_EXTENSION}     opened when the project loads
    Scripts/{NAME}Scripts.sln    open this in Visual Studio to write scripts
    Build/                       where the compiled script library lands

Scripts are Loom components written in headers: add a .hpp to Scripts/ with

    struct Name : Loom::Component<Name> { ... };

in it and it is compiled and offered under Add Component's Custom section,
with nothing to register. One header can hold several, and the editor's
Scripts tab lists each on its own, in folders of your choosing that move no
files and are kept in {NAME}.loomscripts. Naming a category

    struct Name : Loom::Component<Name, "Gameplay/AI"> { ... };

files it there instead, '/' nesting one in another, and
right-clicking any component in the menu files it somewhere else for this
project.

With the engine's Loom Visual Studio extension installed (Loom Visual
Studio/install.ps1), right-click in Solution Explorer and pick Add > Loom
Script... to write one there.

Each header is compiled on its own and they may include one another, so
anything defined outside a struct has to be inline. Pressing Play in the
editor compiles them, or build the solution in Visual Studio. They are the
same build. The library links the editor's import library, so there is one
engine in the process rather than one per module.

Start Debugging (F5) builds the scripts and then starts the editor on this
project with the scene running, so breakpoints in them are hit.

Members declared as Loom::Serial<type> name = default; appear in the inspector
under their own name (m_speed shows as "Speed") and are written into the scene
file, in the order they were declared - which is also how the file names them,
so inserting one in the middle shifts the values already saved.
Loom::Serial<float, "Movement/Top Speed"> m_speed; reads "Top Speed" instead,
under a folding "Movement" heading with the other fields of that category, '/'
between nested ones, and a name starting ".../" takes the category of the field
or button declared before it. The name is not written to the scene, so naming a field
leaves the values already saved where they were. A Loom::Button<"Name"> m_name{
[this] { ... } }; member, named the same way, is a button among them that runs
its function when pressed.
)";

		std::string Fill(
			const char* text,
			const std::string& name,
			const std::string& project,
			const std::string& project_guid)
		{
			std::string filled = ProjectAssets::Replace(text, "{PCH_SETTINGS}", pch_settings);
			filled = ProjectAssets::Replace(filled, "{PCH_ITEM}", ProjectAssets::Replace(pch_item, "{HEADERS}", "{ENGINE}\\Loom WASM"));
			filled = ProjectAssets::Replace(filled, "{NAMESPACE}", ProjectAssets::Identifier(name + "Scripts"));
			filled = ProjectAssets::Replace(filled, "{NAME}", name);
			filled = ProjectAssets::Replace(filled, "{ENGINE}", ProjectTemplate::EngineRoot());
			filled = ProjectAssets::Replace(filled, "{PROJECT}", project);
			filled = ProjectAssets::Replace(filled, "{PROJECT_GUID}", project_guid);
			filled = ProjectAssets::Replace(filled, "{SCENE_EXTENSION}", SceneSerializer::extension);
			filled = ProjectAssets::Replace(filled, "{UNDERLINE}", std::string(name.size(), '='));

			return filled;
		};

		// A new project's Main scene, drawn with the built-in Lit.
		std::string StarterScene()
		{
			Scene* scene = new Scene("Main");
			Scene::Unlist(scene);

			RenderingObjects::AddStarter(scene->GetRoot(), BuiltInShaders::Lit);

			// Children join their parents through the queue.
			Engine::DoTasks();

			const std::string text = SceneSerializer::Serialize(*scene);

			Engine::QueueTask([scene]() { delete scene; });

			return text;
		};

		#pragma endregion

		#pragma region Writing

		bool Write(const std::filesystem::path& path, const std::string& text, std::string* error)
		{
			std::error_code code;
			std::filesystem::create_directories(path.parent_path(), code);

			std::ofstream out(path, std::ios::binary);

			if (!out)
			{
				if (error)
					*error = "Could not write " + path.string();

				return false;
			};

			out << text;

			return true;
		};

		// A guid in the shape MSBuild wants: braced and upper case.
		std::string ProjectGuid()
		{
			std::string text = Guid::New().ToString();

			for (char& c : text)
				c = (char)toupper((unsigned char)c);

			return '{' + text + '}';
		};

		constexpr std::string_view props_file = "Directory.Build.props";
		constexpr std::string_view clang_props = "Property Files\\Clang.props";
		constexpr std::string_view scripts_item = "<ClCompile Include=\"**\\*.hpp\">";
		constexpr std::string_view editor_config_file = ".editorconfig";

		bool WriteScripts(const std::filesystem::path& root, const std::string& name, std::string* error)
		{
			const std::string project = root.lexically_normal().string();
			const std::string project_guid = ProjectGuid();
			const std::filesystem::path folder = root / ProjectTemplate::scripts_folder;

			const auto fill =
				[&name, &project, &project_guid](const char* text)
				{
					return Fill(text, name, project, project_guid);
				};

			return
				Write(folder / (name + "Scripts.vcxproj"), fill(vcxproj), error) &&
				Write(folder / (name + "Scripts.vcxproj.filters"), fill(filters), error) &&
				ProjectTemplate::ReadOnly((folder / (name + "Scripts.vcxproj")).string(), error) &&
				ProjectTemplate::Indent((folder / (name + "Scripts.vcxproj")).string(), error) &&
				Write(folder / (name + "Scripts.sln"), fill(solution), error);
		};

		// Relative when it can be, so a project file survives a move.
		std::string PathIn(const std::filesystem::path& root, const std::filesystem::path& path)
		{
			const std::filesystem::path relative = path.lexically_normal().lexically_relative(root);

			return relative.empty()
				? path.lexically_normal().generic_string()
				: relative.generic_string();
		};

		// Its OutDir against the project's folder, unless that is made of macros.
		std::filesystem::path LibraryOf(const std::filesystem::path& root, const std::filesystem::path& scripts)
		{
			const std::string text = ProjectAssets::ReadText(scripts.string());
			const std::string target = ProjectAssets::Element(text, "TargetName");
			std::string out = ProjectAssets::Element(text, "OutDir");
			std::ranges::replace(out, '\\', '/');

			const std::filesystem::path folder = out.empty() || out.find("$(") != std::string::npos
				? root / ProjectTemplate::build_folder
				: scripts.parent_path() / out;

			return folder / ((target.empty() ? scripts.stem().string() : target) + ".dll");
		};

		// Sorted first, so the same one is found every time.
		std::filesystem::path FindScriptsProject(const std::filesystem::path& folder)
		{
			std::vector<std::filesystem::path> found{ };
			std::error_code code;

			for (auto entry = std::filesystem::recursive_directory_iterator(
					folder, std::filesystem::directory_options::skip_permission_denied, code);
				entry != std::filesystem::recursive_directory_iterator();
				entry.increment(code))
				if (entry->path().extension() == ".vcxproj" &&
					ProjectAssets::ReadText(entry->path().string()).find(script_module_define) != std::string::npos)
					found.push_back(entry->path());

			std::sort(found.begin(), found.end());

			return found.empty()
				? std::filesystem::path()
				: found.front();
		};

		// The start of the line pos is on.
		size_t LineStart(const std::string& text, size_t pos)
		{
			const size_t newline = text.rfind('\n', pos);

			return newline == std::string::npos
				? 0
				: newline + 1;
		};

		#pragma endregion
	};

	#pragma region Project

	std::string ProjectTemplate::Create(
		const std::string& folder,
		const std::string& name,
		std::string* error)
	{
		if (!IsValidName(name))
		{
			if (error)
				*error = "'" + name + "' is not a usable project name (letters, digits, _ and - only)";

			return "";
		};

		const std::filesystem::path root = std::filesystem::path(folder) / name;

		std::error_code code;

		if (std::filesystem::exists(root / (name + extension), code))
		{
			if (error)
				*error = "There is already a project in " + root.string();

			return "";
		};

		std::filesystem::create_directories(root / scenes_folder, code);
		std::filesystem::create_directories(root / scripts_folder, code);
		std::filesystem::create_directories(root / "Assets", code);
		std::filesystem::create_directories(root / build_folder, code);

		if (code)
		{
			if (error)
				*error = "Could not create " + root.string() + ": " + code.message();

			return "";
		};

		const std::string project = root.lexically_normal().string();

		const auto fill =
			[&name, &project](const char* text)
			{
				return Fill(text, name, project, "");
			};

		const bool written =
			Write(root / (name + extension), fill(loomproject) + fill(scripts_entries), error) &&
			Write(root / scenes_folder / (std::string("Main") + SceneSerializer::extension), StarterScene(), error) &&
			Write(root / "README.txt", fill(readme), error) &&
			WriteScripts(root, name, error);

		if (!written)
			return "";

		return (root / (name + extension)).string();
	};

	std::string ProjectTemplate::ValueOf(const std::string& line, const char* key)
	{
		const std::string prefix = std::string(key) + '=';

		return line.rfind(prefix, 0) == 0
			? line.substr(prefix.size())
			: "";
	};

	#pragma endregion

	#pragma region Scripts

	std::string ProjectTemplate::EnsureScripts(const std::string& project_file, std::string* error)
	{
		std::error_code code;

		const std::filesystem::path file = std::filesystem::absolute(project_file, code).lexically_normal();
		const std::filesystem::path root = file.parent_path();

		std::ifstream in(file);

		if (!in)
		{
			if (error)
				*error = "Could not read " + file.string();

			return "";
		};

		// Everything but the scripts entries, which are written again below.
		std::string kept, line, name, named;

		while (std::getline(in, line))
		{
			while (!line.empty() && line.back() == '\r')
				line.pop_back();

			if (const std::string value = ValueOf(line, scripts_key); !value.empty())
				named = value;
			else if (ValueOf(line, library_key).empty())
				kept += line + '\n';

			if (const std::string value = ValueOf(line, name_key); !value.empty())
				name = value;
		};

		in.close();

		if (!named.empty())
		{
			const std::filesystem::path scripts = (root / named).lexically_normal();

			if (std::filesystem::is_regular_file(scripts, code))
				return scripts.string();
		};

		std::filesystem::path scripts = FindScriptsProject(root);

		if (!scripts.empty())
		{
			kept += std::string(scripts_key) + '=' + PathIn(root, scripts) + '\n';
			kept += std::string(library_key) + '=' + PathIn(root, LibraryOf(root, scripts)) + '\n';
		}
		else
		{
			name = UsableName(name.empty() ? file.stem().string() : name);

			scripts = ScriptsProject(root.string(), name);

			if (std::filesystem::exists(scripts, code))
			{
				if (error)
					*error = scripts.string() + " is in the way, and is not a Loom scripts project";

				return "";
			};

			if (!WriteScripts(root, name, error))
				return "";

			kept += Fill(scripts_entries, name, root.string(), "");
		};

		if (!Write(file, kept, error))
			return "";

		return scripts.lexically_normal().string();
	};

	bool ProjectTemplate::Precompile(const std::string& scripts, std::string* error)
	{
		constexpr std::string_view includes_tag = "<AdditionalIncludeDirectories>";
		constexpr std::string_view headers_folder = "Loom WASM";
		constexpr std::string_view defines_tag = "<PreprocessorDefinitions>LOOM_SCRIPT_MODULE";

		std::string text = ProjectAssets::ReadText(scripts);

		if (text.find("<PrecompiledHeader>") != std::string::npos)
			return true;

		const size_t includes = text.find(includes_tag);
		const size_t defines = text.find(defines_tag);
		const size_t item = text.find(scripts_item);

		if (includes == std::string::npos || defines == std::string::npos || item == std::string::npos || item < defines)
			return true;

		const size_t folder_start = includes + includes_tag.size();
		const size_t folder_end = text.find(headers_folder, folder_start);

		if (folder_end == std::string::npos || folder_end > text.find('<', folder_start))
			return true;

		const std::string headers = text.substr(folder_start, folder_end + headers_folder.size() - folder_start);
		const std::string newline = text.find("\r\n") == std::string::npos ? "\n" : "\r\n";

		const auto lines =
			[&newline](const std::string& fragment)
			{
				return ProjectAssets::Replace(fragment, "\n", newline);
			};

		// The later one first, so the earlier position still holds.
		text.insert(LineStart(text, item), lines(ProjectAssets::Replace(pch_item, "{HEADERS}", headers)));
		text.insert(LineStart(text, defines), lines(pch_settings));

		return Write(scripts, text, error);
	};

	bool ProjectTemplate::CatchCrashes(const std::string& scripts, std::string* error)
	{
		constexpr std::string_view defines_tag = "<PreprocessorDefinitions>LOOM_SCRIPT_MODULE";
		constexpr std::string_view async_line = "      <ExceptionHandling>Async</ExceptionHandling>\n";

		std::string text = ProjectAssets::ReadText(scripts);
		const size_t defines = text.find(defines_tag);

		if (text.find("<ExceptionHandling>") != std::string::npos || defines == std::string::npos)
			return true;

		const std::string newline = text.find("\r\n") == std::string::npos ? "\n" : "\r\n";

		text.insert(LineStart(text, defines), ProjectAssets::Replace(std::string(async_line), "\n", newline));

		return Write(scripts, text, error);
	};

	bool ProjectTemplate::UseClang(const std::string& scripts, std::string* error)
	{
		constexpr std::string_view toolset_open = "<PlatformToolset>";
		constexpr std::string_view toolset_close = "</PlatformToolset>";
		constexpr std::string_view msvc_prefix = "v";
		constexpr std::string_view defaults = "Microsoft.Cpp.Default.props\" />";

		std::string text = ProjectAssets::ReadText(scripts);

		if (text.find(clang_props) != std::string::npos || text.find(script_module_define) == std::string::npos)
			return true;

		const size_t default_import = text.find(defaults);

		if (default_import == std::string::npos)
			return true;

		std::vector<size_t> toolsets{ };

		for (size_t at = text.find(toolset_open); at != std::string::npos; at = text.find(toolset_open, at + toolset_open.size()))
		{
			const size_t value = at + toolset_open.size();
			const size_t end = text.find(toolset_close, value);

			if (end == std::string::npos
				|| text.compare(value, msvc_prefix.size(), msvc_prefix) != 0
				|| !std::isdigit((unsigned char)text[value + msvc_prefix.size()]))
				return true;

			toolsets.push_back(at);
		};

		const std::string newline = text.find("\r\n") == std::string::npos ? "\n" : "\r\n";

		// The later ones first, so the earlier positions still hold.
		for (auto toolset = toolsets.rbegin(); toolset != toolsets.rend(); ++toolset)
		{
			const size_t start = LineStart(text, *toolset);
			const size_t next = text.find('\n', *toolset);

			text.erase(start, next == std::string::npos ? std::string::npos : next + 1 - start);
		};

		const size_t after = text.find('\n', default_import);
		const std::string import = "  <Import Project=\"" + EngineRoot() + "\\" + std::string(clang_props) + "\" />" + newline;

		text.insert(after == std::string::npos ? text.size() : after + 1, import);

		return Write(scripts, text, error);
	};

	bool ProjectTemplate::ReadOnly(const std::string& scripts, std::string* error)
	{
		const std::filesystem::path props = std::filesystem::path(scripts).parent_path() / props_file;

		std::error_code code;

		if (std::filesystem::exists(props, code) || ProjectAssets::ReadText(scripts).find(scripts_item) == std::string::npos)
			return true;

		return Write(props, read_only, error);
	};

	bool ProjectTemplate::Indent(const std::string& scripts, std::string* error)
	{
		const std::filesystem::path config = std::filesystem::path(scripts).parent_path() / editor_config_file;

		std::error_code code;

		if (std::filesystem::exists(config, code) || !std::filesystem::is_regular_file(scripts, code))
			return true;

		return Write(config, editor_config, error);
	};

	std::string ProjectTemplate::AddScripts(
		const std::string& folder,
		const std::string& name,
		std::string* error)
	{
		const std::filesystem::path root = std::filesystem::absolute(folder).lexically_normal();

		std::error_code code;
		std::filesystem::path project_file;

		for (const auto& entry : std::filesystem::directory_iterator(root, code))
			if (entry.is_regular_file(code) && entry.path().extension() == extension)
			{
				project_file = entry.path();
				break;
			};

		if (project_file.empty())
		{
			const std::string usable = UsableName(name);

			project_file = root / (usable + extension);

			if (!Write(project_file, Fill(loomproject, usable, root.string(), ""), error))
				return "";
		};

		return EnsureScripts(project_file.string(), error);
	};

	std::string ProjectTemplate::ScriptsProject(const std::string& folder, const std::string& name)
	{
		return (std::filesystem::path(folder) / scripts_folder / (UsableName(name) + "Scripts.vcxproj")).lexically_normal().string();
	};

	std::string ProjectTemplate::BuildLine(const std::string& line)
	{
		const size_t start = line.find_first_not_of(" \t");

		if (start == std::string::npos)
			return "";

		std::string shown = line.substr(start);

		if (const size_t project = shown.rfind(" ["); project != std::string::npos && shown.ends_with(".vcxproj]"))
			shown.erase(project);

		return shown;
	};

	bool ProjectTemplate::IsBuildError(const std::string& line)
	{
		constexpr std::string_view compiler_errors[] = { ": error ", ": error:", ": fatal error ", ": fatal error:" };
		constexpr std::string_view msbuild_error = "error MSB";

		for (const std::string_view marker : compiler_errors)
			if (line.find(marker) != std::string::npos)
				return true;

		for (size_t at = line.find(msbuild_error); at != std::string::npos; at = line.find(msbuild_error, at + 1))
		{
			size_t code = at + msbuild_error.size();

			while (code < line.size() && std::isdigit((unsigned char)line[code]))
				code++;

			if (code > at + msbuild_error.size() && code < line.size() && line[code] == ':')
				return true;
		};

		return false;
	};

	void ProjectTemplate::PrintBuildLine(const std::string& line)
	{
		const std::string shown = BuildLine(line);

		if (shown.empty())
			return;

		(IsBuildError(shown) ? std::cerr : std::cout) << "  " << shown << std::endl;
	};

	std::string ProjectTemplate::BuildCommand(const std::string& msbuild, const std::string& project, const std::string& configuration, bool rebuild)
	{
#ifdef _WIN32
		return
			'"' + msbuild + "\" \"" + project + "\"" +
			(rebuild ? " -t:Rebuild" : "") +
			" -p:Configuration=" + configuration +
			" -p:Platform=x64 -p:IgnoreWarnIntDirInTempDetected=true -nologo -v:m -m \"-clp:ErrorsOnly;WarningsOnly\"";
#else
		// The engine's CMake project builds the headers beside the vcxproj into the library it names.
		const std::filesystem::path scripts(project);
		const std::filesystem::path library = LibraryOf(scripts.parent_path().parent_path(), scripts).replace_extension(".so");
		const std::string intermediate = '"' + (library.parent_path() / "Intermediate" / "Linux").string() + '"';
		const std::string cmake = '"' + msbuild + '"';

		return
			cmake + " -S \"" + (std::filesystem::path(EngineRoot()) / linux_scripts_folder).string() + "\" -B " + intermediate +
			" -DCMAKE_BUILD_TYPE=" + configuration +
			" \"-DLOOM_ROOT=" + EngineRoot() + "\"" +
			" \"-DLOOM_SCRIPTS=" + scripts.parent_path().string() + "\"" +
			" \"-DLOOM_LIBRARY=" + library.string() + "\" >/dev/null && " +
			cmake + " --build " + intermediate + " --parallel" + (rebuild ? " --clean-first" : "");
#endif
	};

	#pragma endregion

	#pragma region Engine

	std::string ProjectTemplate::EngineRoot()
	{
		// <engine>/x64/<configuration>/Loom Editor.exe
		std::filesystem::path root = ExecutablePath().parent_path().parent_path().parent_path();

		std::error_code code;

		if (std::filesystem::exists(root / "Loom WASM" / "Loom.h", code))
			return root.lexically_normal().string();

		return std::filesystem::current_path(code).string();
	};

	bool ProjectTemplate::IsWorktree(const std::string& root)
	{
		std::error_code code;
		return std::filesystem::is_regular_file(std::filesystem::path(root) / ".git", code);
	};

	#pragma endregion

	#pragma region Names

	bool ProjectTemplate::IsValidName(const std::string& name)
	{
		if (name.empty() || name.size() > maxNameLength)
			return false;

		for (const char c : name)
			if (!isalnum((unsigned char)c) && c != '_' && c != '-')
				return false;

		return !isdigit((unsigned char)name.front());
	};

	std::string ProjectTemplate::UsableName(const std::string& name)
	{
		constexpr const char* fallback = "Project";

		std::string usable;

		for (const char c : name)
			if (isalnum((unsigned char)c) || c == '_' || c == '-')
				usable += c;

		usable = usable.substr(0, maxNameLength);

		return IsValidName(usable)
			? usable
			: fallback + usable.substr(0, maxNameLength - strlen(fallback));
	};

	#pragma endregion
};

#endif
