#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>


namespace Loom
{
	/**
	* Loom::ExtensionLibrary
	* - The extensions the editor loaded. Each library in the folder loads from
	*   a copy, so a rebuild can replace it while editors hold it open
	* - One that fails to load is reported to the console and skipped
	*/
	struct ExtensionLibrary final
	{
		ExtensionLibrary() = default;
		ExtensionLibrary(const ExtensionLibrary&) = delete;
		ExtensionLibrary& operator=(const ExtensionLibrary&) = delete;
		~ExtensionLibrary() { Unload(); };

		// A folder for the user's extensions, shared by every editor on the machine.
		static std::filesystem::path UserFolder();

		void Load(const std::filesystem::path& folder);

		// Loads one library file, or reports why it could not.
		void Open(const std::filesystem::path& library);

		// Stops every extension, removes their panels and menu items, and frees the libraries.
		void Unload();

		// Stops the extension opened from this library file and frees it, with the
		// panels and menu items it added. False when none was opened from it.
		bool Close(const std::filesystem::path& library);

		size_t Count() const { return m_loaded.size(); };

		// What a library exports.
		struct Entry
		{
			int (*abi)() = nullptr;
			void (*start)() = nullptr;
			void (*stop)() = nullptr;
		};

		// Starts an extension and keeps it until Unload. If refused, gives why,
		// and any panel or menu item it added is gone.
		std::optional<std::string> Admit(const Entry& entry, void* module, const std::filesystem::path& copy);

	private:
		struct Loaded
		{
			void* module = nullptr;
			void (*stop)() = nullptr;
			std::filesystem::path copy;

			// The file Open was given, empty for one admitted directly.
			std::filesystem::path source;
		};

		static void Stop(const Loaded& loaded);
		static void Free(const Loaded& loaded);

		std::vector<Loaded> m_loaded{ };
	};
};
