#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>

#include <GLFW/glfw3.h>
#include <imgui.h>
#include <backends/imgui_impl_glfw.h>
#include <backends/imgui_impl_opengl3.h>
#include <nlohmann/json.hpp>

#include "data.h"

namespace {

using Json = nlohmann::json;

struct Currency {
    std::string code;
    std::string name;
};

struct CurrencyResult {
    std::vector<Currency> currencies;
    std::string error;
};

struct WatchlistPair {
    std::string base;
    std::string quote;
};

std::string watchlistPairKey(const WatchlistPair& pair) {
    return pair.base + " / " + pair.quote;
}

bool watchlistContains(const std::vector<WatchlistPair>& watchlist,
    const std::string& base, const std::string& quote) {
    return std::any_of(watchlist.begin(), watchlist.end(),
        [&base, &quote](const WatchlistPair& pair) {
            return pair.base == base && pair.quote == quote;
        });
}

bool eraseWatchlistPair(std::vector<WatchlistPair>& watchlist,
    const std::size_t index) {
    if (index >= watchlist.size()) {
        return false;
    }
    watchlist.erase(watchlist.begin() + static_cast<std::ptrdiff_t>(index));
    return true;
}

std::filesystem::path watchlistPath() {
    return std::filesystem::path(DATA_DIR) / "watchlist.json";
}

std::vector<WatchlistPair> loadWatchlist() {
    std::vector<WatchlistPair> watchlist;
    std::ifstream file(watchlistPath());
    if (!file) {
        return watchlist;
    }

    try {
        Json document;
        file >> document;
        if (!document.is_array()) {
            return watchlist;
        }

        for (const Json& item : document) {
            if (!item.is_object() || !item.contains("base") || !item.contains("quote")) {
                continue;
            }
            if (!item["base"].is_string() || !item["quote"].is_string()) {
                continue;
            }

            const WatchlistPair pair{
                item["base"].get<std::string>(),
                item["quote"].get<std::string>()
            };
            if (!pair.base.empty() && !pair.quote.empty() && pair.base != pair.quote &&
                !watchlistContains(watchlist, pair.base, pair.quote)) {
                watchlist.push_back(pair);
            }
        }
    }
    catch (const std::exception& error) {
        std::cerr << "Could not load watchlist: " << error.what() << '\n';
    }
    return watchlist;
}

void saveWatchlist(const std::vector<WatchlistPair>& watchlist) {
    std::error_code error;
    std::filesystem::create_directories(watchlistPath().parent_path(), error);

    Json document = Json::array();
    for (const WatchlistPair& pair : watchlist) {
        document.push_back({{"base", pair.base}, {"quote", pair.quote}});
    }

    const std::filesystem::path destination = watchlistPath();
    const std::filesystem::path temporary = destination.string() + ".tmp";
    std::ofstream file(temporary, std::ios::trunc);
    if (!file) {
        std::cerr << "Could not open watchlist file for writing: " << destination << '\n';
        return;
    }
    file << document.dump(2);
    file.close();

    if (!file) {
        std::cerr << "Could not write watchlist file: " << destination << '\n';
        return;
    }

    std::filesystem::remove(destination, error);
    std::filesystem::rename(temporary, destination, error);
    if (error) {
        std::cerr << "Could not save watchlist: " << error.message() << '\n';
    }
}

struct RateResult {
    std::vector<RatePoint> history;
    std::string error;
};

class HttpHandle {
public:
    explicit HttpHandle(HINTERNET handle) : handle_(handle) {}
    ~HttpHandle() {
        if (handle_ != nullptr) {
            WinHttpCloseHandle(handle_);
        }
    }

    HttpHandle(const HttpHandle&) = delete;
    HttpHandle& operator=(const HttpHandle&) = delete;

    HINTERNET get() const { return handle_; }
    explicit operator bool() const { return handle_ != nullptr; }

private:
    HINTERNET handle_;
};

[[noreturn]] void throwWinHttpError(const char* operation) {
    throw std::runtime_error(std::string(operation) + " failed (WinHTTP error " +
        std::to_string(GetLastError()) + ")");
}

std::string httpGet(const std::string& path) {
    HttpHandle session(WinHttpOpen(L"HimoutoFX/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) {
        throwWinHttpError("Opening the HTTP session");
    }
    WinHttpSetTimeouts(session.get(), 5000, 5000, 10000, 10000);

    HttpHandle connection(WinHttpConnect(session.get(), L"api.frankfurter.dev",
        INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (!connection) {
        throwWinHttpError("Connecting to Frankfurter");
    }

    const std::wstring requestPath(path.begin(), path.end());
    HttpHandle request(WinHttpOpenRequest(connection.get(), L"GET", requestPath.c_str(),
        nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
    if (!request) {
        throwWinHttpError("Creating the HTTP request");
    }

    if (!WinHttpSendRequest(request.get(), L"Accept: application/json\r\n",
        static_cast<DWORD>(-1), WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
        throwWinHttpError("Sending the HTTP request");
    }
    if (!WinHttpReceiveResponse(request.get(), nullptr)) {
        throwWinHttpError("Receiving the HTTP response");
    }

    DWORD statusCode = 0;
    DWORD statusCodeSize = sizeof(statusCode);
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusCodeSize, WINHTTP_NO_HEADER_INDEX)) {
        throwWinHttpError("Reading the HTTP status code");
    }
    if (statusCode < 200 || statusCode >= 300) {
        throw std::runtime_error("Frankfurter returned HTTP " + std::to_string(statusCode));
    }

    std::string response;
    for (;;) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request.get(), &available)) {
            throwWinHttpError("Checking the response size");
        }
        if (available == 0) {
            break;
        }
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
    return response;
}

std::string formatUtcDate(std::chrono::system_clock::time_point timePoint) {
    const std::time_t time = std::chrono::system_clock::to_time_t(timePoint);
    std::tm utc{};
    if (gmtime_s(&utc, &time) != 0) {
        throw std::runtime_error("Could not calculate the date range");
    }

    char date[11]{};
    if (std::strftime(date, sizeof(date), "%Y-%m-%d", &utc) == 0) {
        throw std::runtime_error("Could not format the date range");
    }
    return date;
}

CurrencyResult fetchCurrencies() {
    try {
        const Json response = Json::parse(httpGet("/v1/currencies"));
        if (!response.is_object()) {
            throw std::runtime_error("Unexpected currency-list response from Frankfurter");
        }

        CurrencyResult result;
        for (auto item = response.begin(); item != response.end(); ++item) {
            if (item.value().is_string()) {
                result.currencies.push_back({item.key(), item.value().get<std::string>()});
            }
        }
        std::sort(result.currencies.begin(), result.currencies.end(),
            [](const Currency& lhs, const Currency& rhs) { return lhs.code < rhs.code; });
        if (result.currencies.empty()) {
            throw std::runtime_error("Frankfurter returned no supported currencies");
        }
        return result;
    }
    catch (const std::exception& error) {
        return {{}, error.what()};
    }
}

RateResult fetchRateHistory(const std::string& base, const std::string& quote, bool refresh) {
    if (base == quote) {
        return {{}, "Choose two different currencies"};
    }

    FullHistoryResult result = loadFullHistory(DATA_DIR, base, quote, refresh);
    return {std::move(result.history), std::move(result.error)};
}

std::string currencyLabel(const Currency& currency) {
    return currency.code + " - " + currency.name;
}

enum class ChartRange {
    OneDay,
    OneMonth,
    OneYear,
    TenYears,
    All
};

std::vector<RatePoint> historyForRange(const std::vector<RatePoint>& history, ChartRange range) {
    if (history.empty() || range == ChartRange::All) {
        return history;
    }

    const std::string& latestDate = history.back().date;
    if (latestDate.size() != 10) {
        return history;
    }

    std::tm latest{};
    latest.tm_year = std::stoi(latestDate.substr(0, 4)) - 1900;
    latest.tm_mon = std::stoi(latestDate.substr(5, 2)) - 1;
    latest.tm_mday = std::stoi(latestDate.substr(8, 2));
    latest.tm_isdst = -1;

    std::time_t latestTime = std::mktime(&latest);
    if (latestTime == static_cast<std::time_t>(-1)) {
        return history;
    }

    std::chrono::hours lookback;
    switch (range) {
    case ChartRange::OneDay: lookback = std::chrono::hours(24); break;
    case ChartRange::OneMonth: lookback = std::chrono::hours(24 * 30); break;
    case ChartRange::OneYear: lookback = std::chrono::hours(24 * 365); break;
    case ChartRange::TenYears: lookback = std::chrono::hours(24 * 365 * 10); break;
    case ChartRange::All: return history;
    }

    const std::time_t cutoffTime = latestTime - std::chrono::duration_cast<std::chrono::seconds>(lookback).count();
    std::tm cutoff{};
    if (localtime_s(&cutoff, &cutoffTime) != 0) {
        return history;
    }

    char cutoffDate[11]{};
    if (std::strftime(cutoffDate, sizeof(cutoffDate), "%Y-%m-%d", &cutoff) == 0) {
        return history;
    }

    const auto begin = std::lower_bound(history.begin(), history.end(), std::string(cutoffDate),
        [](const RatePoint& point, const std::string& date) { return point.date < date; });
    return std::vector<RatePoint>(begin, history.end());
}

constexpr float kComboWidth = 270.0f;
constexpr float kSwapWidth = 48.0f;

bool drawCurrencyCombo(const char* id, std::string& selectedCode,
    const std::string& otherCode, const std::vector<Currency>& currencies) {
    const auto selected = std::find_if(currencies.begin(), currencies.end(),
        [&selectedCode](const Currency& currency) { return currency.code == selectedCode; });
    const std::string preview = selected == currencies.end() ? "Select currency" : currencyLabel(*selected);

    bool changed = false;
    ImGui::SetNextItemWidth(kComboWidth);
    if (ImGui::BeginCombo(id, preview.c_str())) {
        for (const Currency& currency : currencies) {
            if (currency.code == otherCode) {
                continue;
            }
            const bool isSelected = currency.code == selectedCode;
            const std::string labelText = currencyLabel(currency);
            if (ImGui::Selectable(labelText.c_str(), isSelected)) {
                selectedCode = currency.code;
                changed = true;
            }
            if (isSelected) {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }
    return changed;
}

bool drawSwapButton(float height) {
    const bool clicked = ImGui::Button("##swap_currencies", ImVec2(kSwapWidth, height));
    const ImVec2 buttonMin = ImGui::GetItemRectMin();
    const ImVec2 buttonMax = ImGui::GetItemRectMax();
    const ImVec2 center((buttonMin.x + buttonMax.x) * 0.5f, (buttonMin.y + buttonMax.y) * 0.5f);
    const ImU32 color = ImGui::GetColorU32(ImGuiCol_Text);
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    constexpr float pi = 3.14159265358979323846f;
    constexpr float radius = 10.0f;
    constexpr float arrowLength = 5.0f;
    constexpr float arrowHalfWidth = 3.0f;

    const float upperStart = 200.0f * pi / 180.0f;
    const float upperEnd = 340.0f * pi / 180.0f;
    drawList->PathArcTo(center, radius, upperStart, upperEnd, 16);
    drawList->PathStroke(color, ImDrawFlags_None, 1.8f);
    const ImVec2 upperTip(center.x + radius * std::cos(upperEnd), center.y + radius * std::sin(upperEnd));
    const ImVec2 upperDirection(std::cos(upperEnd + pi * 0.5f), std::sin(upperEnd + pi * 0.5f));
    const ImVec2 upperNormal(-upperDirection.y, upperDirection.x);
    const ImVec2 upperBase(upperTip.x - upperDirection.x * arrowLength, upperTip.y - upperDirection.y * arrowLength);
    drawList->AddTriangleFilled(upperTip,
        ImVec2(upperBase.x + upperNormal.x * arrowHalfWidth, upperBase.y + upperNormal.y * arrowHalfWidth),
        ImVec2(upperBase.x - upperNormal.x * arrowHalfWidth, upperBase.y - upperNormal.y * arrowHalfWidth), color);

    const float lowerStart = 20.0f * pi / 180.0f;
    const float lowerEnd = 160.0f * pi / 180.0f;
    drawList->PathArcTo(center, radius, lowerStart, lowerEnd, 16);
    drawList->PathStroke(color, ImDrawFlags_None, 1.8f);
    const ImVec2 lowerTip(center.x + radius * std::cos(lowerEnd), center.y + radius * std::sin(lowerEnd));
    const ImVec2 lowerDirection(std::cos(lowerEnd + pi * 0.5f), std::sin(lowerEnd + pi * 0.5f));
    const ImVec2 lowerNormal(-lowerDirection.y, lowerDirection.x);
    const ImVec2 lowerBase(lowerTip.x - lowerDirection.x * arrowLength, lowerTip.y - lowerDirection.y * arrowLength);
    drawList->AddTriangleFilled(lowerTip,
        ImVec2(lowerBase.x + lowerNormal.x * arrowHalfWidth, lowerBase.y + lowerNormal.y * arrowHalfWidth),
        ImVec2(lowerBase.x - lowerNormal.x * arrowHalfWidth, lowerBase.y - lowerNormal.y * arrowHalfWidth), color);

    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Swap base and quote currencies");
    }
    return clicked;
}

void drawRateChart(const std::vector<RatePoint>& history) {
    const ImVec2 size = ImGui::GetContentRegionAvail();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    const ImU32 panelColor = IM_COL32(19, 26, 39, 255);
    const ImU32 gridColor = IM_COL32(48, 59, 76, 255);
    const ImU32 textColor = IM_COL32(145, 158, 178, 255);
    const ImU32 lineColor = IM_COL32(85, 190, 255, 255);

    drawList->AddRectFilled(origin, ImVec2(origin.x + size.x, origin.y + size.y), panelColor, 8.0f);
    if (history.empty() || size.x < 160.0f || size.y < 120.0f) {
        drawList->AddText(ImVec2(origin.x + 20.0f, origin.y + 20.0f), textColor,
            history.empty() ? "No historical observations are available." : "Chart area is too small.");
        ImGui::Dummy(size);
        return;
    }

    if (history.size() == 1) {
        const float left = origin.x + 78.0f;
        const float right = origin.x + size.x - 20.0f;
        const float top = origin.y + 22.0f;
        const float bottom = origin.y + size.y - 42.0f;
        const float y = (top + bottom) * 0.5f;
        const char* date = history.front().date.c_str();
        char label[32];
        std::snprintf(label, sizeof(label), "%.4f", history.front().rate);
        drawList->AddLine(ImVec2(left, y), ImVec2(right, y), gridColor, 1.0f);
        drawList->AddCircleFilled(ImVec2((left + right) * 0.5f, y), 5.0f, lineColor);
        drawList->AddText(ImVec2(origin.x + 10.0f, y - 7.0f), textColor, label);
        const ImVec2 labelSize = ImGui::CalcTextSize(date);
        drawList->AddText(ImVec2((left + right) * 0.5f - labelSize.x * 0.5f, bottom + 12.0f), textColor, date);
        ImGui::Dummy(size);
        return;
    }

    const double rawMin = std::min_element(history.begin(), history.end(),
        [](const RatePoint& lhs, const RatePoint& rhs) { return lhs.rate < rhs.rate; })->rate;
    const double rawMax = std::max_element(history.begin(), history.end(),
        [](const RatePoint& lhs, const RatePoint& rhs) { return lhs.rate < rhs.rate; })->rate;
    const double rawRange = rawMax - rawMin;
    const double margin = rawRange > 0.0 ? rawRange * 0.08 : std::max(std::abs(rawMin) * 0.01, 0.01);
    const double minRate = rawMin - margin;
    const double maxRate = rawMax + margin;

    const float left = origin.x + 78.0f;
    const float right = origin.x + size.x - 20.0f;
    const float top = origin.y + 22.0f;
    const float bottom = origin.y + size.y - 42.0f;
    const float plotWidth = right - left;
    const float plotHeight = bottom - top;

    for (int tick = 0; tick <= 4; ++tick) {
        const float fraction = static_cast<float>(tick) / 4.0f;
        const float y = bottom - fraction * plotHeight;
        const double value = minRate + (maxRate - minRate) * fraction;
        char label[32];
        std::snprintf(label, sizeof(label), "%.4f", value);
        drawList->AddLine(ImVec2(left, y), ImVec2(right, y), gridColor, 1.0f);
        drawList->AddText(ImVec2(origin.x + 10.0f, y - 7.0f), textColor, label);
    }

    for (int tick = 0; tick <= 4; ++tick) {
        const float fraction = static_cast<float>(tick) / 4.0f;
        const float x = left + fraction * plotWidth;
        drawList->AddLine(ImVec2(x, top), ImVec2(x, bottom), gridColor, 1.0f);
    }

    std::vector<ImVec2> points;
    points.reserve(history.size());
    for (std::size_t index = 0; index < history.size(); ++index) {
        const float xFraction = static_cast<float>(index) / static_cast<float>(history.size() - 1);
        const float yFraction = static_cast<float>((history[index].rate - minRate) / (maxRate - minRate));
        points.emplace_back(left + xFraction * plotWidth, bottom - yFraction * plotHeight);
    }

    drawList->PushClipRect(ImVec2(left, top), ImVec2(right, bottom), true);
    drawList->AddPolyline(points.data(), static_cast<int>(points.size()), lineColor, ImDrawFlags_None, 2.0f);
    drawList->PopClipRect();

    const int dateIndexes[] = {0, static_cast<int>(history.size() / 2), static_cast<int>(history.size() - 1)};
    for (int index : dateIndexes) {
        const float fraction = static_cast<float>(index) / static_cast<float>(history.size() - 1);
        const std::string& date = history[static_cast<std::size_t>(index)].date;
        const ImVec2 labelSize = ImGui::CalcTextSize(date.c_str());
        drawList->AddText(ImVec2(left + fraction * plotWidth - labelSize.x * 0.5f, bottom + 12.0f), textColor, date.c_str());
    }

    ImGui::Dummy(size);
}

void setupStyle() {
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowPadding = ImVec2(20.0f, 18.0f);
    style.FramePadding = ImVec2(12.0f, 9.0f);
    style.ItemSpacing = ImVec2(10.0f, 10.0f);
    style.WindowRounding = 0.0f;
    style.FrameRounding = 6.0f;
    style.ChildRounding = 8.0f;
    style.Colors[ImGuiCol_WindowBg] = ImVec4(0.055f, 0.075f, 0.11f, 1.0f);
    style.Colors[ImGuiCol_ChildBg] = ImVec4(0.075f, 0.095f, 0.14f, 1.0f);
    style.Colors[ImGuiCol_FrameBg] = ImVec4(0.12f, 0.15f, 0.21f, 1.0f);
    style.Colors[ImGuiCol_Header] = ImVec4(0.15f, 0.32f, 0.47f, 1.0f);
    style.Colors[ImGuiCol_HeaderHovered] = ImVec4(0.19f, 0.40f, 0.58f, 1.0f);
    style.Colors[ImGuiCol_HeaderActive] = ImVec4(0.17f, 0.37f, 0.55f, 1.0f);
}

} // namespace

int main() {
    if (!glfwInit()) {
        std::cerr << "Failed to initialize GLFW.\n";
        return 1;
    }

    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 0);
    GLFWwindow* window = glfwCreateWindow(1280, 800, "HimoutoFX | Currency Monitor", nullptr, nullptr);
    if (window == nullptr) {
        std::cerr << "Failed to create the application window.\n";
        glfwTerminate();
        return 1;
    }

    glfwMakeContextCurrent(window);
    glfwSwapInterval(1);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    setupStyle();
    ImGui_ImplGlfw_InitForOpenGL(window, true);
    ImGui_ImplOpenGL3_Init("#version 130");

    std::vector<Currency> currencies;
    std::vector<RatePoint> history;
    std::string currencyError;
    std::string rateError;
    std::string baseCode;
    std::string quoteCode;
    std::vector<WatchlistPair> watchlist = loadWatchlist();
    std::size_t selectedWatchlistIndex = 0;
    if (!watchlist.empty()) {
        baseCode = watchlist.front().base;
        quoteCode = watchlist.front().quote;
    }
    ChartRange chartRange = ChartRange::OneYear;
    bool currencyLoading = true;
    bool ratesLoading = false;
    std::future<CurrencyResult> currencyRequest = std::async(std::launch::async, fetchCurrencies);
    std::vector<std::pair<std::uint64_t, std::future<RateResult>>> rateRequests;
    std::uint64_t currentRateRequest = 0;

    auto requestRates = [&](bool refresh = false) {
        if (baseCode.empty() || quoteCode.empty()) {
            return;
        }
        ++currentRateRequest;
        history.clear();
        rateError.clear();
        ratesLoading = true;
        const std::string requestedBase = baseCode;
        const std::string requestedQuote = quoteCode;
        rateRequests.emplace_back(currentRateRequest,
            std::async(std::launch::async, [requestedBase, requestedQuote, refresh]() {
                return fetchRateHistory(requestedBase, requestedQuote, refresh);
            }));
    };

    while (!glfwWindowShouldClose(window)) {
        glfwPollEvents();

        if (currencyLoading && currencyRequest.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            CurrencyResult result = currencyRequest.get();
            currencyLoading = false;
            currencies = std::move(result.currencies);
            currencyError = std::move(result.error);
            if (currencyError.empty()) {
                const auto hasCode = [&currencies](const std::string& code) {
                    return std::find_if(currencies.begin(), currencies.end(),
                        [&code](const Currency& currency) { return currency.code == code; }) != currencies.end();
                };
                baseCode = hasCode("USD") ? "USD" : currencies.front().code;
                quoteCode = hasCode("EUR") && baseCode != "EUR" ? "EUR" : std::string{};
                if (quoteCode.empty()) {
                    const auto quote = std::find_if(currencies.begin(), currencies.end(),
                        [&baseCode](const Currency& currency) { return currency.code != baseCode; });
                    if (quote != currencies.end()) {
                        quoteCode = quote->code;
                    }
                }
                if (quoteCode.empty()) {
                    currencyError = "Frankfurter must provide at least two currencies to compare.";
                }
                else {
                    const auto persistedPair = std::find_if(watchlist.begin(), watchlist.end(),
                        [&hasCode](const WatchlistPair& pair) {
                            return hasCode(pair.base) && hasCode(pair.quote);
                        });
                    if (persistedPair != watchlist.end()) {
                        baseCode = persistedPair->base;
                        quoteCode = persistedPair->quote;
                        selectedWatchlistIndex = static_cast<std::size_t>(
                            std::distance(watchlist.begin(), persistedPair));
                    }
                    requestRates();
                }
            }
        }

        for (auto request = rateRequests.begin(); request != rateRequests.end();) {
            if (request->second.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
                RateResult result = request->second.get();
                if (request->first == currentRateRequest) {
                    history = std::move(result.history);
                    rateError = std::move(result.error);
                    ratesLoading = false;
                }
                request = rateRequests.erase(request);
            }
            else {
                ++request;
            }
        }

        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();

        const ImGuiViewport* viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(viewport->WorkPos);
        ImGui::SetNextWindowSize(viewport->WorkSize);
        ImGui::Begin("HimoutoFX", nullptr,
            ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings);

        ImGui::TextColored(ImVec4(0.40f, 0.76f, 1.0f, 1.0f), "HimoutoFX");
        ImGui::SameLine();
        ImGui::TextDisabled("Frankfurter currency monitor");
        ImGui::Separator();
        ImGui::Spacing();

        ImGui::BeginChild("watchlist_sidebar", ImVec2(220.0f, 0.0f), true);
        ImGui::Text("WATCHLIST");
        ImGui::Spacing();

        if (watchlist.empty()) {
            ImGui::TextDisabled("No saved pairs");
            ImGui::TextWrapped("Choose a pair, then add it to your watchlist.");
        }
        else {
            for (std::size_t index = 0; index < watchlist.size(); ++index) {
                ImGui::PushID(static_cast<int>(index));
                const bool selected = index == selectedWatchlistIndex;
                if (ImGui::Selectable(watchlistPairKey(watchlist[index]).c_str(), selected,
                    0, ImVec2(0.0f, 34.0f))) {
                    selectedWatchlistIndex = index;
                    baseCode = watchlist[index].base;
                    quoteCode = watchlist[index].quote;
                    requestRates();
                }
                ImGui::PopID();
            }

            ImGui::Spacing();
            if (!watchlist.empty()) {
                if (ImGui::Button("Remove selected", ImVec2(-1.0f, 0.0f)) &&
                    selectedWatchlistIndex < watchlist.size()) {
                    eraseWatchlistPair(watchlist, selectedWatchlistIndex);
                    saveWatchlist(watchlist);
                    if (watchlist.empty()) {
                        selectedWatchlistIndex = 0;
                    }
                    else {
                        if (selectedWatchlistIndex >= watchlist.size()) {
                            selectedWatchlistIndex = watchlist.size() - 1;
                        }
                        baseCode = watchlist[selectedWatchlistIndex].base;
                        quoteCode = watchlist[selectedWatchlistIndex].quote;
                        requestRates();
                    }
                }
            }
        }
        ImGui::EndChild();

        ImGui::SameLine();
        ImGui::BeginChild("pair_view", ImVec2(0.0f, 0.0f), false);

        if (currencyLoading) {
            ImGui::TextDisabled("Loading supported currencies from Frankfurter...");
        }
        else if (!currencyError.empty()) {
            ImGui::TextWrapped("Could not load currencies: %s", currencyError.c_str());
            if (ImGui::Button("Retry currency list")) {
                currencyLoading = true;
                currencyError.clear();
                currencyRequest = std::async(std::launch::async, fetchCurrencies);
            }
        }
        else {
            const float rowX = ImGui::GetCursorPosX();
            const float itemGap = ImGui::GetStyle().ItemSpacing.x;

            // Labels row
            ImGui::TextDisabled("Base currency");
            ImGui::SameLine();
            ImGui::SetCursorPosX(rowX + kComboWidth + itemGap + kSwapWidth + itemGap);
            ImGui::TextDisabled("Quote currency");

            // Controls row: every item is a framed widget, so they share one baseline
            bool selectionChanged = drawCurrencyCombo("##base_currency", baseCode, quoteCode, currencies);
            ImGui::SameLine();
            if (drawSwapButton(ImGui::GetFrameHeight())) {
                std::swap(baseCode, quoteCode);
                selectionChanged = true;
            }
            ImGui::SameLine();
            selectionChanged = drawCurrencyCombo("##quote_currency", quoteCode, baseCode, currencies) || selectionChanged;
            ImGui::SameLine(0.0f, 24.0f);
            const bool refreshRequested = ImGui::Button("Refresh rates");

            ImGui::SameLine(0.0f, 8.0f);
            const bool alreadyWatched = watchlistContains(watchlist, baseCode, quoteCode);
            if (alreadyWatched) {
                ImGui::BeginDisabled();
            }
            const bool addRequested = ImGui::Button("Add to watchlist");
            if (alreadyWatched) {
                ImGui::EndDisabled();
            }
            if (addRequested && !alreadyWatched) {
                watchlist.push_back({baseCode, quoteCode});
                selectedWatchlistIndex = watchlist.size() - 1;
                saveWatchlist(watchlist);
            }

            if (refreshRequested) {
                requestRates(true);
            }
            else if (selectionChanged) {
                requestRates(false);
            }

            ImGui::Spacing();
            ImGui::TextDisabled("Full historical reference rates; Frankfurter is not a live tick feed.");
            ImGui::Separator();

            if (ratesLoading) {
                ImGui::TextDisabled("Fetching %s / %s history...", baseCode.c_str(), quoteCode.c_str());
            }
            else if (!rateError.empty()) {
                ImGui::TextWrapped("Could not load rates: %s", rateError.c_str());
            }
            else if (!history.empty()) {
                const RatePoint& latest = history.back();
                ImGui::TextColored(ImVec4(0.40f, 0.86f, 0.69f, 1.0f),
                    "1 %s = %.5f %s", baseCode.c_str(), latest.rate, quoteCode.c_str());
                ImGui::SameLine();
                ImGui::TextDisabled("As of %s  |  %zu daily observations",
                    latest.date.c_str(), history.size());
                ImGui::Spacing();
                const char* rangeLabels[] = {"1D", "1M", "1Y", "10Y", "All"};
                for (int rangeIndex = 0; rangeIndex < 5; ++rangeIndex) {
                    if (rangeIndex > 0) {
                        ImGui::SameLine();
                    }
                    ImGui::PushID(rangeIndex);
                    const bool selected = static_cast<int>(chartRange) == rangeIndex;
                    if (selected) {
                        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.17f, 0.37f, 0.55f, 1.0f));
                    }
                    if (ImGui::SmallButton(rangeLabels[rangeIndex])) {
                        chartRange = static_cast<ChartRange>(rangeIndex);
                    }
                    if (selected) {
                        ImGui::PopStyleColor();
                    }
                    ImGui::PopID();
                }

                ImGui::BeginChild("rate_chart", ImVec2(0.0f, -28.0f), true);
                drawRateChart(historyForRange(history, chartRange));
                ImGui::EndChild();
                ImGui::TextDisabled("Source: Frankfurter API, based on daily reference exchange rates.");
            }
        }

        ImGui::EndChild();
        ImGui::End();

        ImGui::Render();
        int displayWidth = 0;
        int displayHeight = 0;
        glfwGetFramebufferSize(window, &displayWidth, &displayHeight);
        glViewport(0, 0, displayWidth, displayHeight);
        glClearColor(0.055f, 0.075f, 0.11f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        glfwSwapBuffers(window);
    }

    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    glfwDestroyWindow(window);
    glfwTerminate();
    return 0;
}
