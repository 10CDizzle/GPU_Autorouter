#include "catch2/catch.hpp"
#include "core/Json.h"

TEST_CASE("Json: values of every type", "[core][json]")
{
    JsonValue v;
    std::string error;
    // Kept out of the REQUIRE macro: Catch stringizes its arguments.
    const std::string text = R"({"n": -1.5e2, "s": "a\"b\\cé", "t": true, "f": false, "z": null,
                                 "a": [1, [2], {}], "o": {"k": "v"}})";
    const bool parsed = ParseJson(text, v, error);
    INFO(error);
    REQUIRE(parsed);
    CHECK(v.IsObject());
    CHECK(v.NumberOr("n", 0) == Approx(-150));
    CHECK(v.StringOr("s", "") == "a\"b\\c\xC3\xA9");
    CHECK(v.Find("t")->boolean);
    CHECK_FALSE(v.Find("f")->boolean);
    CHECK(v.Find("z")->type == JsonValue::Type::Null);
    REQUIRE(v.Find("a")->array.size() == 3);
    CHECK(v.Find("a")->array[1].array[0].number == 2);
    CHECK(v.Find("o")->StringOr("k", "") == "v");
    CHECK(v.Find("missing") == nullptr);
    CHECK(v.NumberOr("s", 7) == 7); // wrong type falls back
}

TEST_CASE("Json: malformed documents are rejected", "[core][json]")
{
    JsonValue v;
    std::string error;
    for (const char* bad : {"", "{", "{\"a\" 1}", "[1,]x", "\"unterminated", "{\"a\": tru}", "[1] [2]"}) {
        INFO(bad);
        CHECK_FALSE(ParseJson(bad, v, error));
        CHECK_FALSE(error.empty());
    }
}
