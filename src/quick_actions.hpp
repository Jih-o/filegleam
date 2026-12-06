#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <variant>

namespace palette {

enum class QuickKind { Calculation, Measure, Currency };
enum class QuickState { Ready, Loading, Error };

struct QuickAnswer {
    QuickKind kind;
    QuickState state;
    std::wstring value;
    std::wstring detail;
    std::wstring clipboard;

    bool operator==(const QuickAnswer&) const = default;
};

struct MoneyConversion {
    double amount;
    std::wstring from;
    std::wstring to;
};

using QuickAction = std::variant<QuickAnswer, MoneyConversion>;

std::optional<QuickAction> ParseQuickAction(std::wstring_view query);
std::optional<double> ParseDecimal(std::wstring_view& text);
std::wstring FormatValue(double value, bool grouped = true, int max_decimals = 10);

} // namespace palette
