#pragma once

#include "Plugins.h"

#include <atomic>
#include <condition_variable>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>


namespace Loom
{
	/**
	* Loom::PluginUpdates
	* - Whether each plugin is out of date: its library's, its source's last commit's
	*   and the editor's write times, and the commits its remote has that it lacks
	* - Checks run on a worker thread of their own, so they never hold up the panel's
	*   jobs. Collect hands their results over on the main thread, between frames
	* - Every check fetches its source first; one runs at a time, and a request made
	*   during one runs once more after it
	*/
	struct PluginUpdates final
	{
		PluginUpdates();
		PluginUpdates(const PluginUpdates&) = delete;
		PluginUpdates& operator=(const PluginUpdates&) = delete;
		~PluginUpdates();

		// Asks the worker to check these plugins, merging into a request it has not started.
		// Plugins checked earlier and absent here keep their results.
		void Check(const std::vector<Plugins::Plugin>& plugins);

		// Takes the results that arrived since the last call; true when there were any.
		bool Collect();

		// The latest result for the plugin, none before its first check ends.
		std::optional<Plugins::Freshness> Find(const Plugins::Plugin& plugin) const;

		// The same plugin's key in Find and Check.
		static std::string KeyOf(const Plugins::Plugin& plugin);

	private:
		struct Request
		{
			std::vector<Plugins::Plugin> plugins;
		};

		#pragma region Worker

		void Run();
		Plugins::Freshness Measure(const Plugins::Plugin& plugin);

		#pragma endregion

		#pragma region State

		std::map<std::string, Plugins::Freshness> m_known{ };

		// Shared with the worker, under m_mutex.
		mutable std::mutex m_mutex;
		std::condition_variable m_wake;
		std::optional<Request> m_request{ };
		std::map<std::string, Plugins::Freshness> m_arrived{ };
		bool m_stopping = false;

		// Ends the git and build commands a check is waiting on, so exit never waits on a network.
		std::atomic<bool> m_abort{ false };

		std::thread m_thread;

		#pragma endregion
	};
};
