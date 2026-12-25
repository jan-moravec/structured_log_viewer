#include "text_table.hpp"
#include "text_util.hpp"

#include <catch2/catch_all.hpp>

TEST_CASE("TextTable keeps spaces that belong to the last cell", "[cli][text_table]")
{
    slp::TextTable table({"name", "value"});
    table.AddRow({"a", "x "});
    table.AddRow({"bb", "y"});
    CHECK(table.Render() == "name  value\na     x \nbb    y\n");
}

TEST_CASE("TextTable drops trailing empty cells and their padding", "[cli][text_table]")
{
    slp::TextTable table({"name", "value", "bar"});
    table.AddRow({"a", "1", ""});
    table.AddRow({"bb", "22"});
    table.SetCell(1, 2, "##");
    CHECK(table.Render() == "name  value  bar\na     1\nbb    22     ##\n");
}

TEST_CASE("TextTable shows control characters of a cell as escapes", "[cli][text_table]")
{
    slp::TextTable table({"value", "count"});
    table.AddRow({"a\nb\t\x1b[31mred", "1"});
    CHECK(table.Render() == "value              count\na\\nb\\t\\x1b[31mred  1\n");
}

TEST_CASE("EscapeControls leaves printable text alone", "[cli][text_table]")
{
    CHECK(slp::EscapeControls("plain \\ text") == "plain \\ text");
    CHECK(slp::EscapeControls("\xC5\xBElu\xC5\xA5") == "\xC5\xBElu\xC5\xA5");
    CHECK(slp::EscapeControls("\r\x7F") == "\\r\\x7f");
    // U+009B starts a terminal sequence like ESC does, and U+00A0 next to it is an ordinary character.
    CHECK(slp::EscapeControls("\xC2\x9B\xC2\xA0\xC2") == "\\x9b\xC2\xA0\xC2");
}
