#include <loglib_test/filters.hpp>

#include <loglib/core/enum_dictionary.hpp>
#include <loglib/core/key_index.hpp>

#include <span>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace loglib_test
{

loglib::CompiledFilterExpression CompiledEnumLeaf(
    const loglib::LogTable &table, std::size_t columnIndex, const std::vector<std::string> &selectedValues
)
{
    const loglib::KeyId key = table.Keys().Find(table.Layout().Columns()[columnIndex].keys.front());
    if (key == loglib::INVALID_KEY_ID)
    {
        throw std::logic_error("CompiledEnumLeaf: the column has no key in the table");
    }
    const loglib::EnumDictionary *dictionary = table.EnumDictionaries().Find(key);
    if (dictionary == nullptr)
    {
        throw std::logic_error("CompiledEnumLeaf: the column has no enumeration dictionary");
    }

    std::vector<std::string_view> views;
    views.reserve(selectedValues.size());
    for (const std::string &value : selectedValues)
    {
        views.emplace_back(value);
    }

    loglib::CompiledFilterExpression expression;
    expression.node = loglib::CompiledFilterExpression::Leaf{loglib::RowPredicate{
        std::in_place_type<loglib::EnumRowPredicate>, columnIndex, std::span<const std::string_view>(views), dictionary
    }};
    expression.referencedColumns.push_back(columnIndex);
    return expression;
}

} // namespace loglib_test
