#include "framework/configfile.h"
#include "framework/logger.h"
#include "framework/logger_file.h"

#include <cstdlib>
#include <fstream>
#include <regex>
#include <string>

int main(int argc, char **argv)
{
	if (OpenApoc::config().parseOptions(argc, argv))
	{
		return EXIT_FAILURE;
	}

	const char *logPath = std::getenv("OPENAPOC_TEST_LOG");
	if (!logPath)
	{
		return EXIT_FAILURE;
	}

	OpenApoc::enableFileLogger(logPath);
	LogError("timestamp regression test");

	std::ifstream file(logPath);
	std::string line;
	std::getline(file, line);
	const std::regex timestampedError(
	    R"(^\[[0-9]{4}-[0-9]{2}-[0-9]{2} [0-9]{2}:[0-9]{2}:[0-9]{2}\] E )");
	return std::regex_search(line, timestampedError) ? EXIT_SUCCESS : EXIT_FAILURE;
}
