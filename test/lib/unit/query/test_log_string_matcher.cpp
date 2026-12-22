/**
 * The expected results of the corpus are those of Qt 6.11. Unlike the default wildcard conversion of Qt, the PCRE2
 * matcher of loglib lets * and ? match a slash and a backslash.
 */

#include "string_matcher_corpus.hpp"

#include <loglib/query/internal/log_string_matcher.hpp>

#include <catch2/catch_all.hpp>

#include <cctype>
#include <set>
#include <string>
#include <string_view>

using namespace loglib;

TEST_CASE("The string matcher corpus covers every required axis", "[log_string_matcher]")
{
    const std::vector<StringMatcherCase> &cases = StringMatcherCorpus();
    REQUIRE(cases.size() >= 60);

    std::set<std::string> ids;
    bool sawExactly = false;
    bool sawContains = false;
    bool sawRegex = false;
    bool sawWildcard = false;
    for (const StringMatcherCase &entry : cases)
    {
        INFO(entry.id);
        REQUIRE(ids.insert(std::string(entry.id)).second);
        switch (entry.match)
        {
        case TextMatch::Exactly:
            sawExactly = true;
            break;
        case TextMatch::Contains:
            sawContains = true;
            break;
        case TextMatch::RegularExpression:
            sawRegex = true;
            break;
        case TextMatch::Wildcard:
            sawWildcard = true;
            break;
        }
    }
    CHECK(sawExactly);
    CHECK(sawContains);
    CHECK(sawRegex);
    CHECK(sawWildcard);

    const std::set<std::string_view> required = {
        "exactly-utf8-equal",
        "exactly-nul",
        "exactly-invalid-utf8-collapses",
        "exactly-leading-space",
        "exactly-interior-collapse",
        "exactly-empty-both",
        "regex-anchor-start",
        "regex-alternation",
        "regex-class",
        "wildcard-star",
        "wildcard-question",
        "wildcard-class",
        "wildcard-star-not-slash",
        "exactly-case",
        "contains-case",
        "regex-case",
        "wildcard-case",
    };
    for (const std::string_view id : required)
    {
        INFO(id);
        CHECK(ids.contains(std::string(id)));
    }
}

namespace
{

/** The PCRE2 matcher matches the three path wildcard cases that Qt does not. */
bool Pcre2ExpectsMatch(const StringMatcherCase &entry)
{
    if (entry.id == "wildcard-star-not-slash" || entry.id == "wildcard-star-not-backslash" ||
        entry.id == "wildcard-question-not-slash")
    {
        return true;
    }
    return entry.expected;
}

} // namespace

TEST_CASE("PCRE2 string matcher matches the Qt corpus except separator wildcards", "[log_string_matcher]")
{
    for (const StringMatcherCase &entry : StringMatcherCorpus())
    {
        INFO(entry.id);
        const auto matcher = loglib::internal::MakeStringMatcher(entry.pattern, entry.match);
        const bool actual = matcher(entry.haystack);
        if (entry.id == "wildcard-star-not-slash" || entry.id == "wildcard-star-not-backslash" ||
            entry.id == "wildcard-question-not-slash")
        {
            CHECK(entry.expected == false);
        }
        CHECK(actual == Pcre2ExpectsMatch(entry));
    }
}

namespace
{

/** The slow reference: a regular expression on the simplified cell, which every match type must agree with. */
bool ReferenceMatch(std::string_view regex, std::string_view haystack)
{
    return loglib::internal::MakeStringMatcher(regex, TextMatch::RegularExpression)(haystack);
}

/** A regular expression that matches the text literally: every ASCII punctuation and space byte gets a backslash. */
std::string EscapeLiteral(std::string_view text)
{
    std::string out;
    for (const char ch : text)
    {
        const auto byte = static_cast<unsigned char>(ch);
        if (byte > 0x20 && byte < 0x7F && std::ispunct(byte) != 0)
        {
            out.push_back('\\');
        }
        else if (byte == 0x20)
        {
            out.append("\\ ");
            continue;
        }
        out.push_back(ch);
    }
    return out;
}

} // namespace

TEST_CASE(
    "Contains, Exactly and star-text wildcard agree with a regular expression on cells that need simplifying",
    "[log_string_matcher]"
)
{
    using Match = loglib::TextMatch;
    const std::vector<std::string> haystacks = {
        "",
        "abc",
        "user-id=42",
        "  user-id=42  ",
        "user-id=42\t",
        "request  handled   for  user",
        "request handled for user",
        "timeout\tafter 5",
        "timeout after",
        "timeout  after",
        " timeout after ",
        "a\xC2\xA0 b",
        "a\xC2\xA0\x62",
        "a\xE2\x80\xA8\x62",
        "a\xE2\x80\xA8 b",
        "bad\xFF\x78",
        "na\xC3\xAFve",
        "na\xC3\xAFve user",
        "\xE2\x82",
        "line\nbreak",
        "x \r\n y",
        "foo bar",
        "foo\xA0\x62\x61r",
        " foo ",
        "foo",
        "food",
        "\tfoo ",
        "a b",
        "a\x01\x62",
        "a  b",
        "a\tb",
        "\x7F\x78",
    };
    // Needles that are already simplified, one for each kind that the fast paths treat differently: a plain word, inner
    // spaces, an edge space, text outside ASCII, a control byte and the empty needle.
    const std::vector<std::string> needles = {
        "user-id",
        "id=42",
        "timeout after",
        "a b",
        "x",
        "",
        " foo ",
        "foo",
        "foo ",
        " foo",
        "na\xC3\xAFve",
        "\xC3\xA9",
        "handled for user",
        "after",
        "b",
        "a\x01\x62",
        "na\xC3\xAFve user",
        "foo bar",
        "abc",
    };
    for (const std::string &needle : needles)
    {
        const std::string quoted = EscapeLiteral(needle);
        const auto contains = loglib::internal::MakeStringMatcher(needle, Match::Contains);
        const bool hasEdgeSpace = !needle.empty() && (needle.front() == ' ' || needle.back() == ' ');
        const auto exactly = loglib::internal::MakeStringMatcher(needle, Match::Exactly);
        const auto wildcard = loglib::internal::MakeStringMatcher("*" + needle + "*", Match::Wildcard);
        const bool plain = needle.find_first_of("*?[") == std::string::npos;
        for (const std::string &haystack : haystacks)
        {
            INFO("needle '" << needle << "' haystack '" << haystack << "'");
            CHECK(contains(haystack) == ReferenceMatch(quoted, haystack));
            if (!hasEdgeSpace)
            {
                CHECK(exactly(haystack) == ReferenceMatch("\\A" + quoted + "\\z", haystack));
            }
            if (plain)
            {
                CHECK(wildcard(haystack) == ReferenceMatch("\\A(?:.*" + quoted + ".*)\\z", haystack));
            }
        }
    }
}

TEST_CASE("Bytes that are not UTF-8 are matched as the replacement character", "[log_string_matcher]")
{
    using loglib::internal::MakeStringMatcher;
    const std::string broken = "a\xff"
                               "b";

    CHECK(MakeStringMatcher(broken, TextMatch::Contains)(broken));
    CHECK(MakeStringMatcher(broken, TextMatch::Exactly)(broken));
    CHECK(MakeStringMatcher("a.b", TextMatch::RegularExpression)(broken));
    CHECK(MakeStringMatcher(broken, TextMatch::RegularExpression)("a\xfe"
                                                                  "b"));
    CHECK_FALSE(MakeStringMatcher(broken, TextMatch::Contains)("ab"));
}

TEST_CASE("A wildcard reads bracket classes and takes other characters literally", "[log_string_matcher]")
{
    using loglib::internal::MakeStringMatcher;

    // A closing bracket right after the opening one belongs to the class.
    const auto bracket = MakeStringMatcher("[]a]", TextMatch::Wildcard);
    CHECK(bracket("]"));
    CHECK(bracket("a"));
    CHECK_FALSE(bracket("b"));

    CHECK_FALSE(MakeStringMatcher("[abc", TextMatch::Wildcard)("[abc"));
    CHECK(loglib::internal::StringPatternProblem("[abc", TextMatch::Wildcard).has_value());

    const std::string special = "a.^$+(){}|b";
    const auto literal = MakeStringMatcher(special, TextMatch::Wildcard);
    CHECK(literal(special));
    CHECK_FALSE(literal("aXb"));
}
