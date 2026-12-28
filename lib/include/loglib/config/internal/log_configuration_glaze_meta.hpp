/**
 * @brief JSON field names, enum spellings and the document shape of a configuration file.
 *
 * This header tells the JSON library how to read and write each config type, and defines the document that a
 * configuration file and the metadata line of a session bundle hold. Only the files that serialize the configuration
 * include it, so the public headers stay free of the JSON library.
 *
 * This is part of the config module.
 */
#pragma once

#include "loglib/config/filter_expression.hpp"
#include "loglib/config/highlight_rule.hpp"
#include "loglib/config/log_configuration.hpp"

#include <fmt/format.h>
#include <glaze/glaze.hpp>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace loglib::internal
{

/** @brief The version that a configuration file must carry. */
inline constexpr std::uint32_t CONFIGURATION_FORMAT_VERSION = 1;

/**
 * @brief A column as a file holds it. The type is present only when the user chose it, which is when the column has
 * autoDetect off. The other defaults are those of Column.
 */
struct ColumnDocument
{
    std::string header;
    std::vector<std::string> keys;
    std::optional<ColumnType> type;
    std::string printFormat;
    std::vector<std::string> parseFormats;
    bool visible = true;
    std::vector<std::pair<std::string, std::string>> levelMapping;
};

/** @brief The JSON document of a configuration. A missing view and a missing source have their defaults. */
struct ConfigurationDocument
{
    std::uint32_t version = 0;
    std::vector<ColumnDocument> columns;
    std::optional<SessionView> view;
    std::optional<SourceDescriptor> source;
};

/** @brief The document to write for a configuration. A Columns scope leaves out the view and the source. */
[[nodiscard]] inline ConfigurationDocument MakeDocument(const LogConfiguration &configuration, SaveScope scope)
{
    ConfigurationDocument document;
    document.version = CONFIGURATION_FORMAT_VERSION;
    document.columns.reserve(configuration.columns.size());
    for (const Column &column : configuration.columns)
    {
        ColumnDocument &out = document.columns.emplace_back();
        out.header = column.header;
        out.keys = column.keys;
        if (!column.autoDetect)
        {
            out.type = column.type;
        }
        out.printFormat = column.printFormat;
        out.parseFormats = column.parseFormats;
        out.visible = column.visible;
        out.levelMapping = column.levelMapping;
    }
    if (scope == SaveScope::Full)
    {
        document.view = configuration.view;
        document.source = configuration.source;
    }
    return document;
}

/** @brief The configuration that a document describes. The caller has checked the version. */
[[nodiscard]] inline LogConfiguration MakeConfiguration(ConfigurationDocument document)
{
    LogConfiguration configuration;
    configuration.columns.reserve(document.columns.size());
    for (ColumnDocument &in : document.columns)
    {
        Column &column = configuration.columns.emplace_back();
        column.header = std::move(in.header);
        column.keys = std::move(in.keys);
        column.autoDetect = !in.type.has_value();
        column.type = in.type.value_or(ColumnType::Any);
        column.printFormat = std::move(in.printFormat);
        column.parseFormats = std::move(in.parseFormats);
        column.visible = in.visible;
        column.levelMapping = std::move(in.levelMapping);
    }
    if (document.view.has_value())
    {
        configuration.view = std::move(*document.view);
    }
    configuration.source = std::move(document.source);
    return configuration;
}

/**
 * @brief Describes what is wrong with a document that was read without error, or gives nothing if it is sound. A
 * locator must have a key, because the key is how anchors and duplicate files find their source.
 */
[[nodiscard]] inline std::optional<std::string> FindDocumentProblem(const ConfigurationDocument &document)
{
    if (document.source.has_value())
    {
        for (const SourceLocator &locator : document.source->locators)
        {
            if (locator.key.empty())
            {
                return fmt::format("the locator '{}' has an empty key.", locator.path);
            }
        }
    }
    return std::nullopt;
}

/**
 * @brief The key that an unknown key error is about. The position is the one glaze reports: the first character of the
 * key in a plain object, and the character after its closing quote in an object that is read as one of several kinds
 * and whose kind is not known yet.
 */
[[nodiscard]] inline std::string_view UnknownKeyAt(std::string_view content, size_t position)
{
    if (position >= content.size())
    {
        return {};
    }
    // Walk the strings of the document up to the one that holds the position or ends right before it.
    size_t begin = 0;
    bool inString = false;
    for (size_t i = 0; i < content.size(); ++i)
    {
        if (inString && content[i] == '\\')
        {
            ++i;
        }
        else if (content[i] == '"')
        {
            if (inString && i + 1 >= position)
            {
                return content.substr(begin, i - begin);
            }
            inString = !inString;
            begin = i + 1;
        }
    }
    return {};
}

/**
 * @brief Describes a read error of a configuration document. For an unknown or missing key the first line names the
 * key, because callers often show only that line. The lines after it point at the place in the content.
 */
[[nodiscard]] inline std::string DescribeConfigurationError(const glz::error_ctx &error, std::string_view content)
{
    if (error.ec == glz::error_code::unknown_key)
    {
        return fmt::format(
            "unknown key '{}'.\n{}", UnknownKeyAt(content, error.count), glz::format_error(error, content)
        );
    }
    if (error.ec == glz::error_code::missing_key)
    {
        return fmt::format(
            "the required key '{}' is missing.\n{}", error.custom_error_message, glz::format_error(error, content)
        );
    }
    return glz::format_error(error, content);
}

/** @brief A condition of one kind as a file holds it, with the column keys beside the values of the kind. */
template <class Test> struct ConditionDocument
{
    std::vector<std::string> columnKeys;
    Test test;
};

/** @brief A condition of any kind as a file holds it. The alternatives are in the order of FilterCondition::test. */
using AnyConditionDocument = std::variant<
    ConditionDocument<TextCondition>,
    ConditionDocument<TimeCondition>,
    ConditionDocument<NumberCondition>,
    ConditionDocument<EnumerationCondition>,
    ConditionDocument<BooleanCondition>>;

/** @brief The document to write for a condition. */
[[nodiscard]] inline AnyConditionDocument MakeConditionDocument(const FilterCondition &condition)
{
    return std::visit(
        [&condition]<class Test>(const Test &test) -> AnyConditionDocument {
            return ConditionDocument<Test>{condition.columnKeys, test};
        },
        condition.test
    );
}

/** @brief The condition that a document describes. */
[[nodiscard]] inline FilterCondition MakeCondition(AnyConditionDocument document)
{
    return std::visit(
        [](auto &&kind) { return FilterCondition{std::move(kind.columnKeys), std::move(kind.test)}; },
        std::move(document)
    );
}

/** @brief Reads the condition member of an owner from its document form. */
template <class Owner>
inline constexpr auto READ_CONDITION =
    [](Owner &self, AnyConditionDocument document) { self.condition = MakeCondition(std::move(document)); };

/** @brief Writes the condition member of an owner in its document form. */
template <class Owner>
inline constexpr auto WRITE_CONDITION = [](const Owner &self) { return MakeConditionDocument(self.condition); };

/** @brief A base for the metas of types whose keys may all be missing. They then keep the default of their member. */
struct AllKeysOptional
{
    static constexpr bool
    requires_key(std::string_view /*key*/, bool /*nullable*/) // NOLINT(readability-identifier-naming)
    {
        return false;
    }
};

} // namespace loglib::internal

// The names keys and value are required by the JSON library's reflection.
// NOLINTBEGIN(readability-identifier-naming)

/**
 * @brief The saved names of the column types.
 *
 * Enums are written as strings, which keeps saved files readable and stable. The strings are lowerCamelCase while the
 * C++ enumerators are UpperCamelCase. The specializations live in this header so the public headers do not include the
 * JSON library. The name floating is used for the type because double is a keyword.
 */
template <> struct glz::meta<loglib::ColumnType>
{
    using enum loglib::ColumnType;
    static constexpr std::array keys{
        "any", "string", "boolean", "integer", "floating", "number", "time", "enumeration", "level"
    };
    static constexpr std::array value{Any, String, Boolean, Integer, Floating, Number, Time, Enumeration, Level};
};

template <> struct glz::meta<loglib::TextMatch>
{
    using enum loglib::TextMatch;
    static constexpr std::array keys{"exactly", "contains", "regularExpression", "wildcard"};
    static constexpr std::array value{Exactly, Contains, RegularExpression, Wildcard};
};

template <> struct glz::meta<loglib::SourceDescriptor::Kind>
{
    using enum loglib::SourceDescriptor::Kind;
    static constexpr std::array keys{"file", "networkStream", "stdin"};
    static constexpr std::array value{File, NetworkStream, Stdin};
};

template <> struct glz::meta<loglib::LogFormat>
{
    using enum loglib::LogFormat;
    static constexpr std::array keys{"json", "logfmt", "csv", "regex"};
    static constexpr std::array value{Json, Logfmt, Csv, Regex};
};

template <> struct glz::meta<loglib::ContinuationMode>
{
    using enum loglib::ContinuationMode;
    /** @brief The names pair with the values by position. Their case is part of the saved format. */
    static constexpr std::array keys{"none", "indented", "untilNextHeader"};
    static constexpr std::array value{None, Indented, UntilNextHeader};
};

template <> struct glz::meta<loglib::RegexSettings> : loglib::internal::AllKeysOptional
{
    using T = loglib::RegexSettings;
    static constexpr auto value = object("pattern", &T::pattern, "headerAnchor", &T::headerAnchor);
};

template <> struct glz::meta<loglib::FormatSpec> : loglib::internal::AllKeysOptional
{
    using T = loglib::FormatSpec;

    /** @brief The regex settings are written only for the regex format. */
    static constexpr auto readRegex = [](T &self, loglib::RegexSettings value) { self.regex = std::move(value); };
    static constexpr auto writeRegex = [](const T &self) -> std::optional<loglib::RegexSettings> {
        if (self.regex == loglib::RegexSettings{})
        {
            return std::nullopt;
        }
        return self.regex;
    };

    static constexpr auto value =
        object("type", &T::format, "regex", glz::custom<readRegex, writeRegex>, "continuation", &T::continuation);
};

/** @brief A locator needs both of its keys. An empty key is rejected after reading, see FindDocumentProblem. */
template <> struct glz::meta<loglib::SourceLocator>
{
    using T = loglib::SourceLocator;
    static constexpr bool requires_key(std::string_view key, bool /*nullable*/)
    {
        return key == "path" || key == "key";
    }
    static constexpr auto value = object("path", &T::path, "key", &T::key);
};

template <> struct glz::meta<loglib::ListenerTls> : loglib::internal::AllKeysOptional
{
    using T = loglib::ListenerTls;
    static constexpr auto value = object(
        "certificateChain",
        &T::certificateChain,
        "privateKey",
        &T::privateKey,
        "caBundle",
        &T::caBundle,
        "requireClientCertificate",
        &T::requireClientCertificate
    );
};

template <> struct glz::meta<loglib::ListenerSettings> : loglib::internal::AllKeysOptional
{
    using T = loglib::ListenerSettings;

    static constexpr auto readAskBeforeStart = [](T &self, bool value) { self.askBeforeStart = value; };
    static constexpr auto writeAskBeforeStart = [](const T &self) {
        return self.askBeforeStart ? std::optional<bool>(true) : std::nullopt;
    };

    static constexpr auto value = object(
        "detectFormat",
        &T::detectFormat,
        "maxClients",
        &T::maxClients,
        "tls",
        &T::tls,
        "askBeforeStart",
        glz::custom<readAskBeforeStart, writeAskBeforeStart>
    );
};

/**
 * @brief The saved field names of the nested types are listed explicitly. Renaming a member then fails to compile and
 * cannot silently change the saved format.
 */
template <> struct glz::meta<loglib::SourceDescriptor> : loglib::internal::AllKeysOptional
{
    using T = loglib::SourceDescriptor;

    /** @brief Only a followed file has the key, so that a program that does not know it can read all other sessions. */
    static constexpr auto readFollow = [](T &self, bool value) { self.follow = value; };
    static constexpr auto writeFollow = [](const T &self) {
        return self.follow ? std::optional<bool>(true) : std::nullopt;
    };

    static constexpr auto value = object(
        "kind",
        &T::kind,
        "format",
        &T::format,
        "locators",
        &T::locators,
        "followRotationSiblings",
        &T::followRotationSiblings,
        "follow",
        glz::custom<readFollow, writeFollow>,
        "listener",
        &T::listener
    );
};

/** @brief A column needs a header and keys. Every other field has the default of Column. */
template <> struct glz::meta<loglib::internal::ColumnDocument>
{
    using T = loglib::internal::ColumnDocument;
    static constexpr bool requires_key(std::string_view key, bool /*nullable*/)
    {
        return key == "header" || key == "keys";
    }
    static constexpr auto value = object(
        "header",
        &T::header,
        "keys",
        &T::keys,
        "type",
        &T::type,
        "printFormat",
        &T::printFormat,
        "parseFormats",
        &T::parseFormats,
        "visible",
        &T::visible,
        "levelMapping",
        &T::levelMapping
    );
};

/** @brief The version and the columns are required. The view and the source may be missing. */
template <> struct glz::meta<loglib::internal::ConfigurationDocument>
{
    using T = loglib::internal::ConfigurationDocument;
    static constexpr bool requires_key(std::string_view key, bool /*nullable*/)
    {
        return key == "version" || key == "columns";
    }
    static constexpr auto value =
        object("version", &T::version, "columns", &T::columns, "view", &T::view, "source", &T::source);
};

template <> struct glz::meta<loglib::SessionView> : loglib::internal::AllKeysOptional
{
    using T = loglib::SessionView;

    /** @brief The key is written only if there are such filters, so that an older program can read other sessions. */
    static constexpr auto readDisabled = [](T &self, std::vector<loglib::internal::AnyConditionDocument> documents) {
        self.disabledFilters.clear();
        for (loglib::internal::AnyConditionDocument &document : documents)
        {
            self.disabledFilters.push_back(loglib::internal::MakeCondition(std::move(document)));
        }
    };
    static constexpr auto writeDisabled =
        [](const T &self) -> std::optional<std::vector<loglib::internal::AnyConditionDocument>> {
        if (self.disabledFilters.empty())
        {
            return std::nullopt;
        }
        std::vector<loglib::internal::AnyConditionDocument> documents;
        documents.reserve(self.disabledFilters.size());
        for (const loglib::FilterCondition &condition : self.disabledFilters)
        {
            documents.push_back(loglib::internal::MakeConditionDocument(condition));
        }
        return documents;
    };

    static constexpr auto value = object(
        "expression",
        &T::expression,
        "disabledFilters",
        glz::custom<readDisabled, writeDisabled>,
        "sort",
        &T::sort,
        "highlightRules",
        &T::highlightRules,
        "anchors",
        &T::anchors
    );
};

/**
 * @brief The saved form of a condition is one object with the column keys, a kind field and the fields of that kind:
 *
 *   { "columnKeys": ["msg"], "kind": "text", "match": "contains", "pattern": "timeout" }
 *
 * A missing field keeps the default of its member, and a field of another kind is an unknown key.
 */
template <>
struct glz::meta<loglib::internal::ConditionDocument<loglib::TextCondition>> : loglib::internal::AllKeysOptional
{
    using T = loglib::internal::ConditionDocument<loglib::TextCondition>;
    static constexpr auto value = object(
        "columnKeys",
        &T::columnKeys,
        "match",
        [](auto &&self) -> auto & { return self.test.match; },
        "pattern",
        [](auto &&self) -> auto & { return self.test.pattern; }
    );
};

template <>
struct glz::meta<loglib::internal::ConditionDocument<loglib::TimeCondition>> : loglib::internal::AllKeysOptional
{
    using T = loglib::internal::ConditionDocument<loglib::TimeCondition>;
    static constexpr auto value = object(
        "columnKeys",
        &T::columnKeys,
        "begin",
        [](auto &&self) -> auto & { return self.test.begin; },
        "end",
        [](auto &&self) -> auto & { return self.test.end; }
    );
};

template <>
struct glz::meta<loglib::internal::ConditionDocument<loglib::NumberCondition>> : loglib::internal::AllKeysOptional
{
    using T = loglib::internal::ConditionDocument<loglib::NumberCondition>;
    static constexpr auto value = object(
        "columnKeys",
        &T::columnKeys,
        "min",
        [](auto &&self) -> auto & { return self.test.min; },
        "max",
        [](auto &&self) -> auto & { return self.test.max; }
    );
};

template <>
struct glz::meta<loglib::internal::ConditionDocument<loglib::EnumerationCondition>> : loglib::internal::AllKeysOptional
{
    using T = loglib::internal::ConditionDocument<loglib::EnumerationCondition>;
    static constexpr auto value = object(
        "columnKeys",
        &T::columnKeys,
        "values",
        [](auto &&self) -> auto & { return self.test.values; },
        "exactValues",
        [](auto &&self) -> auto & { return self.test.exactValues; }
    );
};

template <>
struct glz::meta<loglib::internal::ConditionDocument<loglib::BooleanCondition>> : loglib::internal::AllKeysOptional
{
    using T = loglib::internal::ConditionDocument<loglib::BooleanCondition>;
    static constexpr auto value = object(
        "columnKeys",
        &T::columnKeys,
        "includeTrue",
        [](auto &&self) -> auto & { return self.test.includeTrue; },
        "includeFalse",
        [](auto &&self) -> auto & { return self.test.includeFalse; }
    );
};

/** @brief The kind names are part of the saved format. They pair with the alternatives by position. */
template <> struct glz::meta<loglib::internal::AnyConditionDocument>
{
    static constexpr std::string_view tag = "kind";
    static constexpr auto ids = std::array{"text", "time", "number", "enumeration", "boolean"};
};

/**
 * @brief The saved form of the filter tree. Each node is an object with a kind field next to its payload:
 *
 *   { "kind": "and", "children": [ ... ] }
 *   { "kind": "or",  "children": [ ... ] }
 *   { "kind": "not", "child": <sub-expression> }
 *   { "kind": "leaf", "condition": <FilterCondition> }
 *
 * The kind comes from the tag of the variant specialization below, and each node type exposes only its payload.
 */
template <> struct glz::meta<loglib::FilterExpression::Leaf> : loglib::internal::AllKeysOptional
{
    using T = loglib::FilterExpression::Leaf;
    static constexpr auto value =
        object("condition", glz::custom<loglib::internal::READ_CONDITION<T>, loglib::internal::WRITE_CONDITION<T>>);
};

template <> struct glz::meta<loglib::FilterExpression::And> : loglib::internal::AllKeysOptional
{
    using T = loglib::FilterExpression::And;
    static constexpr auto value = object("children", &T::children);
};

template <> struct glz::meta<loglib::FilterExpression::Or> : loglib::internal::AllKeysOptional
{
    using T = loglib::FilterExpression::Or;
    static constexpr auto value = object("children", &T::children);
};

/**
 * @brief The child of a Not is a smart pointer, which the JSON library reads and writes by itself. A null child is
 * saved as null and loaded as null, and an editor treats such a tree as unfinished and turns it into match-all.
 */
template <> struct glz::meta<loglib::FilterExpression::Not> : loglib::internal::AllKeysOptional
{
    using T = loglib::FilterExpression::Not;
    static constexpr auto value = object("child", &T::child);
};

/**
 * @brief The kind field sits in the same object as the payload fields. The kind names are part of the saved format, so
 * add new alternatives at the end and never reorder them.
 */
template <>
struct glz::meta<std::variant<
    loglib::FilterExpression::Leaf,
    loglib::FilterExpression::And,
    loglib::FilterExpression::Or,
    loglib::FilterExpression::Not>>
{
    static constexpr std::string_view tag = "kind";
    static constexpr auto ids = std::array{"leaf", "and", "or", "not"};
};

template <> struct glz::meta<loglib::FilterExpression>
{
    using T = loglib::FilterExpression;
    static constexpr auto value = &T::node;
};

template <> struct glz::meta<loglib::SortDirection>
{
    using enum loglib::SortDirection;
    static constexpr std::array keys{"ascending", "descending"};
    static constexpr std::array value{Ascending, Descending};
};

template <> struct glz::meta<loglib::Sort> : loglib::internal::AllKeysOptional
{
    using T = loglib::Sort;
    static constexpr auto value = object("columnKeys", &T::columnKeys, "direction", &T::direction);
};

/**
 * @brief The saved form of one anchor:
 *
 *   { "pathKey": "...",    // identifies the source file
 *     "lineId":  1234,     // the line id from the parser
 *     "colorIndex": 0,     // the palette color
 *     "note":    "..." }   // optional, loads as an empty string when missing
 *
 * Every field is optional and has the default of AnchorEntry.
 */
template <> struct glz::meta<loglib::AnchorEntry> : loglib::internal::AllKeysOptional
{
    using T = loglib::AnchorEntry;
    static constexpr auto value =
        object("pathKey", &T::pathKey, "lineId", &T::lineId, "colorIndex", &T::colorIndex, "note", &T::note);
};

template <> struct glz::meta<loglib::HighlightStyle> : loglib::internal::AllKeysOptional
{
    using T = loglib::HighlightStyle;
    static constexpr auto value = object(
        "foregroundIndex",
        &T::foregroundIndex,
        "backgroundIndex",
        &T::backgroundIndex,
        "bold",
        &T::bold,
        "italic",
        &T::italic
    );
};

template <> struct glz::meta<loglib::HighlightRule> : loglib::internal::AllKeysOptional
{
    using T = loglib::HighlightRule;
    static constexpr auto value = object(
        "name",
        &T::name,
        "enabled",
        &T::enabled,
        "condition",
        glz::custom<loglib::internal::READ_CONDITION<T>, loglib::internal::WRITE_CONDITION<T>>,
        "style",
        &T::style
    );
};
// NOLINTEND(readability-identifier-naming)
