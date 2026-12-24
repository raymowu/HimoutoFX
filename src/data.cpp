#include "data.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>

#include <nlohmann/json.hpp>

namespace {

using Json = nlohmann::json;

class HttpHandle {
public:
	explicit HttpHandle(HINTERNET handle) : handle_(handle) {}
	~HttpHandle() { if (handle_) WinHttpCloseHandle(handle_); }
	HttpHandle(const HttpHandle&) = delete;
	HttpHandle& operator=(const HttpHandle&) = delete;
	HINTERNET get() const { return handle_; }
	explicit operator bool() const { return handle_ != nullptr; }

private:
	HINTERNET handle_;
};

struct HttpResponse {
	DWORD status;
	std::string body;
};

std::string formatUtcDate(std::chrono::system_clock::time_point value) {
	const std::time_t time = std::chrono::system_clock::to_time_t(value);
	std::tm utc{};
	if (gmtime_s(&utc, &time) != 0) {
		throw std::runtime_error("Could not calculate UTC date");
	}
	char output[11]{};
	if (std::strftime(output, sizeof(output), "%Y-%m-%d", &utc) == 0) {
		throw std::runtime_error("Could not format UTC date");
	}
	return output;
}

int utcYear(std::chrono::system_clock::time_point value) {
	const std::time_t time = std::chrono::system_clock::to_time_t(value);
	std::tm utc{};
	if (gmtime_s(&utc, &time) != 0) {
		throw std::runtime_error("Could not calculate UTC year");
	}
	return utc.tm_year + 1900;
}

[[noreturn]] void throwWinHttpError(const char* operation) {
	throw std::runtime_error(std::string(operation) + " failed (WinHTTP error " +
		std::to_string(GetLastError()) + ")");
}

HttpResponse httpGet(const std::string& path) {
	HttpHandle session(WinHttpOpen(L"HimoutoFX/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
		WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
	if (!session) throwWinHttpError("Opening the HTTP session");
	WinHttpSetTimeouts(session.get(), 5000, 5000, 10000, 10000);

	HttpHandle connection(WinHttpConnect(session.get(), L"api.frankfurter.dev",
		INTERNET_DEFAULT_HTTPS_PORT, 0));
	if (!connection) throwWinHttpError("Connecting to Frankfurter");

	const std::wstring widePath(path.begin(), path.end());
	HttpHandle request(WinHttpOpenRequest(connection.get(), L"GET", widePath.c_str(),
		nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
	if (!request) throwWinHttpError("Creating the HTTP request");

	if (!WinHttpSendRequest(request.get(), L"Accept: application/json\r\n",
		static_cast<DWORD>(-1), WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
		throwWinHttpError("Sending the HTTP request");
	}
	if (!WinHttpReceiveResponse(request.get(), nullptr)) {
		throwWinHttpError("Receiving the HTTP response");
	}

	DWORD statusCode = 0;
	DWORD statusSize = sizeof(statusCode);
	if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
		WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX)) {
		throwWinHttpError("Reading the HTTP status code");
	}
	std::string response;
	for (;;) {
		DWORD available = 0;
		if (!WinHttpQueryDataAvailable(request.get(), &available)) {
			throwWinHttpError("Checking the response size");
		}
		if (available == 0) break;
		if (response.size() + available > 10 * 1024 * 1024) {
			throw std::runtime_error("Frankfurter response exceeded the size limit");
		}

		std::string chunk(available, '\0');
		DWORD downloaded = 0;
		if (!WinHttpReadData(request.get(), chunk.data(), available, &downloaded)) {
			throwWinHttpError("Reading the HTTP response");
		}
		response.append(chunk.data(), downloaded);
	}
	return {statusCode, response};
}

std::string cachePath(const std::string& dataDirectory,
	const std::string& base, const std::string& quote) {
	return (std::filesystem::path(dataDirectory) / "cache" /
		(base + "_" + quote + ".json")).string();
}

bool readCache(const std::string& path,
	std::vector<RatePoint>& history, std::string& error) {
	std::ifstream file(path);
	if (!file) {
		error = "cache missing";
		return false;
	}

	try {
		Json cache;
		file >> cache;
		if (!cache.contains("series") || !cache["series"].is_array()) {
			error = "cache has no series array";
			return false;
		}

		for (const Json& point : cache["series"]) {
			if (!point.contains("date") || !point.contains("rate")) continue;
			if (!point["date"].is_string() || !point["rate"].is_number()) continue;
			const double rate = point["rate"].get<double>();
			if (std::isfinite(rate)) {
				history.push_back({point["date"].get<std::string>(), rate});
			}
		}
		if (history.empty()) {
			error = "cache contains no valid rates";
			return false;
		}
		return true;
	}
	catch (const std::exception& exception) {
		error = exception.what();
		return false;
	}
}

void writeCache(const std::string& path, const std::string& base,
	const std::string& quote, const std::vector<RatePoint>& history) {
	std::filesystem::create_directories(std::filesystem::path(path).parent_path());
	Json cache;
	cache["base"] = base;
	cache["quote"] = quote;
	cache["series"] = Json::array();
	for (const RatePoint& point : history) {
		cache["series"].push_back({{"date", point.date}, {"rate", point.rate}});
	}

	std::ofstream file(path, std::ios::trunc);
	if (!file) {
		throw std::runtime_error("Could not write FX cache: " + path);
	}
	file << cache.dump(2);
}

bool cacheIsFresh(const std::string& path) {
	std::error_code error;
	const auto lastWrite = std::filesystem::last_write_time(path, error);
	if (error) return false;
	const auto age = std::chrono::system_clock::now() -
		std::chrono::clock_cast<std::chrono::system_clock>(lastWrite);
	return age < std::chrono::hours(24);
}

} // namespace

bool shouldSkipFrankfurterChunk(int httpStatus, const std::string& parseError) {
	return httpStatus == 404 || parseError == "No rates were returned for this currency pair";
}

bool parseFrankfurterRateJson(
	const std::string& jsonText,
	const std::string& quote,
	std::vector<RatePoint>& history,
	std::string& error) {
	history.clear();
	try {
		const Json response = Json::parse(jsonText);
		const auto rates = response.find("rates");
		if (rates == response.end() || !rates->is_object()) {
			error = "Frankfurter response has no rates object";
			return false;
		}

		for (auto item = rates->begin(); item != rates->end(); ++item) {
			const auto quoteRate = item.value().find(quote);
			if (quoteRate == item.value().end() || !quoteRate->is_number()) continue;
			const double rate = quoteRate->get<double>();
			if (std::isfinite(rate)) {
				history.push_back({item.key(), rate});
			}
		}

		std::sort(history.begin(), history.end(),
			[](const RatePoint& lhs, const RatePoint& rhs) { return lhs.date < rhs.date; });
		if (history.empty()) {
			error = "No rates were returned for this currency pair";
			return false;
		}
		error.clear();
		return true;
	}
	catch (const std::exception& exception) {
		error = exception.what();
		return false;
	}
}

FullHistoryResult loadFullHistory(
	const std::string& dataDirectory,
	const std::string& base,
	const std::string& quote,
	bool refresh) {
	if (base.empty() || quote.empty()) {
		return {{}, "Base and quote currencies are required"};
	}

	const std::string path = cachePath(dataDirectory, base, quote);
	if (!refresh && cacheIsFresh(path)) {
		std::vector<RatePoint> history;
		std::string cacheError;
		if (readCache(path, history, cacheError)) {
			return {std::move(history), ""};
		}
	}

	try {
		std::vector<RatePoint> history;
		const auto today = std::chrono::system_clock::now();
		const int finalYear = utcYear(today);

		for (int year = 1999; year <= finalYear; ++year) {
			const std::string start = year == 1999
				? "1999-01-04"
				: std::to_string(year) + "-01-01";
			const std::string end = year == finalYear
				? formatUtcDate(today)
				: std::to_string(year) + "-12-31";

			const std::string requestPath = "/v1/" + start + ".." + end +
				"?base=" + base + "&symbols=" + quote;
			std::vector<RatePoint> chunk;
			HttpResponse response = httpGet(requestPath);
			if (shouldSkipFrankfurterChunk(static_cast<int>(response.status), "")) {
				continue;
			}
			if (response.status < 200 || response.status >= 300) {
				return {{}, "Frankfurter returned HTTP " + std::to_string(response.status)};
			}

			std::string parseError;
			if (!parseFrankfurterRateJson(response.body, quote, chunk, parseError)) {
				if (shouldSkipFrankfurterChunk(static_cast<int>(response.status), parseError)) {
					continue;
				}
				return {{}, parseError};
			}

			for (const RatePoint& point : chunk) {
				if (history.empty() || history.back().date != point.date) {
					history.push_back(point);
				}
			}
		}

		std::sort(history.begin(), history.end(),
			[](const RatePoint& lhs, const RatePoint& rhs) { return lhs.date < rhs.date; });
		history.erase(std::unique(history.begin(), history.end(),
			[](const RatePoint& lhs, const RatePoint& rhs) { return lhs.date == rhs.date; }),
			history.end());

		if (history.empty()) {
			return {{}, "Frankfurter returned no history for this pair"};
		}

		writeCache(path, base, quote, history);
		return {std::move(history), ""};
	}
	catch (const std::exception& exception) {
		return {{}, exception.what()};
	}
}
