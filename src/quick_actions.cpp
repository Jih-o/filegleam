#include "quick_actions.hpp"

#include "search.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cwctype>
#include <initializer_list>
#include <numbers>
#include <utility>

namespace palette {
namespace {

constexpr bool Digit(wchar_t ch) { return ch >= L'0' && ch <= L'9'; }

bool Space(wchar_t ch) { return std::iswspace(ch) || ch == L'\u00a0' || ch == L'\u202f'; }

std::wstring_view Trim(std::wstring_view text) {
    while (!text.empty() && Space(text.front())) text.remove_prefix(1);
    while (!text.empty() && Space(text.back())) text.remove_suffix(1);
    return text;
}

std::wstring Normalize(std::wstring_view input) {
    std::wstring normalized;
    normalized.reserve(input.size());
    for (wchar_t ch : input) {
        switch (ch) {
        case L'×': normalized += L'*'; break;
        case L'÷': normalized += L'/'; break;
        case L'−': normalized += L'-'; break;
        case L'²': normalized += L"^2"; break;
        case L'³': normalized += L"^3"; break;
        default:
            normalized += ch >= L'！' && ch <= L'～' ? static_cast<wchar_t>(ch - (L'！' - L'!')) : ch;
            break;
        }
    }
    return normalized;
}

class Calculator {
public:
    explicit Calculator(std::wstring_view expression) : rest_(expression) {}

    bool evaluate(double& value) {
        value = sum();
        return !invalid_ && Trim(rest_).empty();
    }

    bool has_operation() const { return has_operation_; }
    bool divided_by_zero() const { return divided_by_zero_; }

private:
    bool take(wchar_t symbol) {
        rest_ = Trim(rest_);
        if (rest_.empty() || rest_.front() != symbol) return false;
        rest_.remove_prefix(1);
        return true;
    }

    double sum() {
        double value = product();
        while (!invalid_) {
            const bool add = take(L'+');
            if (!add && !take(L'-')) break;
            has_operation_ = true;
            const double rhs = product();
            value = add ? value + rhs : value - rhs;
        }
        return value;
    }

    double product() {
        double value = unary();
        while (!invalid_) {
            const bool multiply = take(L'*');
            const bool divide = !multiply && take(L'/');
            if (!multiply && !divide) {
                const bool of = rest_.starts_with(L"of") || rest_.starts_with(L"OF") ||
                    rest_.starts_with(L"Of") || rest_.starts_with(L"oF");
                if (!of || !used_percent_) break;
                rest_.remove_prefix(2);
            }
            has_operation_ = true;
            const double rhs = unary();
            if (divide && rhs == 0.0) divided_by_zero_ = true;
            value = divide ? value / rhs : value * rhs;
        }
        return value;
    }

    double unary() {
        if (take(L'+')) return unary();
        if (take(L'-')) return -unary();
        if (take(L'√')) {
            has_operation_ = true;
            return std::sqrt(unary());
        }
        double value = primary();
        while (!invalid_ && take(L'%')) {
            has_operation_ = true;
            used_percent_ = true;
            value /= 100;
        }
        if (!invalid_ && take(L'^')) {
            has_operation_ = true;
            value = std::pow(value, unary());
        }
        return value;
    }

    double primary() {
        if (take(L'(')) {
            const auto value = sum();
            if (!take(L')')) invalid_ = true;
            return value;
        }
        if (auto number = ParseDecimal(rest_)) return *number;
        const auto end = std::find_if_not(rest_.begin(), rest_.end(), [](wchar_t ch) {
            return (ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z') || ch == L'π' || ch == L'Π';
        });
        const auto length = static_cast<std::size_t>(end - rest_.begin());
        const auto name = Fold(rest_.substr(0, length));
        rest_.remove_prefix(length);
        if (name == L"PI" || name == L"Π") return std::numbers::pi;
        if (name == L"E") return std::numbers::e;

        using Function = double (*)(double);
        static constexpr std::pair<std::wstring_view, Function> functions[] = {
            {L"SQRT", std::sqrt}, {L"ABS", std::fabs}, {L"SIN", std::sin}, {L"COS", std::cos},
            {L"TAN", std::tan}, {L"LN", std::log}, {L"LOG", std::log10}, {L"ROUND", std::round}
        };
        for (const auto& [label, function] : functions) {
            if (label == name && take(L'(')) {
                has_operation_ = true;
                const auto value = sum();
                if (!take(L')')) invalid_ = true;
                return function(value);
            }
        }
        invalid_ = true;
        return 0;
    }

    std::wstring_view rest_;
    bool invalid_ = false;
    bool has_operation_ = false;
    bool divided_by_zero_ = false;
    bool used_percent_ = false;
};

bool LooksLikeDate(std::wstring_view text) {
    if ((text.size() != 7 && text.size() != 10) ||
        (text[4] != L'-' && text[4] != L'/') ||
        !std::ranges::all_of(text.substr(0, 4), Digit) ||
        !std::ranges::all_of(text.substr(5, 2), Digit)) return false;
    const auto month = (text[5] - L'0') * 10 + text[6] - L'0';
    if (month < 1 || month > 12) return false;
    if (text.size() == 7) return true;
    if (text[7] != text[4] || !std::ranges::all_of(text.substr(8, 2), Digit)) return false;
    const auto day = (text[8] - L'0') * 10 + text[9] - L'0';
    return day >= 1 && day <= 31;
}

bool HasAlias(std::wstring_view word, std::wstring_view aliases) {
    while (!aliases.empty()) {
        const auto split = aliases.find(L'|');
        if (word == aliases.substr(0, split)) return true;
        if (split == std::wstring_view::npos) break;
        aliases.remove_prefix(split + 1);
    }
    return false;
}

std::wstring Compact(std::wstring_view text) {
    auto normalized = Fold(text);
    std::erase_if(normalized, Space);
    return normalized;
}

std::wstring_view Currency(std::wstring_view word) {
    static constexpr std::pair<std::wstring_view, std::wstring_view> aliases[] = {
        {L"KRW", L"원|원화|한국원|한국원화|₩|WON"},
        {L"USD", L"달러|미국달러|미달러|미화|$|US$|DOLLAR|DOLLARS"},
        {L"EUR", L"유로|유로화|€|EURO|EUROS"},
        {L"JPY", L"엔|엔화|일본엔|¥|YEN"},
        {L"CNY", L"위안|위안화|중국위안|인민폐|YUAN"},
        {L"GBP", L"파운드|영국파운드|파운드화|£|POUND|POUNDS"},
        {L"CAD", L"캐나다달러|C$"},
        {L"AUD", L"호주달러|오스트레일리아달러|A$"},
        {L"NZD", L"뉴질랜드달러"},
        {L"HKD", L"홍콩달러"},
        {L"SGD", L"싱가포르달러"},
        {L"THB", L"바트|태국바트"},
        {L"INR", L"루피|인도루피|₹"},
        {L"CHF", L"프랑|스위스프랑"},
        {L"MYR", L"링깃|말레이시아링깃"},
        {L"IDR", L"루피아|인도네시아루피아"},
        {L"PHP", L"필리핀페소"}
    };
    if (HasAlias(word, L"USD|JPY|CZK|DKK|GBP|HUF|PLN|RON|SEK|CHF|ISK|NOK|TRY|AUD|BRL|CAD|CNY|HKD|"
                       L"IDR|ILS|INR|KRW|MXN|MYR|NZD|PHP|SGD|THB|ZAR|EUR")) return word;
    for (const auto& [code, spellings] : aliases) {
        if (HasAlias(word, spellings)) return code;
    }
    return {};
}

enum class Dimension { Length, Mass, Temperature, Volume, Duration, Data, Speed };

struct Unit {
    Dimension dimension;
    std::wstring_view label;
    double scale;
    double offset;
    std::wstring_view default_target;
    std::wstring_view aliases;
};

constexpr Unit Units[] = {
    {Dimension::Length, L"mm", 0.001, 0, L"IN", L"MM|밀리미터|MILLIMETER|MILLIMETERS"},
    {Dimension::Length, L"cm", 0.01, 0, L"IN", L"CM|센티미터|CENTIMETER|CENTIMETERS"},
    {Dimension::Length, L"m", 1, 0, L"FT", L"M|미터|METER|METERS|METRE|METRES"},
    {Dimension::Length, L"km", 1000, 0, L"MI", L"KM|킬로미터|KILOMETER|KILOMETERS"},
    {Dimension::Length, L"in", 0.0254, 0, L"CM", L"IN|INCH|INCHES|인치"},
    {Dimension::Length, L"ft", 0.3048, 0, L"M", L"FT|FOOT|FEET|피트"},
    {Dimension::Length, L"yd", 0.9144, 0, L"M", L"YD|YARD|YARDS|야드"},
    {Dimension::Length, L"mi", 1609.344, 0, L"KM", L"MI|MILE|MILES|마일"},
    {Dimension::Mass, L"g", 0.001, 0, L"OZ", L"G|그램|GRAM|GRAMS"},
    {Dimension::Mass, L"kg", 1, 0, L"LB", L"KG|킬로그램|KILOGRAM|KILOGRAMS"},
    {Dimension::Mass, L"lb", 0.45359237, 0, L"KG", L"LB|LBS|POUND|POUNDS|파운드"},
    {Dimension::Mass, L"oz", 0.028349523125, 0, L"G", L"OZ|OUNCE|OUNCES|온스"},
    {Dimension::Mass, L"st", 6.35029318, 0, L"KG", L"ST|STONE|스톤"},
    {Dimension::Temperature, L"°C", 1, 0, L"F", L"C|°C|℃|CELSIUS|섭씨"},
    {Dimension::Temperature, L"°F", 5.0 / 9, -32 * (5.0 / 9), L"C", L"F|°F|℉|FAHRENHEIT|화씨"},
    {Dimension::Temperature, L"K", 1, -273.15, L"C", L"K|KELVIN|켈빈"},
    {Dimension::Volume, L"mL", 0.001, 0, L"L", L"ML|밀리리터|MILLILITER|MILLILITERS"},
    {Dimension::Volume, L"L", 1, 0, L"GAL", L"L|리터|LITER|LITERS|LITRE|LITRES"},
    {Dimension::Volume, L"US gal", 3.785411784, 0, L"L", L"GAL|USGAL|GALLON|GALLONS|갤런"},
    {Dimension::Duration, L"s", 1, 0, L"MIN", L"S|SEC|SECOND|SECONDS|초"},
    {Dimension::Duration, L"min", 60, 0, L"S", L"MIN|MINUTE|MINUTES|분"},
    {Dimension::Duration, L"h", 3600, 0, L"MIN", L"H|HR|HOUR|HOURS|시간"},
    {Dimension::Duration, L"d", 86400, 0, L"H", L"D|DAY|DAYS|일"},
    {Dimension::Data, L"B", 1, 0, L"KB", L"B|BYTE|BYTES|바이트"},
    {Dimension::Data, L"KB", 1000, 0, L"B", L"KB|킬로바이트"},
    {Dimension::Data, L"MB", 1000000, 0, L"KB", L"MB|메가바이트"},
    {Dimension::Data, L"GB", 1000000000, 0, L"MB", L"GB|기가바이트"},
    {Dimension::Data, L"TB", 1000000000000, 0, L"GB", L"TB|테라바이트"},
    {Dimension::Data, L"KiB", 1024, 0, L"B", L"KIB"},
    {Dimension::Data, L"MiB", 1048576, 0, L"KIB", L"MIB"},
    {Dimension::Data, L"GiB", 1073741824, 0, L"MIB", L"GIB"},
    {Dimension::Data, L"TiB", 1099511627776, 0, L"GIB", L"TIB"},
    {Dimension::Speed, L"m/s", 1, 0, L"KM/H", L"M/S|MPS"},
    {Dimension::Speed, L"km/h", 1.0 / 3.6, 0, L"MPH", L"KM/H|KPH|KMH"},
    {Dimension::Speed, L"mph", 0.44704, 0, L"KM/H", L"MPH"}
};

const Unit* FindUnit(std::wstring_view word) {
    for (const auto& unit : Units) {
        if (HasAlias(word, unit.aliases)) return &unit;
    }
    return nullptr;
}

std::wstring_view StripParticle(std::wstring_view input, std::initializer_list<std::wstring_view> particles) {
    for (const auto particle : particles) {
        if (input.size() > particle.size() && input.ends_with(particle)) return input.substr(0, input.size() - particle.size());
    }
    return input;
}

template <typename Lookup>
auto FindTarget(std::wstring_view target, Lookup lookup) {
    target = StripParticle(target, {L"으로", L"로"});
    if (auto exact = lookup(target); exact != decltype(exact){}) return exact;
    for (std::wstring_view connector : {L"->", L"→", L"TO", L"IN", L"에서"}) {
        if (target.starts_with(connector)) return lookup(target.substr(connector.size()));
    }
    return decltype(lookup(target)){};
}

QuickAnswer ConvertUnit(double amount, const Unit& source, const Unit& target) {
    const double converted = (std::fma(amount, source.scale, source.offset) - target.offset) / target.scale;
    if (!std::isfinite(converted)) {
        return {QuickKind::Measure, QuickState::Error, L"변환 범위를 벗어났습니다", L"", L""};
    }
    const auto value = FormatValue(converted) + L" " + std::wstring(target.label);
    const auto detail = FormatValue(amount) + L" " + std::wstring(source.label) + L" → " + std::wstring(target.label);
    return {QuickKind::Measure, QuickState::Ready, value, detail, value};
}

std::optional<QuickAction> Conversion(std::wstring_view text) {
    const bool negative = text.starts_with(L"-");
    if (negative || text.starts_with(L"+")) text = Trim(text.substr(1));
    if (text.empty()) return std::nullopt;

    std::wstring_view currency_prefix;
    if (std::wstring_view(L"$€¥£₩₹").find(text.front()) != std::wstring_view::npos) {
        currency_prefix = Currency(text.substr(0, 1));
        text = Trim(text.substr(1));
    }
    auto amount = ParseDecimal(text);
    if (!amount) return std::nullopt;
    if (negative) *amount = -*amount;
    const auto suffix = Compact(text);
    std::wstring_view tail = suffix;
    double money_amount = *amount;
    const bool has_scale = !tail.empty() && std::wstring_view(L"천만억").find(tail.front()) != std::wstring_view::npos;
    if (has_scale) {
        money_amount *= tail.front() == L'천' ? 1000 : tail.front() == L'만' ? 10000 : 100000000;
        if (!std::isfinite(money_amount)) return std::nullopt;
        tail.remove_prefix(1);
    }
    if (!currency_prefix.empty()) {
        const auto target = tail.empty() ? (currency_prefix == L"KRW" ? L"USD" : L"KRW") : FindTarget(tail, Currency);
        if (!target.empty()) return MoneyConversion{money_amount, std::wstring(currency_prefix), std::wstring(target)};
        return std::nullopt;
    }

    for (std::size_t split = tail.size(); split > 0; --split) {
        const auto name = StripParticle(tail.substr(0, split), {L"에서", L"를", L"을"});
        const auto target_name = tail.substr(split);
        if (const auto code = Currency(name); !code.empty()) {
            const auto target = target_name.empty() ? (code == L"KRW" ? L"USD" : L"KRW") : FindTarget(target_name, Currency);
            if (!target.empty()) return MoneyConversion{money_amount, std::wstring(code), std::wstring(target)};
        }
        if (!has_scale) {
            if (const auto* unit = FindUnit(name)) {
                const auto* target = target_name.empty() ? FindUnit(unit->default_target) : FindTarget(target_name, FindUnit);
                if (target && target->dimension == unit->dimension) return ConvertUnit(*amount, *unit, *target);
            }
        }
    }
    return std::nullopt;
}

} // namespace

std::optional<double> ParseDecimal(std::wstring_view& text) {
    std::size_t size = 0;
    while (size < text.size() && Digit(text[size])) ++size;
    bool has_digits = size > 0;
    if (size && size <= 3) {
        while (size + 3 < text.size() && text[size] == L',' &&
            std::ranges::all_of(text.substr(size + 1, 3), Digit) &&
            (size + 4 == text.size() || !Digit(text[size + 4]))) size += 4;
    }
    if (size < text.size() && text[size] == L'.') {
        ++size;
        while (size < text.size() && Digit(text[size])) {
            ++size;
            has_digits = true;
        }
    }
    if (!has_digits) return std::nullopt;
    if (size < text.size() && (text[size] == L'e' || text[size] == L'E')) {
        auto end = size + 1;
        if (end < text.size() && (text[end] == L'+' || text[end] == L'-')) ++end;
        const auto start = end;
        while (end < text.size() && Digit(text[end])) ++end;
        if (end > start) size = end;
    }
    std::array<char, QuickActionLimit + 1> ascii;
    if (size >= ascii.size()) return std::nullopt;
    std::size_t written = 0;
    for (const auto ch : text.substr(0, size)) {
        if (ch != L',') ascii[written++] = static_cast<char>(ch);
    }
    double result;
    const auto conversion = std::from_chars(ascii.data(), ascii.data() + written, result);
    if (conversion.ec != std::errc{} || conversion.ptr != ascii.data() + written) return std::nullopt;
    text.remove_prefix(size);
    return result;
}

std::wstring FormatValue(double value, bool grouped, int max_decimals) {
    if (value == 0.0) value = 0.0;
    std::array<char, 128> ascii;
    const auto magnitude = std::abs(value);
    const bool scientific = magnitude >= 1e15 || (magnitude > 0 && magnitude < 1e-8 && max_decimals > 2);
    const int decimal_places = magnitude < 1.0 ? max_decimals :
        std::clamp(11 - static_cast<int>(std::log10(magnitude)), 0, max_decimals);
    const auto formatted = std::to_chars(ascii.data(), ascii.data() + ascii.size(), value,
        scientific ? std::chars_format::general : std::chars_format::fixed, scientific ? 12 : decimal_places);
    if (formatted.ec != std::errc{}) return L"";
    std::wstring result(ascii.data(), formatted.ptr);
    if (scientific) return result;

    if (const auto fraction = result.find(L'.'); fraction != std::wstring::npos) {
        while (result.back() == L'0') result.pop_back();
        if (result.back() == L'.') result.pop_back();
    }
    if (result == L"-0") return L"0";
    if (grouped) {
        const auto point = result.find(L'.');
        auto index = static_cast<int>(point == std::wstring::npos ? result.size() : point) - 3;
        const int sign = result.starts_with(L"-") ? 1 : 0;
        while (index > sign) {
            result.insert(static_cast<std::size_t>(index), 1, L',');
            index -= 3;
        }
    }
    return result;
}

std::optional<QuickAction> ParseQuickAction(std::wstring_view query) {
    query = Trim(query);
    if (query.empty() || query.size() > QuickActionLimit) return std::nullopt;
    const auto normalized = Normalize(query);
    std::wstring_view expression = normalized;
    const bool force_calculation = expression.starts_with(L"=");
    const bool explicit_calculation = force_calculation || expression.ends_with(L"=");
    if (force_calculation) expression = Trim(expression.substr(1));
    if (expression.ends_with(L"=")) expression = Trim(expression.substr(0, expression.size() - 1));
    if (!force_calculation) {
        if (expression == L"환율") return MoneyConversion{1, L"USD", L"KRW"};
        if (expression.ends_with(L"환율")) {
            const auto amount = Trim(expression.substr(0, expression.size() - 2));
            if (auto converted = Conversion(amount); converted && std::holds_alternative<MoneyConversion>(*converted)) return converted;
            if (const auto code = Currency(Compact(amount)); !code.empty()) {
                return MoneyConversion{1, std::wstring(code), code == L"KRW" ? L"USD" : L"KRW"};
            }
        }
        if (auto converted = Conversion(expression)) return converted;
        if (!explicit_calculation && LooksLikeDate(expression)) return std::nullopt;
    }

    std::wstring korean_percentage;
    if (const auto possessive = expression.find(L'의'); possessive != std::wstring_view::npos && expression.ends_with(L'%')) {
        korean_percentage = L"(" + std::wstring(expression.substr(0, possessive)) + L")*(" +
            std::wstring(expression.substr(possessive + 1)) + L")";
        expression = korean_percentage;
    }

    Calculator parser(expression);
    double result;
    if (!parser.evaluate(result)) {
        if (!explicit_calculation) return std::nullopt;
        return QuickAnswer{QuickKind::Calculation, QuickState::Error,
            expression.empty() ? L"계산식을 입력하세요" : L"계산식을 확인하세요", L"", L""};
    }
    if (!explicit_calculation && !parser.has_operation()) return std::nullopt;
    if (!std::isfinite(result) || parser.divided_by_zero()) {
        return QuickAnswer{QuickKind::Calculation, QuickState::Error,
            parser.divided_by_zero() ? L"0으로 나눌 수 없습니다" : L"계산 가능한 범위를 벗어났습니다", L"", L""};
    }
    return QuickAnswer{QuickKind::Calculation, QuickState::Ready, FormatValue(result), L"", FormatValue(result, false)};
}

} // namespace palette
