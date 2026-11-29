#include "Plugins.h"

#include "ProjectTemplate.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <string_view>
#include <system_error>


namespace Loom
{
	namespace
	{
#ifdef _WIN32
		constexpr const char* library_extension = ".dll";
		constexpr bool case_sensitive = false;
#else
		constexpr const char* library_extension = ".so";
		constexpr bool case_sensitive = true;
#endif

		constexpr const char* source_key = "Source";
		constexpr const char* library_key = "Library";
		constexpr const char* name_key = "name";
		constexpr const char* description_key = "description";
		constexpr const char* repository_key = "repository";
		constexpr const char* install_script = "install.ps1";
		constexpr const char* editor_folder = "Loom Editor";
		constexpr const char* powershell = "powershell -NoProfile -ExecutionPolicy Bypass ";
		constexpr const char* git_quiet_prompts = "git -c credential.helper= -c credential.interactive=never ";
		constexpr const char* git_in = "git -C ";
		constexpr const char* git_upstream = "@{upstream}";
		constexpr const char* reason_not_built = "Not built";
		constexpr const char* reason_behind = " behind its remote";
		constexpr const char* reason_source_changed = "Source changed since it was built";
		constexpr const char* reason_editor_newer = "Built before this editor";
		constexpr char line_end = '\n';
		constexpr char carriage_return = '\r';

		std::string Lower(std::string text)
		{
			std::transform(text.begin(), text.end(), text.begin(), [](unsigned char letter) { return (char)std::tolower(letter); });

			return text;
		};

		// What two paths to one file share, whatever their separators or, on Windows, their case.
		std::string Key(const std::filesystem::path& path)
		{
			std::string key = path.lexically_normal().generic_string();

			while (key.size() > 1 && key.back() == '/')
				key.pop_back();

			return case_sensitive ? key : Lower(key);
		};

		bool IsUnder(const std::filesystem::path& path, const std::filesystem::path& folder)
		{
			if (path.empty() || folder.empty())
				return false;

			return Key(path).starts_with(Key(folder) + '/');
		};

		bool EndsWith(const std::string& text, const std::string& ending)
		{
			return text.size() >= ending.size() && Lower(text.substr(text.size() - ending.size())) == Lower(ending);
		};

		std::string StringOf(const nlohmann::json& object, const char* key)
		{
			if (!object.is_object())
				return "";

			const auto found = object.find(key);

			return found != object.end() && found->is_string() ? found->get<std::string>() : "";
		};

		nlohmann::json ReadJson(const std::filesystem::path& file)
		{
			std::ifstream in(file);

			return in ? nlohmann::json::parse(in, nullptr, false) : nlohmann::json(nlohmann::json::value_t::discarded);
		};

		struct Manifest
		{
			std::filesystem::path file;
			std::filesystem::path source;
			std::filesystem::path library;
		};

		// A path from a .loomproject is relative to the project folder.
		std::string Resolve(const std::filesystem::path& folder, const std::string& value)
		{
			const std::filesystem::path path(value);

			return (path.is_absolute() ? path : folder / path).lexically_normal().string();
		};

		// The extension= value of a project line, or none for any other line.
		std::optional<std::string> ExtensionValue(std::string_view line)
		{
			const std::string prefix = std::string(ProjectTemplate::extension_key) + '=';

			while (!line.empty() && (line.back() == carriage_return || line.back() == line_end))
				line.remove_suffix(1);

			if (!line.starts_with(prefix) || line.size() == prefix.size())
				return std::nullopt;

			return std::string(line.substr(prefix.size()));
		};

		bool Names(std::string_view line, const std::filesystem::path& library, const std::filesystem::path& project_folder)
		{
			const std::optional<std::string> value = ExtensionValue(line);

			return value && Key(Resolve(project_folder, *value)) == Key(library);
		};

		// The text's lines, each with the line ending it ended in.
		std::vector<std::string_view> Lines(const std::string& text)
		{
			std::vector<std::string_view> lines;
			size_t start = 0;

			while (start < text.size())
			{
				const size_t end = text.find(line_end, start);
				const size_t next = end == std::string::npos ? text.size() : end + 1;

				lines.emplace_back(text.data() + start, next - start);
				start = next;
			};

			return lines;
		};

		std::string Quoted(const std::filesystem::path& path)
		{
			std::string text = path.string();

			// A backslash before the closing quote would escape it.
			while (!text.empty() && (text.back() == '\\' || text.back() == '/'))
				text.pop_back();

			return '"' + text + '"';
		};

		std::string SingleQuoted(const std::filesystem::path& path)
		{
			std::string quoted = "'";

			for (const char letter : path.string())
			{
				if (letter == '\'')
					quoted += '\'';

				quoted += letter;
			};

			return quoted + '\'';
		};

		void ClearReadOnly(const std::filesystem::path& folder)
		{
			std::error_code code;

			for (auto entry = std::filesystem::recursive_directory_iterator(folder, code);
				entry != std::filesystem::recursive_directory_iterator();
				entry.increment(code))
				std::filesystem::permissions(entry->path(), std::filesystem::perms::owner_write, std::filesystem::perm_options::add, code);
		};

		void Fail(std::string* error, const std::string& what, const std::error_code& code)
		{
			if (code && error != nullptr && error->empty())
				*error = what + " (" + code.message() + ")";
		};
	};

	#pragma region Installed

	std::vector<Plugins::Plugin> Plugins::Installed(const std::filesystem::path& user_folder, const std::vector<std::string>& project_extensions)
	{
		std::map<std::string, std::filesystem::path> libraries;
		std::map<std::string, Manifest> manifests;
		std::map<std::string, std::string> names;
		std::error_code code;

		for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(user_folder, code))
		{
			if (!entry.is_regular_file(code))
				continue;

			const std::string file = entry.path().filename().string();

			if (EndsWith(file, manifest_extension))
			{
				const std::string name = file.substr(0, file.size() - std::string_view(manifest_extension).size());
				const nlohmann::json json = ReadJson(entry.path());

				if (!json.is_object())
					continue;

				manifests[Lower(name)] = { entry.path(), StringOf(json, source_key), StringOf(json, library_key) };
				names.emplace(Lower(name), name);
			}
			else if (entry.path().extension() == library_extension)
				libraries[Key(entry.path())] = entry.path();
		};

		std::set<std::string> project_keys;

		for (const std::string& extension : project_extensions)
			project_keys.insert(Key(extension));

		std::vector<Plugin> plugins;

		const auto add = [&plugins, &project_keys](Plugin plugin)
		{
			plugin.project = project_keys.contains(Key(plugin.library));
			project_keys.erase(Key(plugin.library));
			plugins.push_back(std::move(plugin));
		};

		std::set<std::string> taken;

		for (const auto& [lower, manifest] : manifests)
		{
			Plugin plugin{ names[lower], user_folder / (names[lower] + library_extension), manifest.source, manifest.file };
			const std::string beside = Key(plugin.library);

			if (!libraries.contains(beside) && !manifest.library.empty())
				plugin.library = manifest.library;

			plugin.user = libraries.contains(Key(plugin.library));
			taken.insert(Key(plugin.library));
			add(std::move(plugin));
		};

		for (const auto& [key, library] : libraries)
			if (!taken.contains(key))
				add({ library.stem().string(), library, { }, { }, true });

		for (const std::string& extension : project_extensions)
		{
			if (!project_keys.erase(Key(extension)))
				continue;

			const std::filesystem::path library(extension);

			plugins.push_back({ library.stem().string(), library, { }, { }, false, true });
		};

		for (Plugin& plugin : plugins)
			if (plugin.source.empty())
				plugin.source = SourceOf(plugin.library);

		std::stable_sort(plugins.begin(), plugins.end(), [](const Plugin& a, const Plugin& b) { return Lower(a.name) < Lower(b.name); });

		return plugins;
	};

	#pragma endregion

	#pragma region Catalogue

	std::vector<Plugins::Listing> Plugins::Catalogue(const std::filesystem::path& file)
	{
		const nlohmann::json json = ReadJson(file);
		std::vector<Listing> listings;

		if (!json.is_array())
			return listings;

		for (const nlohmann::json& entry : json)
		{
			Listing listing{ StringOf(entry, name_key), StringOf(entry, description_key), StringOf(entry, repository_key) };

			if (!listing.name.empty() && !listing.repository.empty())
				listings.push_back(std::move(listing));
		};

		return listings;
	};

	std::filesystem::path Plugins::CatalogueFile(const std::string& engine_root)
	{
		return std::filesystem::path(engine_root) / editor_folder / catalogue_file;
	};

	std::filesystem::path Plugins::SourceFolder(const std::filesystem::path& user_folder, const std::string& name)
	{
		return user_folder / sources_folder / name;
	};

	std::string Plugins::NameOf(const std::string& repository)
	{
		constexpr std::string_view separators = "/\\:";
		constexpr std::string_view git_extension = ".git";

		std::string_view text = repository;

		while (!text.empty() && (text.back() == '/' || text.back() == '\\'))
			text.remove_suffix(1);

		const size_t last = text.find_last_of(separators);
		std::string_view name = last == std::string_view::npos ? text : text.substr(last + 1);

		if (name.size() > git_extension.size() && name.ends_with(git_extension))
			name.remove_suffix(git_extension.size());

		return std::string(name);
	};

	bool Plugins::IsRepository(const std::string& repository)
	{
		constexpr char option = '-';
		constexpr char quote = '"';

		return !repository.empty()
			&& repository.front() != option
			&& std::ranges::none_of(repository, [](const char c) { return c == quote || std::iscntrl(static_cast<unsigned char>(c)); });
	};

	bool Plugins::IsFolderName(const std::string& name)
	{
		constexpr std::string_view reserved = "<>:\"/\\|?*";
		constexpr char space = ' ';
		constexpr char dot = '.';

		return !name.empty()
			&& name.back() != space
			&& name.back() != dot
			&& std::ranges::none_of(name, [reserved](const char c) { return reserved.find(c) != std::string_view::npos || std::iscntrl(static_cast<unsigned char>(c)); });
	};

	#pragma endregion

	#pragma region Project

	std::vector<std::string> Plugins::ProjectExtensions(const std::string& project_text, const std::filesystem::path& project_folder)
	{
		std::vector<std::string> extensions;

		for (const std::string_view line : Lines(project_text))
			if (const std::optional<std::string> value = ExtensionValue(line))
				extensions.push_back(Resolve(project_folder, *value));

		return extensions;
	};

	std::string Plugins::WithExtension(const std::string& project_text, const std::filesystem::path& library, const std::filesystem::path& project_folder)
	{
		std::string text = project_text;

		if (!text.empty() && text.back() != line_end)
			text += line_end;

		for (const std::string_view line : Lines(text))
			if (Names(line, library, project_folder))
				return text;

		std::filesystem::path relative = library.lexically_normal().lexically_relative(project_folder.lexically_normal());

		if (relative.empty())
			relative = library;

		return text + ProjectTemplate::extension_key + '=' + relative.generic_string() + line_end;
	};

	std::string Plugins::WithoutExtension(const std::string& project_text, const std::filesystem::path& library, const std::filesystem::path& project_folder)
	{
		std::string text;

		for (const std::string_view line : Lines(project_text))
			if (!Names(line, library, project_folder))
				text += line;

		return text;
	};

	#pragma endregion

	#pragma region Commands

	std::string Plugins::DownloadCommand(const std::string& repository, const std::filesystem::path& destination)
	{
		return "git clone --depth 1 --recurse-submodules \"" + repository + "\" " + Quoted(destination);
	};

	std::string Plugins::BuildCommand(const std::filesystem::path& source, const std::string& engine_root, const std::filesystem::path& extensions)
	{
#ifdef _WIN32
		const std::string steps =
			"$ErrorActionPreference = 'Stop'; $script = " + SingleQuoted(source / build_script) + "; " +
			"$arguments = @{ LoomRoot = " + SingleQuoted(engine_root) + " }; " +
			"if ((Get-Command -Name $script).Parameters.ContainsKey('Extensions')) { $arguments.Extensions = " + SingleQuoted(extensions) + " }; " +
			"& $script @arguments; exit $LASTEXITCODE";

		return std::string(powershell) + "-Command \"" + steps + "\"";
#else
		return "";
#endif
	};

	std::string Plugins::FetchCommand(const std::filesystem::path& source)
	{
#ifdef _WIN32
		return std::string(git_quiet_prompts) + "-C " + Quoted(source) + " fetch --quiet";
#else
		return "";
#endif
	};

	std::string Plugins::LastCommitCommand(const std::filesystem::path& source)
	{
#ifdef _WIN32
		return std::string(git_in) + Quoted(source) + " log -1 --format=%ct";
#else
		return "";
#endif
	};

	std::string Plugins::BehindCommand(const std::filesystem::path& source)
	{
#ifdef _WIN32
		return std::string(git_in) + Quoted(source) + " rev-list --count HEAD.." + git_upstream;
#else
		return "";
#endif
	};

	std::string Plugins::PullCommand(const std::filesystem::path& source)
	{
#ifdef _WIN32
		return std::string(git_in) + Quoted(source) + " merge --ff-only " + git_upstream;
#else
		return "";
#endif
	};

	std::string Plugins::InstallCommand(const std::filesystem::path& source, const std::filesystem::path& project_folder, bool uninstall)
	{
#ifdef _WIN32
		const std::string script = SingleQuoted(source / install_script);

		const std::string steps =
			"$ErrorActionPreference = 'Stop'; $script = " + script + "; " +
			"if (-not (Test-Path -LiteralPath $script)) { exit 0 }; " +
			"if (-not (Get-Command -Name $script).Parameters.ContainsKey('Project')) { exit 0 }; " +
			"& $script -Project " + SingleQuoted(project_folder) + (uninstall ? " -Uninstall" : "") + "; exit $LASTEXITCODE";

		return std::string(powershell) + "-Command \"" + steps + "\"";
#else
		return "";
#endif
	};

	#pragma endregion

	#pragma region Freshness

	std::string Plugins::UpdateReason(const Freshness& freshness)
	{
		if (!freshness.library)
			return reason_not_built;

		if (freshness.behind > 0)
			return std::to_string(freshness.behind) + (freshness.behind == 1 ? " commit" : " commits") + reason_behind;

		if (freshness.commit && *freshness.commit > *freshness.library)
			return reason_source_changed;

		if (freshness.editor > *freshness.library)
			return reason_editor_newer;

		return "";
	};

	std::optional<std::chrono::sys_seconds> Plugins::WriteTime(const std::filesystem::path& file)
	{
		std::error_code code;
		const std::filesystem::file_time_type written = std::filesystem::last_write_time(file, code);

		if (code)
			return std::nullopt;

#if defined(__cpp_lib_chrono) && __cpp_lib_chrono >= 201907L
		const std::chrono::system_clock::time_point system_time = std::chrono::clock_cast<std::chrono::system_clock>(written);
#else
		// libc++ has no clock_cast; the two clocks' offset now stands in for it.
		const std::chrono::system_clock::time_point system_time = std::chrono::system_clock::now()
			+ std::chrono::duration_cast<std::chrono::system_clock::duration>(written - std::filesystem::file_time_type::clock::now());
#endif

		return std::chrono::floor<std::chrono::seconds>(system_time);
	};

	std::filesystem::path Plugins::SourceOf(const std::filesystem::path& library)
	{
		std::error_code code;

		for (std::filesystem::path folder = library.parent_path(); !folder.empty(); folder = folder.parent_path())
		{
			if (std::filesystem::exists(folder / build_script, code))
				return folder;

			if (folder == folder.parent_path())
				break;
		};

		return { };
	};

	#pragma endregion

	#pragma region Files

	std::filesystem::path Plugins::AddLibrary(const std::filesystem::path& library, const std::filesystem::path& user_folder, std::string* error)
	{
		std::error_code code;

		if (!std::filesystem::is_regular_file(library, code) || library.extension() != library_extension)
		{
			if (error != nullptr)
				*error = "Not an extension library: " + library.string();

			return { };
		};

		std::filesystem::create_directories(user_folder, code);

		const std::filesystem::path copy = user_folder / library.filename();

		if (Key(copy) == Key(library))
			return copy;

		std::filesystem::copy_file(library, copy, std::filesystem::copy_options::overwrite_existing, code);

		if (code)
		{
			if (error != nullptr)
				*error = "Could not copy " + library.filename().string() + " (" + code.message() + ")";

			return { };
		};

		return copy;
	};

	bool Plugins::Remove(const Plugin& plugin, const std::filesystem::path& user_folder, std::string* error)
	{
		std::error_code code;
		std::string failure;

		if (IsUnder(plugin.library, user_folder) && plugin.library.extension() == library_extension)
		{
			std::filesystem::remove(plugin.library, code);
			Fail(&failure, "Could not delete " + plugin.library.filename().string(), code);
		};

		if (IsUnder(plugin.manifest, user_folder))
		{
			std::filesystem::remove(plugin.manifest, code);
			Fail(&failure, "Could not delete " + plugin.manifest.filename().string(), code);
		};

		if (IsUnder(plugin.source, user_folder / sources_folder))
		{
			ClearReadOnly(plugin.source);
			std::filesystem::remove_all(plugin.source, code);
			Fail(&failure, "Could not delete " + plugin.source.string(), code);
		};

		if (failure.empty())
			return true;

		if (error != nullptr)
			*error = failure;

		return false;
	};

	#pragma endregion
};
