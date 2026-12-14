///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "CalibrationCodes.hpp"

#include "CalibrationRows.hpp"
#include "CalibrationSchedule.hpp"
#include "luminary/config/catalog/PrintConfig.hpp"
#include "luminary/core/I18N.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"

#include <boost/format.hpp>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <iterator>
#include <string_view>
#include <iomanip>
#include <locale>
#include <optional>
#include <sstream>

namespace Luminary
{

namespace
{

bool token_byte(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' ||
           c == '%' || c == '+' || c == '-';
}

// Marks the place of a setting a sentence names as a link while the sentence is filled, followed by the setting's
// number among those the sentence names. No setting's name, cause's argument or translation holds a control character.
constexpr char NAMED_MARK = '\x1f';

// The filament's first layer nozzle temperature, which a warning of the temperature tower's first layer links
constexpr const char *FIRST_LAYER_TEMPERATURE_KEY = "first_layer_temperature";

// One sentence made from one cause. Notes when the sentence asks for an argument the cause does not carry, or when its
// format is left with a placeholder no argument fills (a translation with a placeholder too many). An argument the
// sentence does not show is not noted: a cause may carry more than its sentence shows.
class Filling
{
public:
    explicit Filling(const std::vector<std::string> &args) : m_args(args) {}

    // A setting the sentence names as a link: the mark that stands in for its name until the sentence is finished
    std::string named(const std::string &key, const std::string &name)
    {
        const size_t number = m_named.size();
        m_named.push_back({key, name});
        return std::string{NAMED_MARK, char('0' + number)};
    }

    // The sentence with each mark replaced by its setting's name, and where each name stands in spans, in the order
    // the names stand. A setting whose mark a translation lost is still named: after the text and a space.
    std::string finished(const std::string &sentence, std::vector<CalibrationNamedSetting> &spans) const
    {
        std::string text;
        std::vector<bool> placed(m_named.size(), false);
        size_t from = 0;
        for (size_t mark = sentence.find(NAMED_MARK); mark != std::string::npos; mark = sentence.find(NAMED_MARK, from))
        {
            text += sentence.substr(from, mark - from);
            from = std::min(mark + 2, sentence.size());
            const size_t number = mark + 1 < sentence.size() ? size_t(sentence[mark + 1] - '0') : m_named.size();
            if (number >= m_named.size())
                continue;
            spans.push_back({m_named[number].first, text.size(), m_named[number].second.size()});
            text += m_named[number].second;
            placed[number] = true;
        }
        text += sentence.substr(from);
        for (size_t number = 0; number < m_named.size(); ++number)
            if (!placed[number])
            {
                text += ' ';
                spans.push_back({m_named[number].first, text.size(), m_named[number].second.size()});
                text += m_named[number].second;
            }
        return text;
    }

    // The cause's argument at index i; empty, and noted, where the cause carries none
    std::string arg(size_t i)
    {
        if (i < m_args.size())
            return m_args[i];
        m_short = true;
        return std::string();
    }

    // The arguments put into the sentence in one pass: a placeholder inside an argument is never read. Never throws:
    // a placeholder no argument fills stays empty and is noted, and an argument past the last placeholder is ignored.
    std::string put_in(const std::string &sentence, std::initializer_list<std::string> args)
    {
        boost::format message;
        message.exceptions(boost::io::no_error_bits);
        message.parse(sentence);
        for (const std::string &value : args)
            message % value;
        if (message.remaining_args() > 0)
            m_short = true;
        return message.str();
    }

    bool short_of_arguments() const { return m_short; }

private:
    const std::vector<std::string> &m_args;
    bool m_short = false;
    std::vector<std::pair<std::string, std::string>> m_named; // each named setting's key and its name, in order
};

// A number token read in the C locale; nothing for a text that is not one number
std::optional<double> number_of(const std::string &token)
{
    std::istringstream in(token);
    in.imbue(std::locale::classic());
    double value = 0.;
    in >> value;
    if (in.fail() || !in.eof())
        return std::nullopt;
    return value;
}

// Reads a count token: a whole number from 0 to 4294967295 in one to ten decimal digits. Any other text has no count.
std::optional<unsigned int> count_of(const std::string &token)
{
    if (token.empty() || token.size() > 10)
        return std::nullopt;
    unsigned long long count = 0;
    for (const char c : token)
    {
        if (c < '0' || c > '9')
            return std::nullopt;
        count = count * 10 + static_cast<unsigned long long>(c - '0');
    }
    if (count > 4294967295ULL)
        return std::nullopt;
    return static_cast<unsigned int>(count);
}

std::string one_decimal(double value)
{
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::fixed << std::setprecision(1) << value;
    return out.str();
}

// The fastest band's flow, rounded up with the tolerance to one decimal, so that it never reads as the limit it
// crosses
std::string fastest_flow_shown(const std::string &token)
{
    const std::optional<double> flow = number_of(token);
    if (!flow)
        return token;
    return one_decimal(std::ceil((*flow - CAL_FLOW_TOLERANCE_MM3_S) * 10.) / 10.);
}

// The slowest band's flow, rounded down with the tolerance to one decimal; its token where that would read 0.0
std::string slowest_flow_shown(const std::string &token)
{
    const std::optional<double> flow = number_of(token);
    if (!flow)
        return token;
    const double shown = std::floor((*flow + CAL_FLOW_TOLERANCE_MM3_S) * 10.) / 10.;
    if (shown <= 0.)
        return token;
    return one_decimal(shown);
}

// Rounds the two speeds of one sentence to one decimal, and leaves a token that is not a number as it is. If the two
// would then read the same, both are returned as their original tokens.
std::pair<std::string, std::string> speeds_shown(const std::string &first, const std::string &second)
{
    const auto shown = [](const std::string &token)
    {
        const std::optional<double> speed = number_of(token);
        return speed ? one_decimal(std::round(*speed * 10.) / 10.) : token;
    };
    std::pair<std::string, std::string> both{shown(first), shown(second)};
    if (both.first == both.second)
        return {first, second};
    return both;
}

// A speed or an acceleration rounded to one decimal, with no trailing zero (200 reads 200 and 307.073 reads 307.1). A
// token that is not a number is shown as it is.
std::string rate_shown(const std::string &token)
{
    const std::optional<double> rate = number_of(token);
    if (!rate || !std::isfinite(*rate))
        return token;
    std::string text = one_decimal(std::round(*rate * 10.) / 10.);
    if (text.size() > 2 && text.compare(text.size() - 2, 2, ".0") == 0)
        text.erase(text.size() - 2);
    return text;
}

// Rounds the two speeds or accelerations of one sentence as rate_shown does. If the two would then read the same, both
// are returned as their original tokens.
std::pair<std::string, std::string> rates_shown(const std::string &first, const std::string &second)
{
    std::pair<std::string, std::string> both{rate_shown(first), rate_shown(second)};
    if (both.first == both.second)
        return {first, second};
    return both;
}

// mm: a size less than 0.000001 above a tenth reads as that tenth. The cut is a little under 0.000001, so that the
// double read from a six-decimal token such as 100.000001 still rounds up, whichever way it was rounded in binary.
constexpr double SIZE_IGNORED_ABOVE_TENTH_MM = 0.99e-6;

// A size as a sentence shows it: in mm with one decimal at most, rounded up, with no trailing zero (62.914159 reads 63
// and 190.15 reads 190.2). It is rounded up so that a test 180.04 mm wide never reads as 180 mm on a bed of 180 mm. A
// token that is not a number is shown as it is.
std::string size_shown(const std::string &token)
{
    const std::optional<double> size = number_of(token);
    if (!size || !std::isfinite(*size))
        return token;
    std::string text = one_decimal(std::ceil((*size - SIZE_IGNORED_ABOVE_TENTH_MM) * 10.) / 10.);
    if (text.size() > 2 && text.compare(text.size() - 2, 2, ".0") == 0)
        text.erase(text.size() - 2);
    return text;
}

// mm/s: a speed less than 0.000001 under a tenth reads as that tenth, since a band is above a speed only from 0.000001
// mm/s. The cut is a little under 0.000001 for the same reason as the size's.
constexpr double SPEED_IGNORED_UNDER_TENTH = 0.99e-6;

// A speed that a band is set faster than, as a sentence shows it: in mm/s with one decimal at most, rounded down, with
// no trailing zero (324.96 reads 324.9 and 325 reads 325). It is rounded down so that it never reads as the speed of the
// band the sentence names. A token that is not a number is shown as it is.
std::string speed_under_shown(const std::string &token)
{
    const std::optional<double> speed = number_of(token);
    if (!speed || !std::isfinite(*speed))
        return token;
    std::string text = one_decimal(std::floor((*speed + SPEED_IGNORED_UNDER_TENTH) * 10.) / 10.);
    if (text.size() > 2 && text.compare(text.size() - 2, 2, ".0") == 0)
        text.erase(text.size() - 2);
    return text;
}

// A speed that a band is set faster than, as a retraction test's sentence shows it: in whole mm/s, rounded down, so that
// it never reads as the speed of the band the sentence names. A speed less than 0.000001 under a whole number reads as
// that number. A token that is not a number is shown as it is.
std::string whole_speed_under_shown(const std::string &token)
{
    const std::optional<double> speed = number_of(token);
    if (!speed || !std::isfinite(*speed))
        return token;
    return calibration_number_token(std::floor(*speed + SPEED_IGNORED_UNDER_TENTH));
}

// A band's number as an ordinal, such as 2nd, by the English rules: 11, 12 and 13 take th, and any other number takes
// st, nd or rd where it ends in 1, 2 or 3, else th. A language writes each of the four forms its own way.
std::string band_ordinal(unsigned int number, Filling &fill)
{
    const std::string text = std::to_string(number);
    const unsigned int last_two = number % 100;
    if (last_two < 11 || last_two > 13)
    {
        if (number % 10 == 1)
            // TRN: An ordinal number, such as 1st or 21st; %1% is the number. Write it as your language writes them.
            return fill.put_in(_u8L("%1%st"), {text});
        if (number % 10 == 2)
            // TRN: An ordinal number, such as 2nd or 22nd; %1% is the number. Write it as your language writes them.
            return fill.put_in(_u8L("%1%nd"), {text});
        if (number % 10 == 3)
            // TRN: An ordinal number, such as 3rd or 23rd; %1% is the number. Write it as your language writes them.
            return fill.put_in(_u8L("%1%rd"), {text});
    }
    // TRN: An ordinal number, such as 4th, 11th or 12th; %1% is the number. Write it as your language writes them.
    return fill.put_in(_u8L("%1%th"), {text});
}

// mm/s: a speed less than 0.000001 above a tenth reads as that tenth, the cut a little under 0.000001 as the size's
constexpr double SPEED_IGNORED_ABOVE_TENTH = 0.99e-6;

// A band's speed above the printer's maximum, as a sentence shows it: in mm/s with one decimal at most, rounded up,
// with no trailing zero, so that it never reads as the maximum it is above. A token that is not a number is shown as
// it is.
std::string speed_over_shown(const std::string &token)
{
    const std::optional<double> speed = number_of(token);
    if (!speed || !std::isfinite(*speed))
        return token;
    std::string text = one_decimal(std::ceil((*speed - SPEED_IGNORED_ABOVE_TENTH) * 10.) / 10.);
    if (text.size() > 2 && text.compare(text.size() - 2, 2, ".0") == 0)
        text.erase(text.size() - 2);
    return text;
}

// mm3/s: a flow less than 0.000001 under a tenth reads as that tenth. The cut is a little under 0.000001 for the same
// reason as the size's.
constexpr double FLOW_IGNORED_UNDER_TENTH = 0.99e-6;

// The highest flow a band can print at a printer's maximum speed, as a sentence shows it: in mm3/s with one decimal,
// rounded down, so that it never reads above what that maximum allows. A token that is not a number, or one that
// would read 0.0, is shown as it is.
std::string flow_under_shown(const std::string &token)
{
    const std::optional<double> flow = number_of(token);
    if (!flow || !std::isfinite(*flow))
        return token;
    const double shown = std::floor((*flow + FLOW_IGNORED_UNDER_TENTH) * 10.) / 10.;
    if (shown <= 0.)
        return token;
    return one_decimal(shown);
}

// The bound of a flow test's band, as a sentence shows it: in mm3/s with one decimal at most, rounded toward the
// inside of the bounds, so that a band a hair outside never reads as inside them: a maximum down and a minimum up. A
// bound less than 0.000001 from a tenth reads as that tenth. A token that is not a number is shown as it is.
std::string flow_bound_shown(const std::string &token, bool least)
{
    const std::optional<double> bound = number_of(token);
    if (!bound || !std::isfinite(*bound))
        return token;
    // Adding 0 makes a bound that rounds to zero read with no sign
    const double tenths = (least ? std::ceil((*bound - FLOW_IGNORED_UNDER_TENTH) * 10.)
                                 : std::floor((*bound + FLOW_IGNORED_UNDER_TENTH) * 10.)) +
                          0.;
    std::string text = one_decimal(tenths / 10.);
    if (text.size() > 2 && text.compare(text.size() - 2, 2, ".0") == 0)
        text.erase(text.size() - 2);
    return text;
}

// True where a cause of a test that assumes its acceleration names the field where the printer's limit is entered. The
// cause carries an underscore where the printer has no such field.
bool names_field(const std::string &field)
{
    return !field.empty() && field != "_";
}

// The angle a cause of a turned test carries at that index, shown as it is carried; none where the cause carries no
// angle there, or an empty one, or one that reads as 0, which is no turn
std::optional<std::string> turned_angle(const std::vector<std::string> &args, size_t index)
{
    if (index >= args.size() || args[index].empty())
        return std::nullopt;
    const std::optional<double> angle = number_of(args[index]);
    if (angle && *angle == 0.)
        return std::nullopt;
    return args[index];
}

// How the arguments of a cause are shown: a setting by its translated label, a parameter by its label
class Shown
{
public:
    Shown(const CalibrationRecipe *recipe, const std::string &language) : m_recipe(recipe), m_language(language) {}

    std::string setting(const std::string &key) const
    {
        const ConfigOptionDef *def = print_config_def.get(key);
        if (def == nullptr)
            return key;
        const std::string &label = def->full_label.empty() ? def->label : def->full_label;
        return label.empty() ? key : I18N::translate(label);
    }

    std::string parameter(const std::string &id) const
    {
        // The two fields a speed sweep generates, and Rotation, which every test has, carry the application's own labels
        if (id == "flow_limit")
            return _u8L("Max flow");
        if (id == "flow_floor")
            return _u8L("Min flow");
        if (id == "rotation")
            return _u8L("Rotation");
        if (m_recipe == nullptr)
            return id;
        for (const CalibrationParam &param : m_recipe->params)
            if (param.id == id)
            {
                if (!param.label.empty())
                    return m_recipe->translated(param.label, m_language);
                if (!param.bind.empty())
                    return setting(param.bind);
                return id;
            }
        return id;
    }

    // A number of the swept values followed by the unit the recipe shows them in; the number alone where the recipe
    // gives no unit
    std::string swept_number(const std::string &number) const
    {
        if (m_recipe == nullptr || !m_recipe->sweep.display || m_recipe->sweep.display->unit.empty())
            return number;
        return number + " " + m_recipe->translated(m_recipe->sweep.display->unit, m_language);
    }

    // A firmware by its name in the printer settings' list of G-code flavors; the token itself where the list has
    // no such firmware
    std::string firmware(const std::string &token) const
    {
        const ConfigOptionDef *def = print_config_def.get("gcode_flavor");
        if (def == nullptr || !def->enum_def)
            return token;
        const std::optional<int> index = def->enum_def->value_to_index(token);
        return index ? I18N::translate(def->enum_def->label(*index)) : token;
    }

private:
    const CalibrationRecipe *m_recipe;
    const std::string &m_language;
};

// A build of the firmware as an option of Firmware cornering; empty for a build the window has no words for
std::string build_option(const std::string &build)
{
    if (build == "junction_deviation")
        // TRN: An option of the field Firmware cornering: the printer's firmware was built with junction deviation.
        return _u8L("Junction deviation");
    if (build == "classic_jerk")
        // TRN: An option of the field Firmware cornering: the printer's firmware was built with classic jerk.
        return _u8L("Classic jerk");
    return std::string();
}

// The sentence of value_out_of_bounds, chosen by the kind of value, its name and the side of the bound it crossed;
// nothing for a cause that has no sentence. The first five arguments are read through fill, so that a cause short of
// them is counted. A sweep by cell carries the action it varies and the pattern it prints after the bound, a flow
// test's band carries flow, and a copy carries the key of the setting it varies: a cause without them, or with an
// action, a pattern or a key that no sentence describes, has no sentence. A sweep by cell has no base, so a base of
// cells has no sentence either. Only a cell has a sentence for the side step.
std::optional<std::string> out_of_bounds(const std::vector<std::string> &args, const Shown &shown, Filling &fill)
{
    const auto put_in = [&fill](const std::string &sentence, std::initializer_list<std::string> values)
    {
        return fill.put_in(sentence, values);
    };
    const std::string kind = fill.arg(0);
    const std::string name = fill.arg(1);
    const std::string value = fill.arg(2);
    const std::string side = fill.arg(3);
    const std::string bound = fill.arg(4);
    const bool least = side == "min";

    if (kind == "cell" || ((kind == "count" || kind == "base") && name == "cell"))
    {
        if (args.size() < 7 || (args[6] != "pa_lines" && args[6] != "pa_pattern"))
            return std::nullopt;
        // The lines test prints lines, and the corners test prints groups of corners
        const bool lines = args[6] == "pa_lines";
        // A count reads the same whatever the sweep varies
        if (kind == "count")
        {
            if (side == "step")
                return std::nullopt;
            if (lines)
                return put_in(least ? _u8L("This test would have %1% lines, which is fewer than the minimum of %2%.")
                                    : _u8L("This test would have %1% lines, which is more than the maximum of %2%."),
                              {value, bound});
            return put_in(least ? _u8L("This test would have %1% groups, which is fewer than the minimum of %2%.")
                                : _u8L("This test would have %1% groups, which is more than the maximum of %2%."),
                          {value, bound});
        }
        // The sentences of a value say pressure advance, the one action a sweep by cell varies. A sweep by cell has no
        // base, so only a cell's value has a sentence.
        if (args[5] != "pressure_advance" || kind != "cell")
            return std::nullopt;
        if (side == "step")
            return put_in(lines ? _u8L("Line %1% would have a pressure advance of %2%, but the G-code can only "
                                       "set it in steps of %3%.")
                                : _u8L("Group %1% would have a pressure advance of %2%, but the G-code can only "
                                       "set it in steps of %3%."),
                          {name, value, bound});
        if (lines)
            return put_in(least ? _u8L("Line %1% would have a pressure advance of %2%, which is below the "
                                       "minimum of %3%.")
                                : _u8L("Line %1% would have a pressure advance of %2%, which is above the "
                                       "maximum of %3%."),
                          {name, value, bound});
        return put_in(least ? _u8L("Group %1% would have a pressure advance of %2%, which is below the minimum "
                                   "of %3%.")
                            : _u8L("Group %1% would have a pressure advance of %2%, which is above the maximum "
                                   "of %3%."),
                      {name, value, bound});
    }
    // A band of the pressure advance swept by height carries the action after the bound
    if (kind == "band" && args.size() > 5 && args[5] == "pressure_advance")
    {
        if (side == "step")
            return put_in(_u8L("Band %1% would have a pressure advance of %2%, but the G-code can only set it in steps "
                               "of %3%."),
                          {name, value, bound});
        if (!least)
            return put_in(_u8L("Band %1% would have a pressure advance of %2%, which is above the maximum of %3%."),
                          {name, value, bound});
    }
    // A band of any other action off the steps its command can write. Its value and the step are numbers of the sweep,
    // each shown with the sweep's unit.
    if (kind == "band" && side == "step")
        // TRN: %1% is a band's number. %2% is the value the band would have and %3% the step the G-code can set it in,
        // each a number with its unit, such as 1.25 mm/s and 0.1 mm/s. First band and Step per band are the labels of
        // two fields of the calibration test's window: use the same translations.
        return put_in(_u8L("Band %1% would be %2%, but the G-code can only set it in steps of %3%. Set First band and "
                           "Step per band in steps of %3%."),
                      {name, shown.swept_number(value), shown.swept_number(bound)});
    if (side == "step")
        return std::nullopt;
    if (kind == "band")
    {
        // A flow test's band carries flow after its bound, which is shown rounded toward the inside of the bounds
        const bool flow = args.size() > 5 && args[5] == "flow";
        return put_in(least ? _u8L("Band %1% would be %2%, which is below the minimum of %3%.")
                            : _u8L("Band %1% would be %2%, which is above the maximum of %3%."),
                      {name, value, flow ? flow_bound_shown(bound, least) : bound});
    }
    if (kind == "copy")
    {
        // A copy's value is shown with the label of the setting it varies
        const ConfigOptionDef *def = args.size() > 5 ? print_config_def.get(args[5]) : nullptr;
        if (def == nullptr || (def->label.empty() && def->full_label.empty()))
            return std::nullopt;
        if (least)
            // TRN: %1% is an object's number, %2% a setting's label (Bridge flow ratio), %3% its value, %4% the limit.
            return put_in(_u8L("Object %1% would have a %2% of %3%, which is below the minimum of %4%."),
                          {name, shown.setting(args[5]), value, bound});
        // TRN: %1% is an object's number, %2% a setting's label (Bridge flow ratio), %3% its value, %4% the limit.
        return put_in(_u8L("Object %1% would have a %2% of %3%, which is above the maximum of %4%."),
                      {name, shown.setting(args[5]), value, bound});
    }
    if (kind == "count")
    {
        if (name == "copy")
            return put_in(least ? _u8L("This test would have %1% objects, which is fewer than the minimum of %2%.")
                                : _u8L("This test would have %1% objects, which is more than the maximum of %2%."),
                          {value, bound});
        return put_in(least ? _u8L("This test would have %1% bands, which is fewer than the minimum of %2%.")
                            : _u8L("This test would have %1% bands, which is more than the maximum of %2%."),
                      {value, bound});
    }
    if (kind == "base")
    {
        // A base of copies has no sentence
        if (name == "copy")
            return std::nullopt;
        return put_in(least ? _u8L("The value under the bands would be %1%, which is below the minimum of %2%.")
                            : _u8L("The value under the bands would be %1%, which is above the maximum of %2%."),
                      {value, bound});
    }
    // An override is named by its setting's label. A setting of the presets that refuses the test is named by its label
    // as a link, so that the user can change it there.
    std::string named;
    if (kind == "setting")
        named = print_config_def.get(name) == nullptr ? shown.setting(name) : fill.named(name, shown.setting(name));
    else
        named = kind == "override" ? shown.setting(name) : shown.parameter(name);
    return put_in(least ? _u8L("%1% is set to %2%, which is below the minimum of %3%.")
                        : _u8L("%1% is set to %2%, which is above the maximum of %3%."),
                  {named, value, bound});
}

// True for an action whose command the table writes from its lines on any flavour
bool written_from_lines(std::string_view action)
{
    const std::vector<CalibrationCommandRow> &rows = calibration_command_rows();
    return std::any_of(rows.begin(), rows.end(), [action](const CalibrationCommandRow &row)
                       { return row.action == action && row.writer == CalibrationCommandWriter::Lines; });
}

// True for what a refusal of the check after slicing carries second in a test that sets a retraction by band: the state
// the test sweeps, or the number of a retraction that was off
bool is_state_token(std::string_view token)
{
    if (token == "deretraction_speed" || token == "deretraction_extra")
        return true;
    const std::vector<CalibrationStateRow> &rows = calibration_states();
    return std::any_of(rows.begin(), rows.end(), [token](const CalibrationStateRow &row) { return token == row.name; });
}

// The sentence for each code of the closed list; nothing for a code that is not on the list
std::optional<std::string> sentence_of(const CalibrationCause &cause, const Shown &shown, Filling &fill)
{
    const std::string &code = cause.code;
    const auto a = [&fill](size_t i)
    {
        return fill.arg(i);
    };
    const auto put_in = [&fill](const std::string &sentence, std::initializer_list<std::string> args)
    {
        return fill.put_in(sentence, args);
    };
    namespace C = CalibrationCode;

    // The file is refused
    if (code == C::not_a_calibration)
        return _u8L("This is not a calibration file, or it is damaged.");
    if (code == C::recipe_part_duplicate)
        return _u8L("The file has more than one calibration test packed inside it.");
    if (code == C::archive_too_many_entries)
        return put_in(_u8L("The file has %1% files packed inside it, which is more than the maximum of %2%."),
                      {a(0), a(1)});
    if (code == C::file_too_large)
        return put_in(_u8L("The file is %1% MB, which is larger than the maximum of %2% MB."), {a(0), a(1)});
    if (code == C::part_too_large)
        // TRN: %1% is the name of a file packed inside the calibration file, %2% a size in kilobytes.
        return put_in(_u8L("%1%, packed inside the file, is larger than the maximum of %2% KB."), {a(0), a(1)});
    if (code == C::recipe_malformed)
        return put_in(_u8L("The file cannot be read (%1%: %2%)."), {a(0), a(1)});
    if (code == C::unknown_field)
        return put_in(_u8L("The file has a field named %1%, which this version of preFlight does not recognize."),
                      {a(0)});
    if (code == C::unknown_name)
        return put_in(_u8L("%2% is not a valid value for %1%."), {a(0), a(1)});
    if (code == C::schema_not_supported)
        return put_in(_u8L("The file uses format %1%, which this version of preFlight cannot read."), {a(0)});
    // The cause's argument, the test's id, is for the console and is not shown
    if (code == C::test_not_included)
        return _u8L("This calibration test is not supported in this version of preFlight.");
    if (code == C::version_not_supported)
        // TRN: %1% is the version of the calibration test the user selected, and %2% is the version this version of
        // preFlight requires. Both are version numbers such as 1.0.1.
        return put_in(
            _u8L("The selected calibration test is version %1%. This version of preFlight requires version %2%."),
            {a(0), a(1)});
    if (code == C::reserved_id)
        return put_in(_u8L("A parameter cannot be named %1%."), {a(0)});
    if (code == C::duplicate_id)
        return put_in(_u8L("%2% is used twice in %1%."), {a(0), a(1)});
    if (code == C::too_many_params)
        return put_in(_u8L("The file has %1% parameters, which is more than the maximum of %2%."), {a(0), a(1)});
    if (code == C::expression_malformed)
        return put_in(_u8L("The expression in %1% cannot be read (%2%)."), {a(0), a(1)});
    if (code == C::expression_unknown_name)
        return put_in(_u8L("The expression in %1% uses the name %2%, which is not recognized."), {a(0), a(1)});
    if (code == C::object_key_not_allowed)
        return put_in(_u8L("A test cannot change %1% on its objects."), {shown.setting(a(0))});
    if (code == C::object_value_not_allowed)
        return put_in(_u8L("A test cannot set %1% to %2% on its objects."), {shown.setting(a(0)), a(1)});
    if (code == C::extruder_key)
        return put_in(_u8L("A test cannot choose an extruder (%1%)."), {shown.setting(a(0))});
    if (code == C::print_override_not_allowed)
        return put_in(_u8L("A test cannot change %1% for its print."), {shown.setting(a(0))});
    if (code == C::print_override_value_not_allowed)
        return put_in(_u8L("A test cannot set %1% to %2% for its print."), {shown.setting(a(0)), a(1)});
    if (code == C::translation_malformed)
        return put_in(_u8L("The translation %1% cannot be read."), {a(0)});
    if (code == C::band_not_mesh_height)
        return put_in(_u8L("The file sets the band height to %1% mm, but the object is %2% mm tall."), {a(0), a(1)});
    if (code == C::skip_not_base_height)
        return put_in(_u8L("The file sets the base height to %1% mm, but the object is %2% mm tall."), {a(0), a(1)});
    if (code == C::model_unit)
        return put_in(_u8L("The model is not in millimeters (%1%)."), {a(0)});
    if (code == C::model_object_unnamed)
        return _u8L("An object in the model has no name.");
    if (code == C::model_object_duplicate)
        return put_in(_u8L("Two objects in the model are named %1%."), {a(0)});
    if (code == C::model_object_empty)
        return put_in(_u8L("The object %1% has no triangles."), {a(0)});
    if (code == C::model_components)
        return _u8L("The model uses components, which a calibration file cannot contain.");
    if (code == C::model_triangle_index)
        return put_in(_u8L("A triangle in %1% refers to a vertex that does not exist."), {a(0)});
    if (code == C::model_coordinate)
        return put_in(_u8L("A coordinate in %1% is not a number."), {a(0)});
    if (code == C::model_mesh_missing)
    {
        // A file that gives its object no name carries no argument. That is tested first, so that its own sentence is
        // not counted as a sentence short of an argument.
        if (cause.args.empty())
            // TRN: Shown in place of "The object %1% is missing from the file." when the calibration file does not
            // name the object it uses.
            return _u8L("The file does not say which object it uses.");
        return put_in(_u8L("The object %1% is missing from the file."), {a(0)});
    }
    if (code == C::model_out_of_range)
        // TRN: %1% is the name of an object in the calibration file, and %2% is a distance in millimeters, such as 500.
        return put_in(_u8L("The object \"%1%\" is too large or too far off center. No part of it may be more than %2% "
                           "mm from the model's zero point."),
                      {a(0), a(1)});

    // The test opens invalid
    if (code == C::not_in_this_build)
        return _u8L("This test needs a newer version of preFlight.");
    if (code == C::value_not_a_number)
        return put_in(_u8L("%1% is not a number."), {shown.parameter(a(0))});
    if (code == C::unknown_parameter)
    {
        // The first argument says what the id refers to: a variant, or else a parameter
        if (a(0) == "variant")
            return put_in(_u8L("This test has no variant named %2%."), {a(0), a(1)});
        return put_in(_u8L("This test has no parameter named %2%."), {a(0), a(1)});
    }
    if (code == C::value_out_of_bounds)
        return out_of_bounds(cause.args, shown, fill);
    // A band of a test that sets a retraction by band, past its state's bounds: the band, its value, the side and the
    // bound
    if (code == C::state_out_of_bounds)
        return put_in(a(2) == "min" ? _u8L("Band %1% would be %2%, which is below the minimum of %3%.")
                                    : _u8L("Band %1% would be %2%, which is above the maximum of %3%."),
                      {a(0), a(1), a(3)});
    // The cause's argument is for the console and is not shown
    if (code == C::result_not_finite)
        return _u8L("This test cannot be calculated with the current values and settings.");
    if (code == C::too_many_values)
    {
        // A test refused for its seam paint carries the digits and the cap, which are on nothing the user can find,
        // then the sweep's axis, the test's count and the most of them the file's paint allows, which the sentence of
        // that count shows. A cause with another axis has no sentence.
        if (a(0) == "paint")
        {
            const std::string axis = a(3);
            if (axis == "copy")
                return put_in(_u8L("This test would have %1% objects, which is more than the maximum of %2%."),
                              {a(4), a(5)});
            if (axis == "height")
                return put_in(_u8L("This test would have %1% bands, which is more than the maximum of %2%."),
                              {a(4), a(5)});
            return std::nullopt;
        }
        if (a(0) == "copy")
            return put_in(_u8L("This test would have %1% objects, which is more than the maximum of %2%."),
                          {a(1), a(2)});
        // A sweep by cell carries the pattern it prints as its fifth argument: lines or groups
        if (a(0) == "cell")
        {
            const std::string pattern = cause.args.size() > 4 ? cause.args[4] : std::string();
            if (pattern == "pa_lines")
                return put_in(_u8L("This test would have %1% lines, which is more than the maximum of %2%."),
                              {a(1), a(2)});
            if (pattern == "pa_pattern")
                return put_in(_u8L("This test would have %1% groups, which is more than the maximum of %2%."),
                              {a(1), a(2)});
            return std::nullopt;
        }
        if (a(0) == "triangle")
            return put_in(_u8L("This test would have %1% triangles, which is more than the maximum of %2%."),
                          {a(1), a(2)});
        return put_in(_u8L("This test would have %1% bands, which is more than the maximum of %2%."), {a(1), a(2)});
    }
    if (code == C::extruder_not_present)
        return put_in(_u8L("Extruder %1% is selected, but this printer only has %2%."), {a(0), a(1)});
    if (code == C::key_not_sweepable)
    {
        if (a(1) == "height")
            return put_in(_u8L("%1% cannot be varied by height."), {shown.setting(a(0))});
        if (a(1) == "copy")
            return put_in(_u8L("%1% cannot be varied by copy."), {shown.setting(a(0))});
        if (a(1) == "cell")
            return put_in(_u8L("%1% cannot be varied by cell."), {shown.setting(a(0))});
        return put_in(_u8L("%1% cannot be varied by %2%."), {shown.setting(a(0)), a(1)});
    }
    // A turned test's cause carries its angle third, and its sentence names the field that turned it first
    if (code == C::body_does_not_fit_bed)
    {
        if (const std::optional<std::string> angle = turned_angle(cause.args, 2))
            // TRN: %1% x %2% is the room the test needs on the bed, in millimeters, and %3% an angle in degrees, such
            // as 45. Rotation is the label of a field of the calibration test's window: use the same translation.
            return put_in(_u8L("With Rotation set to %3%°, this test is %1% x %2% mm, which does not fit on the bed."),
                          {size_shown(a(0)), size_shown(a(1)), *angle});
        return put_in(_u8L("This test is %1% x %2% mm, which does not fit on the bed."),
                      {size_shown(a(0)), size_shown(a(1))});
    }
    // The height is rounded up, and Max print height is shown as the printer has it. A cause that carries the field of
    // the layers of a band third is followed by the advice to lower that field, by its label: one sentence that
    // carries the refusal before it, so that a language can join the two its own way.
    if (code == C::body_taller_than_printer)
    {
        const std::string refusal =
            put_in(_u8L("This test is %1% mm tall, which is taller than your printer's Max print height of %2% mm."),
                   {size_shown(a(0)), a(1)});
        if (cause.args.size() < 3)
            return refusal;
        // TRN: %1% is the sentence before this one, already translated, such as "This test is 100.2 mm tall, which is
        // taller than your printer's Max print height of 100 mm." Its last character is its full stop. %2% is the
        // label of a field of the calibration test's window, such as Band height.
        return put_in(_u8L("%1% Lower %2% to make it shorter."), {refusal, shown.parameter(cause.args[2])});
    }
    if (code == C::font_unreadable)
        return _u8L("The values cannot be added because a font file is missing. Reinstalling preFlight should fix "
                    "this.");
    if (code == C::bands_above_mesh)
        return put_in(_u8L("The bands reach %1% mm, but the object is only %2% mm tall."), {a(0), a(1)});
    // The cause carries the firmware's token, which the sentence names as the printer settings show it
    if (code == C::flavor_not_supported)
        return put_in(_u8L("This test is not supported on this printer, because its firmware (%1%) has no command "
                           "for it."),
                      {shown.firmware(a(0))});
    if (code == C::value_above_max_nozzle_temperature)
        // TRN: Maximum nozzle temperature is a setting's label: use its translation. %1% is a band's number.
        return put_in(_u8L("Band %1% would print at %2% °C, which is above the Maximum nozzle temperature of %3% °C."),
                      {a(0), a(1), a(2)});
    if (code == C::pattern_not_drawable)
    {
        const std::string token = cause.args.empty() ? std::string() : cause.args[0];
        if (token == "spacing")
            return _u8L("The layer height is too large for this nozzle, so this test cannot be generated.");
        if (token == "number")
            return _u8L("One of the values set for this test is too long to print.");
        return _u8L("This test cannot be generated with the current values and settings.");
    }
    // The third argument is the least step between the two speeds, shown as it is
    if (code == C::fast_speed_too_low)
    {
        const auto [slow, held] = speeds_shown(a(0), a(1));
        // TRN: Max volumetric flow is a setting's label: use its translation. Fast speed and Slow speed are the labels
        // of two fields of the pressure advance lines test. They are translated here first, and that test's own
        // translation will use the same words.
        return put_in(_u8L("Max volumetric flow limits Fast speed to %2% mm/s, which is too close to the Slow speed "
                           "of %1% mm/s. They must be at least %3% mm/s apart."),
                      {slow, held, a(2)});
    }

    // The print refuses the test
    if (code == C::print_override_not_in_force)
        return put_in(_u8L("Internal error: %1% was not set for this test's print."), {shown.setting(a(0))});
    if (code == C::foreign_object)
        return put_in(_u8L("%1% is not part of this test."), {a(0)});
    if (code == C::objects_missing)
        return put_in(_u8L("Not all of this test's objects will print (%1% of %2%). Each one must be on the bed and "
                           "set to print."),
                      {a(0), a(1)});
    if (code == C::raft_under_height_test)
        return _u8L("A raft cannot be used with this test.");
    if (code == C::max_nozzle_temperature_not_set)
        // TRN: %1% is a setting's label (Maximum nozzle temperature), %2% an extruder's number.
        return put_in(_u8L("This test requires the %1% to be set for extruder %2%."),
                      {shown.setting("nozzle_temperature_max"), a(0)});
    // The cause carries the extruder, then the key its 0 was read from. The setting's name in the sentence links to
    // that field, which is never a greyed one; a key with no definition is named as plain text.
    if (code == C::retraction_length_not_set)
    {
        const std::string key = a(1);
        const std::string name = shown.setting(key);
        // TRN: %1% is a setting's label (Retraction length), %2% an extruder's number.
        return put_in(_u8L("This test requires the %1% to be set for extruder %2%."),
                      {print_config_def.get(key) == nullptr ? name : fill.named(key, name), a(0)});
    }
    if (code == C::more_than_one_tool)
    {
        const std::optional<unsigned int> count = cause.args.empty() ? std::nullopt : count_of(cause.args[0]);
        // The count is a whole number of 2 or more. A cause with any other count has no sentence.
        if (!count || *count < 2)
            return std::nullopt;
        // TRN: %1% is how many extruders the print uses. It is always 2 or more.
        return put_in(_u8L_PLURAL("This test prints with one extruder, but %1% extruders are in use.",
                                  "This test prints with one extruder, but %1% extruders are in use.", *count),
                      {a(0)});
    }
    if (code == C::requirement_unmet)
        return put_in(_u8L("%1% is %2%, but this test requires %3%."), {a(0), a(1), a(2)});
    // The cause carries the extruder first and the key of the switch second
    if (code == C::pressure_advance_not_enabled)
        // TRN: %1% is "Pressure advance" or "High flow pressure advance", the name of the switch Enable pressure
        // advance or Enable high flow pressure advance, as a link to it. %2% is an extruder's number, counted from 1.
        return put_in(_u8L("This test requires %1% to be enabled for extruder %2%."),
                      {pressure_advance_setting_name(a(1)), a(0)});
    // The sentence does not say which install guard stopped the slice
    if (code == C::drawn_not_installed)
        return _u8L("This test could not be generated because of an internal error. Please email support@ooze.bot "
                    "with the test's name and the values you entered.");

    // The slice refuses the result. For a sweep by cell the last argument is the pattern's name, which decides whether
    // a cell is called a line or a group, and cell 0 is the first layer, which is outside the cells.
    const bool by_cell = !cause.args.empty() && (cause.args.back() == "pa_lines" || cause.args.back() == "pa_pattern");
    if (by_cell && (code == C::realised_mismatch || code == C::realised_unreadable))
    {
        const bool group = cause.args.back() == "pa_pattern";
        const bool outside = cause.args[0] == "0";
        if (code == C::realised_unreadable)
        {
            if (outside)
                return _u8L("This test could not be validated in the G-code.");
            return put_in(group ? _u8L("Group %1% could not be validated in the G-code.")
                                : _u8L("Line %1% could not be validated in the G-code."),
                          {a(0)});
        }
        // The check never finds a mismatch on the first layer, so a mismatch of cell 0 has no sentence
        if (outside)
            return std::nullopt;
        const std::string action = cause.args.size() > 1 ? cause.args[1] : std::string();
        if (action == "pressure_advance")
            return put_in(group ? _u8L("Group %1% would print with a pressure advance of %3% instead of %2%.")
                                : _u8L("Line %1% would print with a pressure advance of %3% instead of %2%."),
                          {a(0), a(2), a(3)});
        // A fast or slow part of a line that printed at the wrong speed; both values are in mm/s
        if (action == "fast_part" || action == "slow_part")
        {
            const auto [expected, found] = speeds_shown(a(2), a(3));
            return put_in(action == "fast_part"
                              ? _u8L("The fast part of line %1% would print at %3% mm/s instead of %2% mm/s.")
                              : _u8L("A slow part of line %1% would print at %3% mm/s instead of %2% mm/s."),
                          {a(0), expected, found});
        }
        // A mismatch by cell of any other action has no sentence
        return std::nullopt;
    }
    // The pressure advance swept by height carries the action second, and band 0 is the object's first layer
    const bool pressure_advance = cause.args.size() > 1 && cause.args[1] == "pressure_advance";
    if (pressure_advance && (code == C::realised_mismatch || code == C::realised_unreadable))
    {
        const bool outside = cause.args[0] == "0";
        if (code == C::realised_unreadable)
        {
            // A guard's refusal carries its token third: the first layer's four, a ridge's two, and the ridge missing
            // from the sliced outline. Band 0's refusal is always a guard's.
            static constexpr std::string_view GUARDS[] = {"first_layer_command",
                                                          "first_layer_value",
                                                          "before_command",
                                                          "untold",
                                                          "mark_command",
                                                          "mark_value",
                                                          "mark"};
            const std::string why = cause.args.size() > 2 ? cause.args[2] : std::string();
            const bool guard = std::find(std::begin(GUARDS), std::end(GUARDS), why) != std::end(GUARDS);
            if (guard || (outside && !why.empty()))
                return _u8L("This test could not be validated in the G-code.");
            if (outside)
                return std::nullopt;
            return put_in(_u8L("The pressure advance of band %1% could not be validated in the G-code."), {a(0)});
        }
        // The check never finds a mismatch on the first layer, so a mismatch of band 0 has no sentence
        if (outside)
            return std::nullopt;
        return put_in(_u8L("Band %1% would print with a pressure advance of %3% instead of %2%."), {a(0), a(2), a(3)});
    }
    // The flow test's check carries flow second; a mismatch carries the flow expected, then the flow found. A test whose
    // command is written from the table's lines carries its action second, and either of its causes says only that the
    // band could not be validated: the console's line and the check's debug line carry the values.
    const bool flow = cause.args.size() > 1 && cause.args[1] == "flow";
    const bool from_lines = cause.args.size() > 1 && written_from_lines(cause.args[1]);
    if ((flow || from_lines) && (code == C::realised_mismatch || code == C::realised_unreadable))
    {
        // Band 0 of a test written from lines is the object's first layer, which is no band
        if (from_lines && cause.args[0] == "0")
            return _u8L("This test could not be validated in the G-code.");
        if (code == C::realised_unreadable || from_lines)
            // TRN: %1% is a band's number.
            return put_in(_u8L("Band %1% could not be validated in the G-code."), {a(0)});
        const auto [expected, found] = speeds_shown(a(2), a(3));
        // TRN: %1% is a band's number. %2% is the flow the band should print with and %3% the flow it would print
        // with, both in mm³/s.
        return put_in(_u8L("Band %1% would print with a flow of %3% mm³/s instead of %2% mm³/s."),
                      {a(0), expected, found});
    }
    // A test that sets a retraction by band carries the state second, or for a mismatch the number of the retraction
    // that was off. Either cause says only that the band could not be validated: the console's line and the check's
    // debug line carry the values. Band 0 is no band: the print's layers could not be listed, or a move was on none.
    if (cause.args.size() > 1 && is_state_token(cause.args[1]) &&
        (code == C::realised_mismatch || code == C::realised_unreadable))
    {
        if (cause.args[0] == "0")
            return _u8L("This test could not be validated in the G-code.");
        // TRN: %1% is a band's number.
        return put_in(_u8L("Band %1% could not be validated in the G-code."), {a(0)});
    }
    // For a command sweep the second argument is the action, and band 0 is the object's first layer
    const bool nozzle_temperature = cause.args.size() > 1 && cause.args[1] == "nozzle_temperature";
    const bool first_layer = nozzle_temperature && cause.args[0] == "0";
    if (code == C::realised_mismatch)
    {
        if (first_layer)
            return put_in(_u8L("The first layer would print at %2% °C instead of %1% °C."), {a(2), a(3)});
        if (nozzle_temperature)
            return put_in(_u8L("Band %1% would print at %3% °C instead of %2% °C."), {a(0), a(2), a(3)});
        // A speed sweep carries the wall role second; a mismatch of any other role has no sentence
        const std::string role = cause.args.size() > 1 ? cause.args[1] : std::string();
        if (role == "external_perimeter")
            return put_in(_u8L("Band %1% would print its external perimeters at %3% mm/s instead of %2% mm/s."),
                          {a(0), a(2), a(3)});
        if (role == "perimeter")
            return put_in(_u8L("Band %1% would print its perimeters at %3% mm/s instead of %2% mm/s."),
                          {a(0), a(2), a(3)});
        return std::nullopt;
    }
    if (code == C::realised_unreadable)
    {
        if (first_layer)
            return _u8L("The nozzle temperature of the first layer could not be validated in the G-code.");
        if (nozzle_temperature)
            return put_in(_u8L("The nozzle temperature of band %1% could not be validated in the G-code."), {a(0)});
        // The speed check's cause has only the band as its argument; a cause of any other shape has no sentence
        if (cause.args.size() == 1)
            return put_in(_u8L("The print speed of band %1% could not be validated in the G-code."), {a(0)});
        return std::nullopt;
    }

    // The test warns
    if (code == C::flow_above_ceiling)
        return put_in(_u8L("The fastest band prints at %1% mm³/s, which is above the Max flow of %2% mm³/s. The "
                           "extruder may not keep up."),
                      {fastest_flow_shown(a(0)), a(1)});
    if (code == C::flow_below_floor)
        return put_in(_u8L("The slowest band prints at %1% mm³/s, which is below the Min flow of %2% mm³/s. The "
                           "filament may clog in the nozzle or the heat break."),
                      {slowest_flow_shown(a(0)), a(1)});
    if (code == C::filament_flow_limit_unset)
        return _u8L("Max volumetric flow is not set for this filament.");
    if (code == C::fast_speed_capped)
    {
        const auto [asked, held] = speeds_shown(a(0), a(1));
        // TRN: Max volumetric flow is a setting's label: use its translation. Fast speed and Slow speed are the labels
        // of two fields of the pressure advance lines test. They are translated here first, and that test's own
        // translation will use the same words.
        return put_in(_u8L("Max volumetric flow limits Fast speed to %2% mm/s instead of %1% mm/s."), {asked, held});
    }
    if (code == C::fast_speed_not_reached)
    {
        const auto [asked, reached] = speeds_shown(a(0), a(1));
        // TRN: Max volumetric flow is a setting's label: use its translation. Fast speed and Slow speed are the labels
        // of two fields of the pressure advance lines test. They are translated here first, and that test's own
        // translation will use the same words.
        return put_in(_u8L("With the current acceleration and speed limits, the printer will only reach %2% mm/s "
                           "instead of the intended Fast speed of %1% mm/s."),
                      {asked, reached});
    }
    // The warned bands are counted from 1: a warned first layer is not in the count. A cause whose count is not a
    // whole number has no sentence.
    if (code == C::realised_line_unread && nozzle_temperature)
    {
        const std::optional<unsigned int> count = cause.args.size() > 3 ? count_of(cause.args[3]) : std::nullopt;
        if (!count)
            return std::nullopt;
        // The first layer's sentences name the filament's First layer temperature by its label, as a link to it
        const auto first_layer_field = [&fill]
        {
            const ConfigOptionDef *def = print_config_def.get(FIRST_LAYER_TEMPERATURE_KEY);
            return def == nullptr ? std::string(FIRST_LAYER_TEMPERATURE_KEY)
                                  : fill.named(FIRST_LAYER_TEMPERATURE_KEY, I18N::translate(def->label));
        };
        if (first_layer && *count == 0)
            // TRN: %1% is a line number of the G-code. %2% is First layer, the label of the filament's first layer
            // nozzle temperature, as a link to it: use that label's translation.
            return put_in(_u8L("While the first layer prints, line %1% of the G-code may also change the nozzle "
                               "temperature. The first layer may not print at your %2% temperature."),
                          {a(2), first_layer_field()});
        if (first_layer)
            // TRN: %1% is a line number of the G-code, %2% how many bands. %3% is First layer, the label of the
            // filament's first layer nozzle temperature, as a link to it: use that label's translation.
            return put_in(_u8L_PLURAL("While the first layer prints, line %1% of the G-code may also change the nozzle "
                                      "temperature. The first layer may not print at your %3% temperature. %2% band "
                                      "has a similar G-code. That band may not print at the temperature set for this "
                                      "test.",
                                      "While the first layer prints, line %1% of the G-code may also change the nozzle "
                                      "temperature. The first layer may not print at your %3% temperature. %2% bands "
                                      "have similar G-codes. These bands may not print at the temperatures set for "
                                      "this test.",
                                      *count),
                          {a(2), a(3), first_layer_field()});
        // A band counted alone has a sentence of its own; the check never writes a count of 0 for a band
        if (*count < 2)
            // TRN: %1% is a band's number, %2% a line number of the G-code.
            return put_in(_u8L("While band %1% prints, line %2% of the G-code may also change the nozzle temperature. "
                               "The band may not print at the temperature set for this test."),
                          {a(0), a(2)});
        // TRN: %1% is a band's number, %2% a line number of the G-code, %3% how many bands. It is always 2 or more: one
        // band has a sentence of its own.
        return put_in(_u8L_PLURAL("While band %1% prints, line %2% of the G-code may also change the nozzle "
                                  "temperature. Band %1% is the first of %3% bands with similar G-codes. These bands "
                                  "may not print at the temperatures set for this test.",
                                  "While band %1% prints, line %2% of the G-code may also change the nozzle "
                                  "temperature. Band %1% is the first of %3% bands with similar G-codes. These bands "
                                  "may not print at the temperatures set for this test.",
                                  *count),
                      {a(0), a(2), a(3)});
    }
    // The pressure advance swept by height warns of the bands alone: its first layer has no line the check cannot read
    // that it does not refuse. A cause whose count is not a whole number has no sentence.
    if (code == C::realised_line_unread && pressure_advance)
    {
        const std::optional<unsigned int> count = cause.args.size() > 3 ? count_of(cause.args[3]) : std::nullopt;
        if (!count || cause.args[0] == "0")
            return std::nullopt;
        // A band counted alone has a sentence of its own
        if (*count < 2)
            // TRN: %1% is a band's number, %2% a line number of the G-code.
            return put_in(_u8L("While band %1% prints, line %2% of the G-code may also change the pressure advance. "
                               "The band may not print with the pressure advance set for this test."),
                          {a(0), a(2)});
        // TRN: %1% is a band's number, %2% a line number of the G-code, %3% how many bands. It is always 2 or more: one
        // band has a sentence of its own.
        return put_in(_u8L_PLURAL("While band %1% prints, line %2% of the G-code may also change the pressure advance. "
                                  "Band %1% is the first of %3% bands with similar G-codes. These bands may not print "
                                  "with the pressure advance set for this test.",
                                  "While band %1% prints, line %2% of the G-code may also change the pressure advance. "
                                  "Band %1% is the first of %3% bands with similar G-codes. These bands may not print "
                                  "with the pressure advance set for this test.",
                                  *count),
                      {a(0), a(2), a(3)});
    }
    // The three cornering actions warn of the bands alone, as the pressure advance does. A cause whose count is not a
    // whole number has no sentence.
    const std::string swept_action = cause.args.size() > 1 ? cause.args[1] : std::string();
    if (code == C::realised_line_unread &&
        (swept_action == "square_corner_velocity" || swept_action == "junction_deviation" || swept_action == "jerk"))
    {
        const std::optional<unsigned int> count = cause.args.size() > 3 ? count_of(cause.args[3]) : std::nullopt;
        if (!count || cause.args[0] == "0")
            return std::nullopt;
        // A band counted alone has a sentence of its own
        if (*count < 2)
        {
            if (swept_action == "square_corner_velocity")
                // TRN: %1% is a band's number, %2% a line number of the G-code.
                return put_in(_u8L("While band %1% prints, line %2% of the G-code may also change the square corner "
                                   "velocity. The band may not print with the square corner velocity set for this "
                                   "test."),
                              {a(0), a(2)});
            if (swept_action == "junction_deviation")
                // TRN: %1% is a band's number, %2% a line number of the G-code.
                return put_in(_u8L("While band %1% prints, line %2% of the G-code may also change the junction "
                                   "deviation. The band may not print with the junction deviation set for this test."),
                              {a(0), a(2)});
            // TRN: %1% is a band's number, %2% a line number of the G-code.
            return put_in(_u8L("While band %1% prints, line %2% of the G-code may also change the jerk. The band may "
                               "not print with the jerk set for this test."),
                          {a(0), a(2)});
        }
        if (swept_action == "square_corner_velocity")
            // TRN: %1% is a band's number, %2% a line number of the G-code, %3% how many bands. It is always 2 or more:
            // one band has a sentence of its own.
            return put_in(_u8L_PLURAL("While band %1% prints, line %2% of the G-code may also change the square corner "
                                      "velocity. Band %1% is the first of %3% bands with similar G-codes. These bands "
                                      "may not print with the square corner velocity set for this test.",
                                      "While band %1% prints, line %2% of the G-code may also change the square corner "
                                      "velocity. Band %1% is the first of %3% bands with similar G-codes. These bands "
                                      "may not print with the square corner velocity set for this test.",
                                      *count),
                          {a(0), a(2), a(3)});
        if (swept_action == "junction_deviation")
            // TRN: %1% is a band's number, %2% a line number of the G-code, %3% how many bands. It is always 2 or more:
            // one band has a sentence of its own.
            return put_in(_u8L_PLURAL("While band %1% prints, line %2% of the G-code may also change the junction "
                                      "deviation. Band %1% is the first of %3% bands with similar G-codes. These bands "
                                      "may not print with the junction deviation set for this test.",
                                      "While band %1% prints, line %2% of the G-code may also change the junction "
                                      "deviation. Band %1% is the first of %3% bands with similar G-codes. These bands "
                                      "may not print with the junction deviation set for this test.",
                                      *count),
                          {a(0), a(2), a(3)});
        // TRN: %1% is a band's number, %2% a line number of the G-code, %3% how many bands. It is always 2 or more: one
        // band has a sentence of its own.
        return put_in(
            _u8L_PLURAL("While band %1% prints, line %2% of the G-code may also change the jerk. Band %1% is "
                        "the first of %3% bands with similar G-codes. These bands may not print with the jerk "
                        "set for this test.",
                        "While band %1% prints, line %2% of the G-code may also change the jerk. Band %1% is "
                        "the first of %3% bands with similar G-codes. These bands may not print with the jerk "
                        "set for this test.",
                        *count),
            {a(0), a(2), a(3)});
    }
    // A sized tower: the limits of the printer's firmware, by their labels, and a tower the bed holds smaller than its
    // walls need
    if (code == C::wall_acceleration_limited)
    {
        const auto [runs, asked] = rates_shown(a(1), a(2));
        // TRN: %1% is the label of a machine limit of the printer, such as Maximum acceleration when extruding.
        // Acceleration is the label of a field of the pressure advance tower: use the same translation.
        return put_in(_u8L("%1% limits Acceleration to %2% mm/s² instead of %3% mm/s²."),
                      {shown.setting(a(0)), runs, asked});
    }
    if (code == C::wall_speed_limited)
    {
        const auto [runs, fed] = rates_shown(a(1), a(2));
        // TRN: %1% is the label of a machine limit of the printer, such as Max velocity.
        return put_in(_u8L("%1% limits your perimeter speed to %2% mm/s instead of %3% mm/s."),
                      {shown.setting(a(0)), runs, fed});
    }
    // A turned tower that the bed would hold larger at Rotation 0 carries its angle fifth, and its sentence offers
    // Rotation 0 first
    if (code == C::tower_smaller_than_ideal)
    {
        if (const std::optional<std::string> angle = turned_angle(cause.args, 4))
            // TRN: %1% x %2% is the size the tower is built at, %3% x %4% the size its walls need, in millimeters, and
            // %5% an angle in degrees, such as 45. Rotation and Acceleration are the labels of fields of the
            // calibration test's window: use the same translations.
            return put_in(_u8L("With Rotation set to %5%°, the bed only has room for a %1% x %2% mm tower instead of "
                               "the ideal %3% x %4% mm. The walls may not reach full speed. Set Rotation to 0 to make "
                               "room for a larger tower, or lower your perimeter speed or raise Acceleration to make "
                               "the ideal size smaller."),
                          {size_shown(a(0)), size_shown(a(1)), size_shown(a(2)), size_shown(a(3)), *angle});
        // TRN: %1% x %2% is the size the tower is built at, %3% x %4% the size its walls need, in millimeters.
        // Acceleration is the label of a field of the pressure advance tower: use the same translation.
        return put_in(_u8L("The bed only has room for a %1% x %2% mm tower instead of the ideal %3% x %4% mm. The "
                           "walls may not reach full speed. Lower your perimeter speed or raise Acceleration to make "
                           "the ideal size smaller."),
                      {size_shown(a(0)), size_shown(a(1)), size_shown(a(2)), size_shown(a(3))});
    }

    // A sized tower swept by wall speed: a band above the printer's maximum speed, a band the walls built never reach
    // and a band they hold over less than a third of their length. A speed that a band is set faster than is rounded
    // down, and a setting the sentence names is a link where the key has a definition.
    const auto linked = [&fill](const std::string &key, const std::string &name)
    {
        return print_config_def.get(key) == nullptr ? name : fill.named(key, name);
    };
    if (code == C::band_speed_above_limit)
        // TRN: %1% is the label of a machine limit of the printer, such as Max velocity. %2% is a speed in mm/s and %3%
        // a band's number.
        return put_in(_u8L("%1% limits the perimeter speed to %2% mm/s, and every band from band %3% up is set faster "
                           "than that."),
                      {linked(a(0), shown.setting(a(0))), speed_under_shown(a(1)), a(2)});
    if (code == C::band_speed_held_briefly)
        // TRN: %1% x %2% is the size the tower is built at, %3% x %4% the size its walls need, in millimeters.
        return put_in(_u8L("The bed only has room for a %1% x %2% mm tower instead of the ideal %3% x %4% mm. The "
                           "fastest bands will reach their speed, but hold it over a shorter part of the walls."),
                      {size_shown(a(0)), size_shown(a(1)), size_shown(a(2)), size_shown(a(3))});
    if (code == C::band_speed_not_reached)
        // TRN: %1% x %2% is the size the tower is built at, in millimeters. %3% is a speed in mm/s and %4% a band's
        // number.
        return put_in(
            _u8L("The bed only has room for a %1% x %2% mm tower, which is too small for the printer to reach "
                 "the speed of the fastest bands. It will only reach %3% mm/s, and every band from band %4% "
                 "up is set faster than that. Use fewer or slower bands, or raise your perimeter acceleration."),
            {size_shown(a(0)), size_shown(a(1)), speed_under_shown(a(2)), a(3)});
    if (code == C::band_speed_not_reached_at_limit)
        // TRN: %1% x %2% is the size the tower is built at, in millimeters. %3% is a speed in mm/s and %4% a band's
        // number. %5% is the label of a machine limit of the printer, such as Maximum acceleration when extruding, and
        // %6% an acceleration in mm/s².
        return put_in(_u8L(
                          "The bed only has room for a %1% x %2% mm tower, which is too small for the printer to reach "
                          "the speed of the fastest bands. It will only reach %3% mm/s, and every band from band %4% "
                          "up is set faster than that. %5% limits your perimeter acceleration to %6% mm/s². Use fewer "
                          "or slower bands."),
                      {size_shown(a(0)), size_shown(a(1)), speed_under_shown(a(2)), a(3),
                       linked(a(4), shown.setting(a(4))), rate_shown(a(5))});
    if (code == C::band_speed_not_reached_bands_only)
        // TRN: %1% x %2% is the size the tower is built at, in millimeters. %3% is a speed in mm/s and %4% a band's
        // number.
        return put_in(_u8L(
                          "The bed only has room for a %1% x %2% mm tower, which is too small for the printer to reach "
                          "the speed of the fastest bands. It will only reach %3% mm/s, and every band from band %4% "
                          "up is set faster than that. Use fewer or slower bands."),
                      {size_shown(a(0)), size_shown(a(1)), speed_under_shown(a(2)), a(3)});

    // The Max volumetric flow test, whose bands are flows that each print at their own speed: a band above the
    // printer's maximum speed refuses the test, and a band the walls built never reach is warned of
    if (code == C::speed_above_printer_maximum)
        // TRN: %1% is a band's number and %2% a speed in mm/s. %3% is the label of a machine limit of the printer,
        // such as Maximum feedrate X, and %4% its value in mm/s. %5% is a flow in mm³/s.
        return put_in(_u8L("Band %1% would print at %2% mm/s, which is above the %3% of %4% mm/s. The highest flow "
                           "this test can print at that speed is %5% mm³/s."),
                      {a(0), speed_over_shown(a(1)), linked(a(2), shown.setting(a(2))), rate_shown(a(3)),
                       flow_under_shown(a(4))});
    if (code == C::flow_band_not_reached)
        // TRN: %1% x %2% is the size the tower is built at, in millimeters. %3% is a speed in mm/s and %4% a band's
        // number.
        return put_in(_u8L("The bed only has room for a %1% x %2% mm tower, which is too small for the printer to "
                           "reach the speed of the fastest bands. It will only reach %3% mm/s, and every band from "
                           "band %4% up needs more than that. Use lower flows."),
                      {size_shown(a(0)), size_shown(a(1)), speed_under_shown(a(2)), a(3)});
    // The cause carries Default acceleration, the acceleration assumed, and the field where the printer's limit is
    // entered. That field is named by its label, and on a firmware whose field takes a command, a sentence on how to
    // write it carries the warning before it.
    if (code == C::acceleration_assumed)
    {
        const std::string setting = linked(a(0), calibration_setting_name(a(0)));
        const std::string acceleration = a(1);
        const std::string field = a(2);
        if (!names_field(field))
            // TRN: %1% is a setting's name, Acceleration > Default, and %2% an acceleration in mm/s².
            return put_in(_u8L("%1% is set to 0 and the printer has no acceleration limit to use instead. This test "
                               "assumes an acceleration of %2% mm/s²."),
                          {setting, acceleration});
        // TRN: %1% is a setting's name, Acceleration > Default, and %2% an acceleration in mm/s². %3% is the label of
        // the setting where the printer's maximum acceleration is entered, such as Maximum acceleration when extruding,
        // as a link to it.
        const std::string warning = put_in(_u8L("%1% is set to 0 and the printer has no acceleration limit to use "
                                                "instead. This test assumes an acceleration of %2% mm/s². Enter your "
                                                "printer's maximum acceleration in %3%."),
                                           {setting, acceleration, linked(field, shown.setting(field))});
        if (field != "machine_rrf_m204")
            return warning;
        // TRN: %1% is the whole warning before this sentence, already translated, which ends by saying where to enter
        // the printer's maximum acceleration. M204 is a G-code command and stays as it is. %2% is an acceleration in
        // mm/s².
        return put_in(_u8L("%1% Write it as an M204 command, such as M204 P%2%."), {warning, acceleration});
    }

    // The retraction speed test: bands set faster than the extruder reaches with the length the test holds, and bands
    // an extended wipe makes alike. Each speed is rounded down to a whole mm/s.
    // The cause carries the held length, the speed reached, the first band set faster and the key of the field the
    // sentence links. The sentence names the band before the first one set faster, and says every band where that is
    // band 1. A band that is not a whole number from 1 has no sentence.
    if (code == C::retraction_speed_not_reached)
    {
        const std::optional<unsigned int> above = cause.args.size() > 2 ? count_of(cause.args[2]) : std::nullopt;
        if (!above || *above < 1)
            return std::nullopt;
        // The words are Retraction length's label whichever field the link opens, M207 (Retract) among them
        const std::string key = a(3);
        const std::string length = linked(key, shown.setting("retract_length"));
        const std::string reach = whole_speed_under_shown(a(1));
        if (*above == 1)
            // TRN: %1% is a setting's label (Retraction length), shown as a link to it. %2% is a length in mm and %3% a
            // speed in mm/s.
            return put_in(_u8L("With a %1% of %2% mm the extruder only reaches %3% mm/s. Every band is set faster "
                               "than that. Use fewer or slower bands."),
                          {length, a(0), reach});
        // TRN: %1% is a setting's label (Retraction length), shown as a link to it. %2% is a length in mm and %3% a
        // speed in mm/s. %4% is an ordinal number, such as 9th: the band under the first one set faster.
        return put_in(_u8L("With a %1% of %2% mm the extruder only reaches %3% mm/s. Every band above the %4% is set "
                           "faster than that. Use fewer or slower bands."),
                      {length, a(0), reach, band_ordinal(*above - 1, fill)});
    }
    // The cause carries the Wipe length, what is left for the wipe, its rate and the first band it holds. The sentence
    // names the band before that one, so a first band held has a sentence of its own. A band that is not a whole number
    // from 1 has no sentence.
    if (code == C::retraction_speed_held_by_wipe)
    {
        const std::optional<unsigned int> held = cause.args.size() > 3 ? count_of(cause.args[3]) : std::nullopt;
        if (!held || *held < 1)
            return std::nullopt;
        const std::string extend = linked("wipe_extend", shown.setting("wipe_extend"));
        const std::string rate = whole_speed_under_shown(a(2));
        if (*held == 1)
            // TRN: %1% is a setting's label (Extend wipe). %2% and %3% are lengths in mm and %4% a speed in mm/s. Wipe
            // length is a setting's label: use its translation.
            return put_in(_u8L("%1% is enabled with a Wipe length of %2% mm. The wipe retracts its %3% mm over that "
                               "whole length at no more than %4% mm/s. Every band retracts the same during the wipe. "
                               "Use slower bands or a shorter Wipe length."),
                          {extend, a(0), a(1), rate});
        // TRN: %1% is a setting's label (Extend wipe). %2% and %3% are lengths in mm and %4% a speed in mm/s. %5% is an
        // ordinal number, such as 2nd: the band under the first one that retracts the same. Wipe length is a setting's
        // label: use its translation.
        return put_in(_u8L("%1% is enabled with a Wipe length of %2% mm. The wipe retracts its %3% mm over that whole "
                           "length at no more than %4% mm/s. Every band above the %5% retracts the same during the "
                           "wipe. Use slower bands or a shorter Wipe length."),
                      {extend, a(0), a(1), rate, band_ordinal(*held - 1, fill)});
    }

    // The console refuses the run
    if (code == C::calibration_as_plain_input)
        return _u8L("This is a calibration file. It cannot be opened as a project or added to one.");
    if (code == C::calibration_needs_action)
        return _u8L("--calibration needs an action, such as --export-gcode. To open a calibration test in preFlight, "
                    "use the Calibration menu.");
    if (code == C::option_needs_calibration)
        return put_in(_u8L("%1% can only be used with %2%."), {a(0), a(1)});
    if (code == C::option_refused_with_calibration)
        return put_in(_u8L("%1% cannot be used with --calibration."), {a(0)});
    if (code == C::target_is_calibration_file)
        return put_in(_u8L("%1% is a calibration file and cannot be overwritten."), {a(0)});
    if (code == C::calibration_not_saved)
        return _u8L("A calibration test cannot be saved as a project.");
    if (code == C::fixture_missing)
        return put_in(_u8L("The fixture %1% is not in the fixtures folder."), {a(0)});
    // The cause carries the build as typed, then the printer's firmware
    if (code == C::build_not_in_force)
        // TRN: %1% is what was typed after --cal-build, such as classic_jerk, and stays as it is. %2% is the name of a
        // printer's firmware as the printer settings show it, such as Klipper. Firmware cornering is the label of a
        // field of the calibration test's window: use the same translation.
        return put_in(_u8L("%1% was selected, but this calibration test has no Firmware cornering option for %2%."),
                      {a(0), shown.firmware(a(1))});
    // The cause carries the parameter as typed and the printer's firmware, then the build in force where the printer
    // has the choice of Firmware cornering. A build the window has no words for is shown as carried.
    if (code == C::parameter_not_in_force)
    {
        if (cause.args.size() > 2)
        {
            const std::string option = build_option(a(2));
            // TRN: %1% is what was typed after --cal-set, such as jerk_from, and stays as it is. %2% is an option of
            // Firmware cornering, such as Junction deviation. Firmware cornering is the label of a field of the
            // calibration test's window: use the same translation.
            return put_in(_u8L("%1% was set, but this calibration test does not use it when Firmware cornering is "
                               "%2%."),
                          {a(0), option.empty() ? a(2) : option});
        }
        // TRN: %1% is what was typed after --cal-set, such as jd_from, and stays as it is. %2% is the name of a
        // printer's firmware as the printer settings show it, such as Klipper.
        return put_in(_u8L("%1% was set, but this calibration test does not use it on %2%."),
                      {a(0), shown.firmware(a(1))});
    }

    return std::nullopt;
}

} // namespace

std::string calibration_number_token(double value)
{
    if (std::isnan(value))
        return "nan";
    if (std::isinf(value))
        return value > 0. ? "inf" : "-inf";
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::fixed << std::setprecision(6) << value;
    std::string text = out.str();
    const size_t point = text.find('.');
    if (point != std::string::npos)
    {
        size_t last = text.find_last_not_of('0');
        if (last == point)
            --last;
        text.erase(last + 1);
    }
    // A value that rounds to zero carries no sign
    if (text == "-0")
        text = "0";
    return text;
}

std::string calibration_token(std::string_view text)
{
    if (text.empty())
        return "_";
    std::string token(text.substr(0, 64));
    for (char &c : token)
        if (!token_byte(c))
            c = '_';
    return token;
}

std::string calibration_reason_text(const CalibrationCause &cause, const CalibrationRecipe *recipe,
                                    const std::string &language)
{
    std::vector<CalibrationNamedSetting> named;
    return calibration_reason_text(cause, recipe, language, named);
}

std::string calibration_reason_text(const CalibrationCause &cause, const CalibrationRecipe *recipe,
                                    const std::string &language, std::vector<CalibrationNamedSetting> &named)
{
    named.clear();
    const Shown shown(recipe, language);
    Filling fill(cause.args);
    if (std::optional<std::string> text = sentence_of(cause, shown, fill))
    {
        // One count for the sentence, however many of its places stay empty
        if (fill.short_of_arguments())
            DBG_COUNT_LOAD("CAL_REASON_TEXT_ARGS");
        return fill.finished(*text, named);
    }
    DBG_COUNT_LOAD("CAL_REASON_TEXT_MISSING");
    return cause.code;
}

bool calibration_is_warning(std::string_view code)
{
    namespace C = CalibrationCode;
    // The flow's three, the drawn test's two, the sized tower's three, the six of a sized tower swept by wall speed, the
    // flow test's band not reached and the retraction speed test's two
    static constexpr std::string_view WARNINGS[] = {C::flow_above_ceiling,
                                                    C::flow_below_floor,
                                                    C::filament_flow_limit_unset,
                                                    C::fast_speed_capped,
                                                    C::fast_speed_not_reached,
                                                    C::wall_acceleration_limited,
                                                    C::wall_speed_limited,
                                                    C::tower_smaller_than_ideal,
                                                    C::band_speed_above_limit,
                                                    C::band_speed_not_reached,
                                                    C::band_speed_not_reached_at_limit,
                                                    C::band_speed_not_reached_bands_only,
                                                    C::band_speed_held_briefly,
                                                    C::acceleration_assumed,
                                                    C::flow_band_not_reached,
                                                    C::retraction_speed_not_reached,
                                                    C::retraction_speed_held_by_wipe};
    return std::find(std::begin(WARNINGS), std::end(WARNINGS), code) != std::end(WARNINGS);
}

std::string calibration_flow_line(const CalibrationResolved &resolved)
{
    if (!resolved.speed_sweep || resolved.bands.empty())
        return std::string();
    const double tolerance = CAL_FLOW_TOLERANCE_MM3_S;
    const std::string slowest_token = calibration_number_token(resolved.slowest_flow);
    const std::string fastest_token = calibration_number_token(resolved.fastest_flow);
    std::string slowest = slowest_flow_shown(slowest_token);
    std::string fastest = fastest_flow_shown(fastest_token);

    // A flow rounded past a limit it has not crossed would read as crossing it: its token is shown instead. The
    // tests of crossing are spelled as the warnings spell them.
    const bool has_floor = resolved.flow_floor > 0.;
    if (has_floor && !(resolved.slowest_flow + tolerance < resolved.flow_floor))
        if (const std::optional<double> rounded = number_of(slowest); rounded && *rounded < resolved.flow_floor)
            slowest = slowest_token;
    if (!(resolved.fastest_flow - tolerance > resolved.flow_limit))
        if (const std::optional<double> rounded = number_of(fastest); rounded && *rounded > resolved.flow_limit)
            fastest = fastest_token;

    const std::vector<std::string> no_args;
    Filling fill(no_args);
    if (has_floor)
        // TRN: Min flow and Max flow are the labels of two fields of the same window: use their translations.
        return fill.put_in(_u8L("With your current settings, the bands print at %1% to %2% mm³/s. Min flow is %3% "
                                "mm³/s and Max flow is %4% mm³/s."),
                           {slowest, fastest, calibration_number_token(resolved.flow_floor),
                            calibration_number_token(resolved.flow_limit)});
    // TRN: Min flow and Max flow are the labels of two fields of the same window: use their translations.
    return fill.put_in(_u8L("With your current settings, the bands print at %1% to %2% mm³/s. Max flow is %3% mm³/s."),
                       {slowest, fastest, calibration_number_token(resolved.flow_limit)});
}

std::string calibration_message(const std::vector<CalibrationCause> &causes, const CalibrationRecipe *recipe,
                                const std::string &language)
{
    std::string message;
    for (const CalibrationCause &cause : causes)
    {
        if (!message.empty())
            message += '\n';
        message += calibration_reason_text(cause, recipe, language);
    }
    return message;
}

std::string calibration_refusal_text(const CalibrationCause &cause)
{
    const std::string sentence = calibration_reason_text(cause);
    // The cause's sentence stays inside the closing msgid, so that a language can join the two sentences its own way
    const std::vector<std::string> no_args;
    Filling fill(no_args);
    if (cause.code == CalibrationCode::realised_mismatch)
        // TRN: %1% is a whole sentence that says what was found, or what could not be validated. Its last character
        // is its full stop.
        return fill.put_in(_u8L("%1% The print would not match the values being tested, so the slice was cancelled."),
                           {sentence});
    if (cause.code == CalibrationCode::realised_unreadable)
        // TRN: %1% is a whole sentence that says what was found, or what could not be validated. Its last character
        // is its full stop.
        return fill.put_in(_u8L("%1% The slice was cancelled because the print may not match the values being tested."),
                           {sentence});
    return sentence;
}

namespace
{

// A number as the shortest text that reads back as the number itself: its six decimals where they are the number,
// else the fewest significant digits, from seven to seventeen, that are. A subnormal number takes seventeen at once:
// not every library reads a shorter text of one back.
std::string exact_token(double value)
{
    std::string text = calibration_number_token(value);
    const int fewest = std::fpclassify(value) == FP_SUBNORMAL ? 17 : 7;
    for (int digits = fewest; digits <= 17 && number_of(text) != value; ++digits)
    {
        std::ostringstream out;
        out.imbue(std::locale::classic());
        out << std::setprecision(digits) << value;
        text = out.str();
    }
    return text;
}

// One number of a compared pair before the two are set side by side: its six decimals, and from 1e15 in size, where
// six decimals run to 301 digits, the fewest significant digits, from one to seventeen, that read back as the number
std::string pair_token(double value)
{
    if (!std::isfinite(value) || std::fabs(value) < 1e15)
        return calibration_number_token(value);
    std::string text;
    for (int digits = 1; digits <= 17 && number_of(text) != value; ++digits)
    {
        std::ostringstream out;
        out.imbue(std::locale::classic());
        out << std::setprecision(digits) << value;
        text = out.str();
    }
    return text;
}

} // namespace

std::pair<std::string, std::string> calibration_compared_tokens(double value, double bound)
{
    std::string first = pair_token(value);
    std::string second = pair_token(bound);
    // The two tokens are returned as they are when they tell the numbers apart, when the numbers are equal and when one
    // is not finite
    if (first != second || value == bound || !std::isfinite(value) || !std::isfinite(bound))
        return {std::move(first), std::move(second)};
    return {exact_token(value), exact_token(bound)};
}

} // namespace Luminary
