#pragma once

#include <string>
#include <vector>

struct RatePoint {
	std::string date;
	double rate;
};

struct FullHistoryResult {
	std::vector<RatePoint> history;
	std::string error;
};

bool shouldSkipFrankfurterChunk(int httpStatus, const std::string& parseError);

bool parseFrankfurterRateJson(
	const std::string& jsonText,
	const std::string& quote,
	std::vector<RatePoint>& history,
	std::string& error);

FullHistoryResult loadFullHistory(
	const std::string& dataDirectory,
	const std::string& base,
	const std::string& quote,
	bool refresh);
