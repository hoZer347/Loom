#pragma once

#include "sqlite/sqlite3.h"

#include <string>

namespace Loom
{
	struct SQLDB final
	{
		// C++ Wrapper for SQLite3
		// Might be expanded to incorporate more functionality

		SQLDB(const std::string& file_name = "database.db");
		~SQLDB();

		void Request(const std::string& request);

	private:
		const std::string file_name;
		sqlite3* db = nullptr;
	};
};
