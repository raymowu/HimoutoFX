#include "data.h"

#include <gtest/gtest.h>

TEST(FrankfurterParserTest, ParsesAndSortsDailyRates) {
	const std::string json = R"({
		"amount": 1,
		"base": "USD",
		"start_date": "2024-01-01",
		"end_date": "2024-01-03",
		"rates": {
			"2024-01-03": {"EUR": 0.93},
			"2024-01-01": {"EUR": 0.91},
			"2024-01-02": {"EUR": 0.92}
		}
	})";

	std::vector<RatePoint> history;
	std::string error;
	ASSERT_TRUE(parseFrankfurterRateJson(json, "EUR", history, error)) << error;
	ASSERT_EQ(history.size(), 3u);
	EXPECT_EQ(history[0].date, "2024-01-01");
	EXPECT_DOUBLE_EQ(history[0].rate, 0.91);
	EXPECT_EQ(history[1].date, "2024-01-02");
	EXPECT_DOUBLE_EQ(history[1].rate, 0.92);
	EXPECT_EQ(history[2].date, "2024-01-03");
	EXPECT_DOUBLE_EQ(history[2].rate, 0.93);
}

TEST(FrankfurterParserTest, IgnoresMissingQuoteAndInvalidNumbers) {
	const std::string json = R"({
		"rates": {
			"2024-01-01": {"USD": 1.25},
			"2024-01-02": {"EUR": 0.92},
			"2024-01-03": {}
		}
	})";

	std::vector<RatePoint> history;
	std::string error;
	ASSERT_TRUE(parseFrankfurterRateJson(json, "EUR", history, error)) << error;
	ASSERT_EQ(history.size(), 1u);
	EXPECT_EQ(history[0].date, "2024-01-02");
}

TEST(FrankfurterParserTest, RejectsMalformedResponse) {
	std::vector<RatePoint> history;
	std::string error;
	EXPECT_FALSE(parseFrankfurterRateJson("not json", "EUR", history, error));
	EXPECT_FALSE(error.empty());
}

TEST(FrankfurterChunkTest, Skips404AndEmptyRanges) {
	EXPECT_TRUE(shouldSkipFrankfurterChunk(404, ""));
	EXPECT_TRUE(shouldSkipFrankfurterChunk(200,
		"No rates were returned for this currency pair"));
}

TEST(FrankfurterChunkTest, DoesNotSkipServerErrorsOrMalformedResponses) {
	EXPECT_FALSE(shouldSkipFrankfurterChunk(500, ""));
	EXPECT_FALSE(shouldSkipFrankfurterChunk(200, "not json"));
}
