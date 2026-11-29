#pragma once

#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>


namespace Loom
{
	/**
	* Loom::Plugins
	* - What the Plugins panel knows without drawing: the extensions installed
	*   in the user folder or named by the open project, the catalogue of ones
	*   to download, and the commands and file edits that add or remove one
	* - No ImGui, so the tests link it
	*/
	struct Plugins final
	{
		struct Plugin
		{
			std::string name;

			// The DLL that loads.
			std::filesystem::path library;

			// The manifest's Source, else the nearest folder above the library holding
			// update-extension.ps1, empty if none.
			std::filesystem::path source;

			// The .extension.json, empty if none.
			std::filesystem::path manifest;

			// A .dll in the user folder: loads in every project.
			bool user = false;

			// The open project's extension= lines name library.
			bool project = false;
		};

		struct Listing
		{
			std::string name;
			std::string description;
			std::string repository;
		};

		// What decides whether a plugin is out of date.
		struct Freshness
		{
			// When the library was written; none when it is missing.
			std::optional<std::chrono::sys_seconds> library;

			// When the running editor's executable was written.
			std::chrono::sys_seconds editor{ };

			// The source repository's last commit; none when it is not a git repository.
			std::optional<std::chrono::sys_seconds> commit;

			// Commits its upstream has that it lacks.
			int behind = 0;
		};

		static constexpr const char* manifest_extension = ".extension.json";
		static constexpr const char* sources_folder = "Sources";
		static constexpr const char* catalogue_file = "Plugins.json";
		static constexpr const char* build_script = "update-extension.ps1";

		// Every .dll and manifest in user_folder, merged by name, plus each
		// project extension that names no library of theirs (named by its stem).
		// project marks those whose library a project extension resolves to.
		// Sorted by name, case-insensitively.
		static std::vector<Plugin> Installed(const std::filesystem::path& user_folder, const std::vector<std::string>& project_extensions);

		// The catalogue's listings; empty when the file is missing or not a JSON array.
		// Entries missing name or repository are skipped.
		static std::vector<Listing> Catalogue(const std::filesystem::path& file);
		static std::filesystem::path CatalogueFile(const std::string& engine_root);

		// <user_folder>/Sources/<name>
		static std::filesystem::path SourceFolder(const std::filesystem::path& user_folder, const std::string& name);

		// The last path segment of a repository URL or path, without .git.
		static std::string NameOf(const std::string& repository);

		// Whether git can be handed it as one quoted argument, and not as an option.
		static bool IsRepository(const std::string& repository);

		// Whether it can be a folder under Sources, and stays in it.
		static bool IsFolderName(const std::string& name);

		// The project's extension= values, resolved against project_folder and lexically normal.
		static std::vector<std::string> ProjectExtensions(const std::string& project_text, const std::filesystem::path& project_folder);

		// The text with an extension=<library relative to project_folder, generic '/' separators> line
		// appended, unless a line already resolves to library. Other lines and their order stay; ends in '\n'.
		static std::string WithExtension(const std::string& project_text, const std::filesystem::path& library, const std::filesystem::path& project_folder);

		// The text without the extension= lines that resolve to library.
		static std::string WithoutExtension(const std::string& project_text, const std::filesystem::path& library, const std::filesystem::path& project_folder);

		// Command lines for HiddenProcess. Empty where the platform cannot run them (non-Windows: Build/Install).
		static std::string DownloadCommand(const std::string& repository, const std::filesystem::path& destination);
		static std::string BuildCommand(const std::filesystem::path& source, const std::string& engine_root, const std::filesystem::path& extensions);

		// Git command lines for HiddenProcess, run on source. Empty where the platform cannot run them.
		// Fetch never prompts for credentials. LastCommit prints the unix seconds of HEAD's committer
		// date, Behind the count of commits HEAD..@{upstream}, Pull fast-forwards to @{upstream}.
		static std::string FetchCommand(const std::filesystem::path& source);
		static std::string LastCommitCommand(const std::filesystem::path& source);
		static std::string BehindCommand(const std::filesystem::path& source);
		static std::string PullCommand(const std::filesystem::path& source);

		// Why the plugin needs an update, empty when it has none. The first that applies:
		// not built, behind its remote, source committed since it was built, built before this editor.
		static std::string UpdateReason(const Freshness& freshness);

		// The file's write time, none when it is missing.
		static std::optional<std::chrono::sys_seconds> WriteTime(const std::filesystem::path& file);

		// The nearest folder holding update-extension.ps1, from the library's own folder upwards; empty when none.
		static std::filesystem::path SourceOf(const std::filesystem::path& library);

		// Runs source\install.ps1 -Project <folder> [-Uninstall] when it has a Project parameter,
		// and exits 0 without doing anything when there is no install.ps1 or it has none.
		static std::string InstallCommand(const std::filesystem::path& source, const std::filesystem::path& project_folder, bool uninstall);

		// Copies library into user_folder (overwriting one of the same name). The copy's path, or empty and why.
		static std::filesystem::path AddLibrary(const std::filesystem::path& library, const std::filesystem::path& user_folder, std::string* error);

		// Deletes the plugin's user-folder .dll and its manifest, and its source only when that is
		// under user_folder/Sources. Never deletes anything outside user_folder. False and why on failure.
		static bool Remove(const Plugin& plugin, const std::filesystem::path& user_folder, std::string* error);
	};
};
