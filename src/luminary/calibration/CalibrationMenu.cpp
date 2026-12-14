///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "CalibrationWindowModel.hpp"

#include "CalibrationCodes.hpp"
#include "CalibrationJson.hpp"

#include "luminary/core/I18N.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/format/threemf/3mf.hpp"

#include <boost/filesystem.hpp>
#include <boost/format.hpp>

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace Luminary
{

namespace fs = boost::filesystem;

namespace
{

// A label with every ampersand doubled, so that a native menu reads one ampersand and no mnemonic
std::string doubled_ampersands(const std::string &text)
{
    std::string out;
    out.reserve(text.size());
    for (const char c : text)
    {
        out += c;
        if (c == '&')
            out += '&';
    }
    return out;
}

// A label as the menu shows it: each doubled ampersand read as one
std::string shown_label(const std::string &label)
{
    std::string out;
    out.reserve(label.size());
    for (size_t i = 0; i < label.size(); ++i)
    {
        out += label[i];
        if (label[i] == '&' && i + 1 < label.size() && label[i + 1] == '&')
            ++i;
    }
    return out;
}

// The application's sentence with the text put in, in one pass: a placeholder inside the text is never read
std::string with_sign(const std::string &sentence, const std::string &text)
{
    boost::format message;
    message.exceptions(boost::io::no_error_bits);
    message.parse(sentence);
    message % text;
    return message.str();
}

// A row of the table the menu lists, with its file read once
struct ListedRow
{
    size_t index = 0; // the row's place in the table
    CalibrationMenuEntry entry;
    std::shared_ptr<const CalibrationRecipe> recipe; // none where the file is absent or refused
};

// One item of the menu itself, a test or a family, with its entries, which stay together when the items are placed:
// one entry on the menu, or the entries of its submenu. It is placed by its label, which is a submenu's label.
struct ListedItem
{
    std::string label;
    std::vector<CalibrationMenuEntry> entries;
};

// What the menu lists as one item: the rows of a family, by the family's text, or the rows of one id that carry no
// family, by the id. Whether it is a family is part of the key, so a family whose text is a test's id is apart from
// that test.
using ListedUnit = std::pair<bool, std::string>;

// The rows of one test as the menu lists them, wherever the test stands. One row whose file reads is one entry,
// labelled by its display title. Two rows or more are a submenu of the test's objects by their numbers, each entry
// labelled "Object 1", "Object 2", ... and carrying the test's id as its group, with the test's title with no object's
// number, from the first of its files by number that reads, as the group's label; a file that fails keeps its entry
// there. A test none of whose files reads has no entry: its rows go to failed. The submenu's label, or the one entry's,
// is returned with the entries.
ListedItem list_test(std::vector<ListedRow> &rows, const std::string &language, const CalibrationSupported &supported,
                     std::vector<ListedRow> &failed)
{
    ListedItem listed;
    std::stable_sort(rows.begin(), rows.end(), [](const ListedRow &a, const ListedRow &b)
                     { return a.entry.object_number < b.entry.object_number; });
    const auto first_read = std::find_if(rows.begin(), rows.end(),
                                         [](const ListedRow &row) { return row.recipe != nullptr; });
    if (first_read == rows.end())
    {
        std::move(rows.begin(), rows.end(), std::back_inserter(failed));
        return listed;
    }
    // Every file of a test has the test's title, so the first file that reads gives it
    const std::shared_ptr<const CalibrationRecipe> test_recipe = first_read->recipe;
    if (rows.size() == 1)
    {
        CalibrationMenuEntry &entry = rows.front().entry;
        entry.label = doubled_ampersands(calibration_display_title(*test_recipe, language, supported));
        listed.label = entry.label;
        listed.entries.push_back(std::move(entry));
        return listed;
    }
    // The submenu's label is the test's title with no object's number: an empty table numbers no object
    listed.label = doubled_ampersands(calibration_display_title(*test_recipe, language, CalibrationSupported()));
    for (ListedRow &row : rows)
    {
        CalibrationMenuEntry &entry = row.entry;
        entry.group = entry.id;
        entry.group_label = listed.label;
        // TRN: An entry of a calibration test's submenu in the Calibration menu, one for each object the test can be
        // printed on. %1% is the object's number in the submenu, counted from 1.
        entry.label = doubled_ampersands(with_sign(_u8L("Object %1%"), std::to_string(entry.object_number)));
        listed.entries.push_back(std::move(entry));
    }
    return listed;
}

} // namespace

std::vector<CalibrationMenuEntry> calibration_menu_entries(const std::string &folder,
                                                           const CalibrationSupported &supported,
                                                           const std::string &language,
                                                           const CalibrationLabelOrder &before)
{
    // Every listed row's file is read once, and the rows of one family, or of one id with no family, are kept together
    // in the table's order, the units in the order the table first names them
    std::vector<ListedUnit> units;
    std::map<ListedUnit, std::vector<ListedRow>> rows_of;
    for (size_t index = 0; index < supported.size(); ++index)
    {
        const CalibrationSupportedTest &test = supported[index];
        // A row with no file name is opened only by the console, and a row with no version is not listed
        if (test.file.empty() || test.versions.empty())
            continue;
        ListedRow row;
        row.index = index;
        CalibrationMenuEntry &entry = row.entry;
        entry.path = (fs::path(folder) / test.file).string();
        entry.file_name = test.file;
        entry.id = test.id;
        entry.object_number = test.object;
        const CalibrationTestRead read = read_calibration_test(folder, test);
        if (!read.absent && read.read.file && read.read.file->recipe)
        {
            row.recipe = read.read.file->recipe;
            entry.version = row.recipe->version;
        }
        else
        {
            // The table says the file exists, so a file that is absent or refused means a damaged install. The file
            // keeps an entry so that picking it can say what is wrong, and it is counted. An absent file carries no
            // code.
            entry.failed = true;
            if (!read.absent)
                entry.refused = read.read.refused ? *read.read.refused
                                                  : CalibrationCause{CalibrationCode::not_a_calibration, {}};
            const std::string reason = read.absent ? std::string("absent") : calibration_token(entry.refused.code);
            DBG_COUNT_LOAD("CAL_MENU_SHIPPED_MISSING");
            dbg_log(DBG_ALL, 0., "CALLOCK", "MENU_SHIPPED_MISSING file=%s reason=%s",
                    calibration_token(entry.file_name).c_str(), reason.c_str());
        }
        const ListedUnit unit = test.family.empty() ? ListedUnit(false, test.id) : ListedUnit(true, test.family);
        const auto [place, added] = rows_of.try_emplace(unit);
        if (added)
            units.push_back(unit);
        place->second.push_back(std::move(row));
    }

    // The items of the menu itself, in the order the table first names them, and the rows whose files fail outside a
    // test's submenu
    std::vector<ListedItem> items;
    std::vector<ListedRow> failed;
    for (const ListedUnit &unit : units)
    {
        std::vector<ListedRow> &rows = rows_of[unit];
        if (!unit.first)
        {
            ListedItem listed = list_test(rows, language, supported, failed);
            if (!listed.entries.empty())
                items.push_back(std::move(listed));
            continue;
        }
        // A family is one submenu labelled by its text translated. Its tests stand in it in the order its rows first
        // name them, each listed as a test is anywhere, and nothing is sorted inside it. A family none of whose files
        // reads has no submenu.
        ListedItem family;
        family.label = doubled_ampersands(I18N::translate(unit.second));
        // The family's rows by their ids, in the order the rows first name each id
        std::vector<std::pair<std::string, std::vector<ListedRow>>> rows_by_id;
        for (ListedRow &row : rows)
        {
            auto place = std::find_if(rows_by_id.begin(), rows_by_id.end(),
                                      [&row](const auto &named) { return named.first == row.entry.id; });
            if (place == rows_by_id.end())
            {
                rows_by_id.emplace_back(row.entry.id, std::vector<ListedRow>());
                place = std::prev(rows_by_id.end());
            }
            place->second.push_back(std::move(row));
        }
        for (auto &named : rows_by_id)
        {
            ListedItem test = list_test(named.second, language, supported, failed);
            for (CalibrationMenuEntry &entry : test.entries)
            {
                entry.family = unit.second;
                entry.family_label = family.label;
                family.entries.push_back(std::move(entry));
            }
        }
        if (!family.entries.empty())
            items.push_back(std::move(family));
    }

    // The items are placed by their labels as the menu shows them, by the comparison given or else byte by byte. Each
    // item, in the table's order, goes in front of the placed items it stands in front of, from the back, so a tie
    // keeps the table's order, and a comparison that is no order still places every item once and in a bounded number
    // of comparisons.
    const auto in_front = [&before](const std::string &a, const std::string &b)
    {
        const std::string shown_a = shown_label(a);
        const std::string shown_b = shown_label(b);
        return before ? before(shown_a, shown_b) : shown_a < shown_b;
    };
    std::vector<size_t> order;
    for (size_t k = 0; k < items.size(); ++k)
    {
        size_t at = order.size();
        while (at > 0 && in_front(items[k].label, items[order[at - 1]].label))
            --at;
        order.insert(order.begin() + static_cast<std::ptrdiff_t>(at), k);
    }
    std::vector<CalibrationMenuEntry> sorted;
    for (const size_t k : order)
        sorted.insert(sorted.end(), std::make_move_iterator(items[k].entries.begin()),
                      std::make_move_iterator(items[k].entries.end()));

    // The files of the tests none of whose files reads, and the files of a test of one file that fail, come last, in
    // the table's order, with no family and no group
    std::sort(failed.begin(), failed.end(), [](const ListedRow &a, const ListedRow &b) { return a.index < b.index; });
    for (ListedRow &row : failed)
    {
        // A file's name may contain a tab, which a menu reads as the start of a shortcut
        const std::string name = CalibrationJson::clean(row.entry.file_name, CalibrationJson::CAP_LABEL);
        row.entry.label = doubled_ampersands(with_sign(_u8L("%1% (cannot be opened)"), name));
        sorted.push_back(std::move(row.entry));
    }
    return sorted;
}

std::vector<std::string> calibration_menu_submenus(const CalibrationMenuEntry &entry)
{
    std::vector<std::string> labels;
    if (!entry.family.empty())
        labels.push_back(entry.family_label);
    if (!entry.group.empty())
        labels.push_back(entry.group_label);
    return labels;
}

size_t calibration_menu_shared(const CalibrationMenuEntry &a, const CalibrationMenuEntry &b)
{
    // Counted by the same fields calibration_menu_submenus lists by, so the count is never more than either entry's
    // submenus
    if (a.family != b.family)
        return 0;
    size_t shared = a.family.empty() ? 0 : 1;
    if (!a.group.empty() && a.group == b.group)
        ++shared;
    return shared;
}

std::string calibration_menu_path(const CalibrationRecipe &recipe, const std::string &language,
                                  const CalibrationSupported &supported)
{
    const std::string title = calibration_display_title(recipe, language, supported);
    const auto row = std::find_if(supported.begin(), supported.end(), [&recipe](const CalibrationSupportedTest &test)
                                  { return test.id == recipe.id && test.object == recipe.object_number; });
    if (row == supported.end() || row->family.empty())
        return title;
    // The family's label as the menu shows it, without the menu's doubled ampersands
    return I18N::translate(row->family) + " > " + title;
}

CalibrationTestRead read_calibration_test(const std::string &folder, const CalibrationSupportedTest &test)
{
    CalibrationTestRead out;
    const fs::path path = fs::path(folder) / test.file;
    boost::system::error_code ec;
    const fs::file_status status = fs::status(path, ec);
    if (test.file.empty() || ec || !fs::is_regular_file(status))
    {
        out.absent = true;
        return out;
    }
    // The reader gets a table of this one row, so that it refuses a file of another test, of another object's number
    // or of another version
    const CalibrationSupported one_row{test};
    out.read = load_calibration_file(path.string(), one_row);
    return out;
}

CalibrationArrival calibration_arrival(const std::vector<std::string> &paths)
{
    if (paths.size() == 1)
        return is_calibration_3mf(paths.front()) ? CalibrationArrival::Open : CalibrationArrival::NotACalibration;
    const bool among = std::any_of(paths.begin(), paths.end(),
                                   [](const std::string &path) { return is_calibration_3mf(path); });
    return among ? CalibrationArrival::AmongSeveral : CalibrationArrival::NotACalibration;
}

} // namespace Luminary
