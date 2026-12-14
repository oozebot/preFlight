///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "CalibrationRuns.hpp"
#include "CalibrationCodes.hpp"
#include "CalibrationRows.hpp"

#include "luminary/core/I18N.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/core/diagnostics/DebugOutput.hpp"
#include "luminary/core/text/Json.hpp"
#include "luminary/layer/print/Print.hpp"
#include "luminary/model/scene/Model.hpp"
#include "luminary/model/slicing/Slicing.hpp"
#include "luminary/platform/files/FileIO.hpp"

#include "nlohmann/json.hpp"

#include <boost/filesystem.hpp>
#include <boost/interprocess/exceptions.hpp>
#include <boost/interprocess/sync/file_lock.hpp>
#include <boost/nowide/cstdio.hpp>
#include <boost/nowide/fstream.hpp>

#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <ios>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace Luminary
{

namespace
{

namespace fs = boost::filesystem;
using Json = nlohmann::ordered_json;

// The highest number that fits in ten digits
constexpr uint64_t MAX_RUN_NUMBER = 9999999999ull;
// The caps of a list's line: its length in bytes, its nesting, the parameters of a recipe plus the two flow fields of a
// speed sweep, and the number of values a sweep may have
constexpr size_t RUN_LINE_CAP = 64 * 1024;
constexpr size_t RUN_LINE_DEPTH = 4;
constexpr size_t RUN_PARAMS_CAP = 24 + 2;
constexpr size_t RUN_BANDS_CAP = 60;
// A file another program has open is tried again this many times, this far apart, the same as the rename of an exported
// file
constexpr int RETRY_ATTEMPTS = 200;
constexpr std::chrono::milliseconds RETRY_PAUSE(10);

bool lower_or_digit(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

// [a-z0-9][a-z0-9._-]{0,63}: a test's id, the only text from the recipe that goes into a list's file name
bool is_test_id(const std::string &id)
{
    if (id.empty() || id.size() > 64 || !lower_or_digit(id.front()))
        return false;
    return std::all_of(id.begin(), id.end(),
                       [](char c) { return lower_or_digit(c) || c == '.' || c == '_' || c == '-'; });
}

template<typename T>
T failed(std::string *why, const char *word, T answer)
{
    if (why != nullptr)
        *why = word;
    return answer;
}

// ---- the line ---------------------------------------------------------------------------------------------------

// A text as a JSON string: quoted and escaped, with every byte that is not valid UTF-8 replaced, so the line always
// reads back
std::string json_text(const std::string &text)
{
    return Json(text).dump(-1, ' ', false, Json::error_handler_t::replace);
}

std::string json_number(double value)
{
    return calibration_number_token(value);
}

// The members of an object in the order the format writes them, and no other
bool members_are(const Json &object, std::initializer_list<const char *> names)
{
    if (!object.is_object() || object.size() != names.size())
        return false;
    auto member = object.begin();
    for (const char *name : names)
    {
        if (member.key() != name)
            return false;
        ++member;
    }
    return true;
}

bool read_text(const Json &value, std::string &out)
{
    if (!value.is_string())
        return false;
    out = value.get<std::string>();
    return true;
}

bool read_number(const Json &value, double &out)
{
    if (!value.is_number())
        return false;
    out = value.get<double>();
    return std::isfinite(out);
}

bool read_whole(const Json &value, uint64_t highest, uint64_t &out)
{
    if (!value.is_number_unsigned())
        return false;
    out = value.get<uint64_t>();
    return out <= highest;
}

bool read_committed(const Json &value, CalibrationCommitted &committed)
{
    if (!members_are(value, {"variant", "extruder", "build", "params"}))
        return false;
    uint64_t extruder = 0;
    if (!read_text(value["variant"], committed.variant) ||
        !read_whole(value["extruder"], uint64_t(INT_MAX), extruder) || !read_text(value["build"], committed.build))
        return false;
    committed.extruder = int(extruder);
    const Json &params = value["params"];
    if (!params.is_array() || params.size() > RUN_PARAMS_CAP)
        return false;
    for (const Json &entry : params)
    {
        CalibrationParamValue param;
        param.edited = true;
        if (members_are(entry, {"id", "value"}))
        {
            if (!read_text(entry["id"], param.id) || !read_number(entry["value"], param.value))
                return false;
        }
        else if (members_are(entry, {"id", "text"}))
        {
            // A committed value is written as text only when it is not a number, so the text is never empty
            if (!read_text(entry["id"], param.id) || !read_text(entry["text"], param.text) || param.text.empty())
                return false;
        }
        else
            return false;
        committed.params.push_back(std::move(param));
    }
    return true;
}

bool read_params(const Json &value, std::vector<CalibrationParamValue> &params)
{
    if (!value.is_array() || value.size() > RUN_PARAMS_CAP)
        return false;
    for (const Json &entry : value)
    {
        CalibrationParamValue param;
        if (!members_are(entry, {"id", "value", "edited"}) || !read_text(entry["id"], param.id) ||
            !read_number(entry["value"], param.value) || !entry["edited"].is_boolean())
            return false;
        param.edited = entry["edited"].get<bool>();
        params.push_back(std::move(param));
    }
    return true;
}

bool read_bands(const Json &value, std::vector<CalibrationRunBand> &bands)
{
    if (!value.is_array() || value.size() > RUN_BANDS_CAP)
        return false;
    for (const Json &entry : value)
    {
        CalibrationRunBand band;
        if (!members_are(entry, {"value", "shown", "start_mm"}) || !read_number(entry["value"], band.value) ||
            !read_text(entry["shown"], band.shown))
            return false;
        const Json &start = entry["start_mm"];
        if (!start.is_null())
        {
            double start_mm = 0.;
            if (!read_number(start, start_mm))
                return false;
            band.start_mm = start_mm;
        }
        bands.push_back(std::move(band));
    }
    return true;
}

// ---- the files --------------------------------------------------------------------------------------------------

std::mutex &lists_mutex()
{
    static std::mutex mutex;
    return mutex;
}

// The three files of one test's list
struct ListFiles
{
    fs::path folder, list, mark, lock;

    ListFiles(const std::string &folder_name, const std::string &test_id)
        : folder(folder_name)
        , list(folder / ("runs_" + test_id + ".jsonl"))
        , mark(folder / ("runs_" + test_id + ".mark"))
        , lock(folder / ("runs_" + test_id + ".lock"))
    {
    }
};

// The two locks of one test's list for as long as the object lives: the mutex keeps two threads of this process apart,
// and the system's lock on the lock file keeps two processes apart. A lock that another process holds is waited for as
// long as a file that another program has open is tried again, or tried once where wait is false. When the lock is not
// held, why returns the reason in one word: lock when another process kept it through every attempt, folder when its
// file could not be made or opened or the system refused the lock.
class ListLock
{
public:
    explicit ListLock(const fs::path &lock_file, bool wait = true) : m_threads(lists_mutex())
    {
        try
        {
            // The system's lock is taken on a file that exists; opened to append, an existing one keeps its bytes
            if (!boost::nowide::ofstream(lock_file.string(), std::ios::binary | std::ios::app))
                return;
            boost::interprocess::file_lock opened(lock_file.c_str());
            m_file.swap(opened);
            const int attempts = wait ? RETRY_ATTEMPTS : 1;
            for (int attempt = 0; attempt < attempts; ++attempt)
            {
                if (attempt != 0)
                    std::this_thread::sleep_for(RETRY_PAUSE);
                if (m_file.try_lock())
                {
                    m_why = nullptr;
                    return;
                }
            }
            m_why = "lock";
        }
        catch (const boost::interprocess::interprocess_exception &)
        {
        }
    }

    ~ListLock()
    {
        if (m_why != nullptr)
            return;
        try
        {
            m_file.unlock();
        }
        catch (const boost::interprocess::interprocess_exception &)
        {
        }
    }

    ListLock(const ListLock &) = delete;
    ListLock &operator=(const ListLock &) = delete;

    // Null while the lock is held
    const char *why() const { return m_why; }

private:
    std::lock_guard<std::mutex> m_threads;
    boost::interprocess::file_lock m_file;
    const char *m_why = "folder";
};

bool folder_made(const fs::path &folder)
{
    boost::system::error_code error;
    fs::create_directories(folder, error);
    return fs::is_directory(folder, error);
}

// What is at a path: nothing, a file, or something that is not a file or cannot be looked at
enum class Standing
{
    Absent,
    File,
    Unreadable
};

Standing standing_of(const fs::path &path)
{
    boost::system::error_code error;
    const fs::file_status status = fs::status(path, error);
    if (status.type() == fs::file_not_found)
        return Standing::Absent;
    if (error || status.type() != fs::regular_file)
        return Standing::Unreadable;
    return Standing::File;
}

std::optional<std::string> whole_file(const fs::path &path)
{
    boost::nowide::ifstream in(path.string(), std::ios::binary);
    if (!in)
        return std::nullopt;
    std::ostringstream text;
    text << in.rdbuf();
    if (in.bad())
        return std::nullopt;
    return text.str();
}

// The text written to a file beside it, then put in its place, so that a reader finds the old text or the new
bool replace_file(const fs::path &path, const std::string &text)
{
    const fs::path temporary = path.string() + ".tmp";
    {
        boost::nowide::ofstream out(temporary.string(), std::ios::binary | std::ios::trunc);
        if (!out)
            return false;
        out.write(text.data(), std::streamsize(text.size()));
        out.flush();
        if (!out)
            return false;
    }
#ifdef _WIN32
    const bool placed = !rename_file(temporary.string(), path.string());
#else
    // rename_file removes the old file before it renames here, which leaves a moment with no file; rename replaces it
    // in one step
    const bool placed = boost::nowide::rename(temporary.string().c_str(), path.string().c_str()) == 0;
#endif
    if (!placed)
    {
        boost::system::error_code ignored;
        fs::remove(temporary, ignored);
        return false;
    }
    return true;
}

bool append_to_file(const fs::path &path, const std::string &text)
{
    boost::nowide::ofstream out(path.string(), std::ios::binary | std::ios::app);
    if (!out)
        return false;
    out.write(text.data(), std::streamsize(text.size()));
    out.flush();
    return bool(out);
}

// Each line of a list's text with its line break, the last one also where the text ends without one
template<typename Visit>
void for_each_line(const std::string &text, Visit &&visit)
{
    for (size_t start = 0; start < text.size();)
    {
        size_t end = text.find('\n', start);
        const size_t next = end == std::string::npos ? text.size() : end + 1;
        if (end == std::string::npos)
            end = text.size();
        std::string_view line(text.data() + start, end - start);
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1);
        visit(line, std::string_view(text.data() + start, next - start));
        start = next;
    }
}

// The run on a line of the test's list; nothing for a line that is not a run or is a run of another test
std::optional<CalibrationRun> run_of_test(std::string_view line, const std::string &test_id)
{
    std::optional<CalibrationRun> run = calibration_run_from_line(line);
    if (run && run->test_id != test_id)
        return std::nullopt;
    return run;
}

// The mark's number: decimal digits, then a line break
std::optional<uint64_t> mark_number(std::string_view text)
{
    if (text.size() >= 2 && text.substr(text.size() - 2) == "\r\n")
        text.remove_suffix(2);
    else if (!text.empty() && text.back() == '\n')
        text.remove_suffix(1);
    if (text.empty() || text.size() > CAL_RUN_FIELD_WIDTH)
        return std::nullopt;
    uint64_t number = 0;
    for (const char c : text)
    {
        if (c < '0' || c > '9')
            return std::nullopt;
        number = number * 10 + uint64_t(c - '0');
    }
    return number;
}

void list_unread(std::string *why, const char *word)
{
    if (why != nullptr)
        *why = word;
    DBG_COUNT_LOAD("CAL_RUN_LIST_UNREAD");
    dbg_log(DBG_ALL, 0., "CALLOCK", "RUN_LIST_UNREAD reason=%s", word);
}

// ---- the run's line in the G-code -------------------------------------------------------------------------------

// True for a line, its line break cut off, that is CAL_RUN_LINE_HEAD followed by ten digits and nothing else; a
// carriage return before the break is allowed
bool is_run_line(std::string_view line)
{
    if (!line.empty() && line.back() == '\r')
        line.remove_suffix(1);
    if (line.size() != CAL_RUN_LINE_HEAD.size() + CAL_RUN_FIELD_WIDTH ||
        line.substr(0, CAL_RUN_LINE_HEAD.size()) != CAL_RUN_LINE_HEAD)
        return false;
    const std::string_view digits = line.substr(CAL_RUN_LINE_HEAD.size());
    return std::all_of(digits.begin(), digits.end(), [](char c) { return c >= '0' && c <= '9'; });
}

enum class FieldSearch
{
    Found,
    Missing,
    ReadFailed
};

// Finds where the ten digits of the first run line are in a stream read from its start, by the same rule as
// calibration_run_field. A line longer than a run line is passed over without being kept.
FieldSearch run_field_in_stream(std::istream &in, uint64_t &field)
{
    const size_t kept = CAL_RUN_LINE_HEAD.size() + CAL_RUN_FIELD_WIDTH + 1;
    std::string prefix;
    bool too_long = false;
    uint64_t line_start = 0;
    uint64_t at = 0;
    std::vector<char> block(64 * 1024);
    for (;;)
    {
        in.read(block.data(), std::streamsize(block.size()));
        const size_t got = size_t(in.gcount());
        if (got == 0)
            break;
        for (size_t i = 0; i < got; ++i, ++at)
        {
            const char c = block[i];
            if (c == '\n')
            {
                if (!too_long && is_run_line(prefix))
                {
                    field = line_start + CAL_RUN_LINE_HEAD.size();
                    return FieldSearch::Found;
                }
                prefix.clear();
                too_long = false;
                line_start = at + 1;
            }
            else if (!too_long)
            {
                if (prefix.size() < kept)
                    prefix.push_back(c);
                else
                    too_long = true;
            }
        }
    }
    if (in.bad())
        return FieldSearch::ReadFailed;
    // The last line, with no line break after it
    if (!too_long && is_run_line(prefix))
    {
        field = line_start + CAL_RUN_LINE_HEAD.size();
        return FieldSearch::Found;
    }
    return FieldSearch::Missing;
}

} // namespace

// ---- the record -------------------------------------------------------------------------------------------------

std::optional<CalibrationRun> calibration_run_record(const Print &print, uint64_t number, const std::string &time_utc,
                                                     const std::string &file_name, const std::string &printer,
                                                     const std::string &filament, const std::string &print_preset)
{
    const CalibrationPtr &calibration = print.model().calibration();
    if (calibration == nullptr)
        return std::nullopt;
    const PrintObject *owned = nullptr;
    for (const PrintObject *object : print.objects())
        if (calibration->owns(object->model_object()->id()))
        {
            owned = object;
            break;
        }
    if (owned == nullptr)
        return std::nullopt;

    const CalibrationRecipe &recipe = calibration->recipe();
    const CalibrationResolved &resolved = calibration->resolved();
    CalibrationRun run;
    run.test_id = calibration_offering_id(recipe);
    run.test_version = recipe.version;
    run.number = number;
    run.time_utc = time_utc;
    run.file_name = file_name;
    run.printer = printer;
    run.filament = filament;
    run.print = print_preset;
    run.swept = resolved.swept;
    run.committed = calibration->committed();
    // The build the run printed with: that of the file's copy the test was resolved with, where the copy names one
    for (const CalibrationRecipeInForce &entry : calibration->file().in_force)
        if (entry.recipe == calibration->recipe_ptr() && !entry.build.empty())
            run.committed.build = entry.build;
    run.params = resolved.params;
    run.layer_height = resolved.layer_height;
    run.first_layer_height = resolved.first_layer_height;

    // A band of a sweep by height starts where the first object the test owns first prints it, its layers listed as
    // the engine lists them before it slices; copies and cells have no start
    std::vector<double> starts;
    if (recipe.sweep.axis == CalibrationAxis::Height)
    {
        std::vector<coordf_t> profile;
        PrintObject::update_layer_height_profile(*owned->model_object(), owned->slicing_parameters(), profile);
        starts = calibration_band_starts(resolved, generate_object_layers(owned->slicing_parameters(), profile));
    }
    for (size_t i = 0; i < resolved.bands.size(); ++i)
    {
        CalibrationRunBand band;
        band.value = resolved.bands[i].value;
        band.shown = resolved.bands[i].shown;
        if (i < starts.size() && !std::isnan(starts[i]))
            band.start_mm = starts[i];
        run.bands.push_back(std::move(band));
    }
    return run;
}

// ---- a run's line -----------------------------------------------------------------------------------------------

std::string calibration_run_line(const CalibrationRun &run)
{
    std::string line = "{\"test\":" + json_text(run.test_id);
    line += ",\"version\":" + json_text(run.test_version);
    line += ",\"run\":" + std::to_string(run.number);
    line += ",\"time\":" + json_text(run.time_utc);
    line += ",\"file\":" + json_text(run.file_name);
    line += ",\"printer\":" + json_text(run.printer);
    line += ",\"filament\":" + json_text(run.filament);
    line += ",\"print\":" + json_text(run.print);
    line += ",\"swept\":" + json_text(run.swept);

    line += ",\"committed\":{\"variant\":" + json_text(run.committed.variant);
    line += ",\"extruder\":" + std::to_string(run.committed.extruder);
    line += ",\"build\":" + json_text(run.committed.build);
    line += ",\"params\":[";
    bool first = true;
    for (const CalibrationParamValue &param : run.committed.params)
    {
        // The resolver reads nothing from an entry that is not edited
        if (!param.edited)
            continue;
        line += first ? "{\"id\":" : ",{\"id\":";
        first = false;
        line += json_text(param.id);
        line += param.text.empty() ? ",\"value\":" + json_number(param.value) : ",\"text\":" + json_text(param.text);
        line += "}";
    }
    line += "]}";

    line += ",\"params\":[";
    for (size_t i = 0; i < run.params.size(); ++i)
    {
        const CalibrationParamValue &param = run.params[i];
        line += i == 0 ? "{\"id\":" : ",{\"id\":";
        line += json_text(param.id);
        line += ",\"value\":" + json_number(param.value);
        line += param.edited ? ",\"edited\":true}" : ",\"edited\":false}";
    }
    line += "]";

    line += ",\"bands\":[";
    for (size_t i = 0; i < run.bands.size(); ++i)
    {
        const CalibrationRunBand &band = run.bands[i];
        line += i == 0 ? "{\"value\":" : ",{\"value\":";
        line += json_number(band.value);
        line += ",\"shown\":" + json_text(band.shown);
        line += ",\"start_mm\":" + (band.start_mm ? json_number(*band.start_mm) : std::string("null"));
        line += "}";
    }
    line += "]";

    line += ",\"layer_height\":" + json_number(run.layer_height);
    line += ",\"first_layer_height\":" + json_number(run.first_layer_height);
    line += "}";
    return line;
}

std::optional<CalibrationRun> calibration_run_from_line(std::string_view line)
{
    // The caps that bound the parse are tested on the text before it is parsed
    if (line.size() > RUN_LINE_CAP || json_nesting_depth(line) > RUN_LINE_DEPTH)
        return std::nullopt;

    // The parsed object keeps one of two members of one name, so the names are counted as they are read
    bool repeated = false;
    std::vector<size_t> names;
    Json root;
    try
    {
        root = Json::parse(
            line.begin(), line.end(),
            [&repeated, &names](int, Json::parse_event_t event, Json &parsed)
            {
                switch (event)
                {
                case Json::parse_event_t::object_start:
                    names.push_back(0);
                    break;
                case Json::parse_event_t::key:
                    if (!names.empty())
                        ++names.back();
                    break;
                case Json::parse_event_t::object_end:
                    if (!names.empty())
                    {
                        if (names.back() != parsed.size())
                            repeated = true;
                        names.pop_back();
                    }
                    break;
                default:
                    break;
                }
                return true;
            },
            false);
    }
    catch (const Json::exception &)
    {
        return std::nullopt;
    }
    if (root.is_discarded() || repeated)
        return std::nullopt;

    if (!members_are(root, {"test", "version", "run", "time", "file", "printer", "filament", "print", "swept",
                            "committed", "params", "bands", "layer_height", "first_layer_height"}))
        return std::nullopt;
    CalibrationRun run;
    try
    {
        if (!read_text(root["test"], run.test_id) || !read_text(root["version"], run.test_version) ||
            !read_whole(root["run"], MAX_RUN_NUMBER, run.number) || run.number == 0 ||
            !read_text(root["time"], run.time_utc) || !read_text(root["file"], run.file_name) ||
            !read_text(root["printer"], run.printer) || !read_text(root["filament"], run.filament) ||
            !read_text(root["print"], run.print) || !read_text(root["swept"], run.swept) ||
            !read_committed(root["committed"], run.committed) || !read_params(root["params"], run.params) ||
            !read_bands(root["bands"], run.bands) || !read_number(root["layer_height"], run.layer_height) ||
            !read_number(root["first_layer_height"], run.first_layer_height))
            return std::nullopt;
    }
    catch (const Json::exception &)
    {
        return std::nullopt;
    }
    return run;
}

// ---- the lists --------------------------------------------------------------------------------------------------

std::optional<uint64_t> calibration_runs_take_number(const std::string &folder, const std::string &test_id,
                                                     std::string *why)
{
    if (!is_test_id(test_id))
        return failed<std::optional<uint64_t>>(why, "folder", std::nullopt);
    const ListFiles files(folder, test_id);
    if (!folder_made(files.folder))
        return failed<std::optional<uint64_t>>(why, "folder", std::nullopt);
    const ListLock lock(files.lock);
    if (lock.why() != nullptr)
        return failed<std::optional<uint64_t>>(why, lock.why(), std::nullopt);

    uint64_t highest = 0;
    switch (standing_of(files.mark))
    {
    case Standing::Absent:
        break;
    case Standing::Unreadable:
        return failed<std::optional<uint64_t>>(why, "read", std::nullopt);
    case Standing::File:
    {
        const std::optional<std::string> text = whole_file(files.mark);
        const std::optional<uint64_t> mark = text ? mark_number(*text) : std::nullopt;
        // A mark that cannot be read could be under a number taken before, which must not come back
        if (!mark)
            return failed<std::optional<uint64_t>>(why, "read", std::nullopt);
        highest = *mark;
        break;
    }
    }
    switch (standing_of(files.list))
    {
    case Standing::Absent:
        break;
    case Standing::Unreadable:
        return failed<std::optional<uint64_t>>(why, "read", std::nullopt);
    case Standing::File:
    {
        const std::optional<std::string> text = whole_file(files.list);
        if (!text)
            return failed<std::optional<uint64_t>>(why, "read", std::nullopt);
        for_each_line(*text,
                      [&](std::string_view line, std::string_view)
                      {
                          if (const std::optional<CalibrationRun> run = run_of_test(line, test_id))
                              highest = std::max(highest, run->number);
                      });
        break;
    }
    }
    // Past ten digits no number can be written into the G-code, and the mark is left as it is
    if (highest >= MAX_RUN_NUMBER)
        return failed<std::optional<uint64_t>>(why, "digits", std::nullopt);
    const uint64_t next = highest + 1;
    if (!replace_file(files.mark, std::to_string(next) + "\n"))
        return failed<std::optional<uint64_t>>(why, "write", std::nullopt);
    return next;
}

bool calibration_runs_append(const std::string &folder, const CalibrationRun &run, std::string *why)
{
    if (!is_test_id(run.test_id))
        return failed(why, "folder", false);
    const std::string line = calibration_run_line(run);
    // A line that would not read back as a run is not written, because loading the list would pass over it
    if (!calibration_run_from_line(line))
        return failed(why, "record", false);
    const ListFiles files(folder, run.test_id);
    if (!folder_made(files.folder))
        return failed(why, "folder", false);
    const ListLock lock(files.lock);
    if (lock.why() != nullptr)
        return failed(why, lock.why(), false);

    std::string text;
    switch (standing_of(files.list))
    {
    case Standing::Absent:
        break;
    case Standing::Unreadable:
        return failed(why, "read", false);
    case Standing::File:
    {
        std::optional<std::string> read = whole_file(files.list);
        if (!read)
            return failed(why, "read", false);
        text = std::move(*read);
        break;
    }
    }
    bool held = false;
    for_each_line(text,
                  [&](std::string_view existing, std::string_view)
                  {
                      if (!held)
                          if (const std::optional<CalibrationRun> listed = run_of_test(existing, run.test_id))
                              held = listed->number == run.number;
                  });
    if (held)
        return true;
    // A last line cut short keeps a line of its own, so the new run does not join it
    std::string added = !text.empty() && text.back() != '\n' ? "\n" : "";
    added += line + "\n";
    if (!append_to_file(files.list, added))
        return failed(why, "write", false);
    return true;
}

std::vector<CalibrationRun> calibration_runs_load(const std::string &folder, const std::string &test_id,
                                                  std::string *why, bool wait)
{
    if (!is_test_id(test_id))
    {
        list_unread(why, "folder");
        return {};
    }
    const ListFiles files(folder, test_id);
    // With no lock file no process has written the list, and nothing is made for it
    if (standing_of(files.list) == Standing::Absent && standing_of(files.lock) == Standing::Absent)
        return {};
    // Read under the lock, so that a line another process is appending is never read half written, and a list another
    // process is putting in place is found
    const ListLock lock(files.lock, wait);
    if (lock.why() != nullptr)
    {
        // A caller that does not wait tries again later and counts a long wait itself, so the lock is not counted here
        if (!wait && std::string_view(lock.why()) == "lock")
        {
            if (why != nullptr)
                *why = lock.why();
            return {};
        }
        list_unread(why, lock.why());
        return {};
    }
    const Standing list = standing_of(files.list);
    if (list == Standing::Absent)
        return {};
    const std::optional<std::string> text = list == Standing::File ? whole_file(files.list) : std::nullopt;
    if (!text)
    {
        list_unread(why, "read");
        return {};
    }
    std::vector<CalibrationRun> runs;
    for_each_line(*text,
                  [&](std::string_view line, std::string_view)
                  {
                      if (std::optional<CalibrationRun> run = run_of_test(line, test_id))
                          runs.push_back(std::move(*run));
                      else
                          DBG_COUNT_LOAD("CAL_RUN_LINE_SKIPPED");
                  });
    return runs;
}

void calibration_runs_list_unread(const char *word)
{
    list_unread(nullptr, word);
}

bool calibration_runs_delete(const std::string &folder, const std::string &test_id, uint64_t number, std::string *why)
{
    if (!is_test_id(test_id))
        return failed(why, "folder", false);
    const ListFiles files(folder, test_id);
    // With no lock file no process has written the list, so it contains no run and nothing is made for it
    if (standing_of(files.list) == Standing::Absent && standing_of(files.lock) == Standing::Absent)
        return true;
    const ListLock lock(files.lock);
    if (lock.why() != nullptr)
        return failed(why, lock.why(), false);
    std::string text;
    switch (standing_of(files.list))
    {
    case Standing::Absent:
        return true;
    case Standing::Unreadable:
        return failed(why, "read", false);
    case Standing::File:
    {
        std::optional<std::string> read = whole_file(files.list);
        if (!read)
            return failed(why, "read", false);
        text = std::move(*read);
        break;
    }
    }
    // Every other line stays as it is, lines that are not runs among them
    std::string kept;
    bool removed = false;
    for_each_line(text,
                  [&](std::string_view line, std::string_view whole)
                  {
                      const std::optional<CalibrationRun> run = run_of_test(line, test_id);
                      if (run && run->number == number)
                          removed = true;
                      else
                          kept.append(whole);
                  });
    if (!removed)
        return true;
    if (!replace_file(files.list, kept))
        return failed(why, "write", false);
    return true;
}

std::vector<CalibrationRun> calibration_runs_shown(const std::vector<CalibrationRun> &runs, const std::string &printer,
                                                   const std::string &filament)
{
    // Newest by number, which only rises; of two runs that share one the later line of the list first
    std::vector<CalibrationRun> shown;
    for (auto run = runs.rbegin(); run != runs.rend(); ++run)
        if (run->printer == printer && run->filament == filament)
            shown.push_back(*run);
    std::stable_sort(shown.begin(), shown.end(),
                     [](const CalibrationRun &a, const CalibrationRun &b) { return a.number > b.number; });
    return shown;
}

std::string calibration_run_cause_text(std::string_view word)
{
    if (word == "folder")
        return _u8L("The folder where runs are saved could not be created. Check that the disk is not full and the "
                    "configuration folder is not read-only.");
    if (word == "lock")
        return _u8L("Another preFlight window is using the list. Try again in a moment.");
    if (word == "read")
        return _u8L("The file where runs are saved could not be read. It may be damaged.");
    if (word == "write")
        return _u8L("The file where runs are saved could not be written. Check that the disk is not full.");
    if (word == "line")
        return _u8L("A script that edits the G-code removed the run number.");
    if (word == "digits" || word == "record")
        return _u8L("The test still prints normally, but you will not be able to look up or restore this run's "
                    "settings later.");
    // A guard: every word a function of the runs sets in why has its sentence
    const std::string token = calibration_token(word);
    DBG_COUNT_LOAD("CAL_RUN_CAUSE_TEXT_MISSING");
    dbg_log(DBG_ALL, 0., "CALLOCK", "RUN_CAUSE_TEXT_MISSING word=%s", token.c_str());
    return token;
}

// ---- the number in the G-code and in the file name --------------------------------------------------------------

std::string calibration_gcode_mark(const Calibration &calibration)
{
    // As tokens, so that nothing from the recipe but its id, its object's number and its version reaches the G-code,
    // and those only in the characters a token allows
    const CalibrationRecipe &recipe = calibration.recipe();
    return ";CAL test=" + calibration_token(calibration_offering_id(recipe)) +
           " version=" + calibration_token(recipe.version) + "\n" + std::string(CAL_RUN_LINE_HEAD) +
           std::string(CAL_RUN_FIELD_WIDTH, '0') + "\n";
}

std::optional<size_t> calibration_run_field(std::string_view text)
{
    for (size_t start = 0; start < text.size();)
    {
        size_t end = text.find('\n', start);
        if (end == std::string_view::npos)
            end = text.size();
        if (is_run_line(text.substr(start, end - start)))
            return start + CAL_RUN_LINE_HEAD.size();
        start = end + 1;
    }
    return std::nullopt;
}

uint64_t calibration_run_in(std::string_view text)
{
    const std::optional<size_t> field = calibration_run_field(text);
    if (!field)
        return 0;
    uint64_t number = 0;
    for (const char c : text.substr(*field, CAL_RUN_FIELD_WIDTH))
        number = number * 10 + uint64_t(c - '0');
    return number;
}

std::string calibration_run_digits(uint64_t number)
{
    if (number == 0 || number > MAX_RUN_NUMBER)
        return {};
    const std::string digits = std::to_string(number);
    return std::string(CAL_RUN_FIELD_WIDTH - digits.size(), '0') + digits;
}

bool calibration_stamp_run_file(const std::string &path, uint64_t number, std::string *why)
{
    const std::string digits = calibration_run_digits(number);
    if (digits.empty())
        return failed(why, "digits", false);
    if (standing_of(fs::path(path)) != Standing::File)
        return failed(why, "open", false);
    // Opened to read and write in place: nothing is cut and nothing is added
    boost::nowide::fstream file;
    for (int attempt = 0; attempt < RETRY_ATTEMPTS; ++attempt)
    {
        if (attempt != 0)
            std::this_thread::sleep_for(RETRY_PAUSE);
        file.open(path, std::ios::in | std::ios::out | std::ios::binary);
        if (file.is_open())
            break;
        file.clear();
    }
    if (!file.is_open())
        return failed(why, "open", false);
    uint64_t field = 0;
    switch (run_field_in_stream(file, field))
    {
    case FieldSearch::Found:
        break;
    case FieldSearch::Missing:
        return failed(why, "line", false);
    case FieldSearch::ReadFailed:
        return failed(why, "open", false);
    }
    file.clear();
    file.seekp(std::streamoff(field));
    file.write(digits.data(), std::streamsize(digits.size()));
    file.flush();
    const bool written = bool(file);
    file.close();
    if (!written || file.fail())
        return failed(why, "write", false);
    return true;
}

std::string calibration_run_file_name(const std::string &file_name, uint64_t number)
{
    const std::string suffix = (number < 10 ? "_run0" : "_run") + std::to_string(number);
    const size_t separator = file_name.find_last_of("/\\");
    const size_t name_start = separator == std::string::npos ? 0 : separator + 1;
    const size_t dot = file_name.rfind('.');
    // A dot at the start of the name, or in the folder part of the path, does not begin an extension
    if (dot == std::string::npos || dot <= name_start)
        return file_name + suffix;
    return file_name.substr(0, dot) + suffix + file_name.substr(dot);
}

// ---- Restore ----------------------------------------------------------------------------------------------------

CalibrationRestored calibration_restore(const std::shared_ptr<const CalibrationRecipe> &file,
                                        const DynamicPrintConfig &presets, const CalibrationCommitted &now,
                                        const CalibrationRun &run, size_t extruder_count)
{
    // The run is held to the file's own recipe first, so that the values of another build of the file come back with
    // that build
    const CalibrationRecipe &recipe = *file;
    CalibrationRestored restored;
    std::vector<std::string> met;
    std::vector<std::string> params_out;
    for (const CalibrationParamValue &param : run.params)
    {
        // When the run has an id twice, its first entry decides
        if (std::find(met.begin(), met.end(), param.id) != met.end())
            continue;
        met.push_back(param.id);
        const bool hidden = std::any_of(recipe.params.begin(), recipe.params.end(),
                                        [&param](const CalibrationParam &entry)
                                        { return entry.id == param.id && entry.type == CalibrationParamType::Hidden; });
        // A hidden parameter is computed at every resolve: an entry the run did not edit is passed over, and an edited
        // one is left out, as no row of the window could put it back to its default
        if (hidden && !param.edited)
            continue;
        if (!calibration_has_parameter(recipe, param.id) || hidden)
        {
            params_out.push_back(param.id);
            continue;
        }
        CalibrationParamValue value;
        value.id = param.id;
        value.value = param.value;
        value.edited = true;
        restored.committed.params.push_back(std::move(value));
    }

    // Where the printer's Extruder type chooses the variant, a committed one would stop the fields from following the
    // setting. Every parameter came back as an edit above, so the run's values all return without it.
    const std::string &variant = run.committed.variant;
    const bool recipe_has_it = std::any_of(recipe.variants.begin(), recipe.variants.end(),
                                           [&variant](const CalibrationVariant &entry) { return entry.id == variant; });
    bool variant_out = false;
    if (calibration_variants_by_extruder_type(recipe))
        restored.committed.variant.clear();
    else if (variant.empty() || recipe_has_it)
        restored.committed.variant = variant;
    else
        variant_out = true;

    bool extruder_out = false;
    if (run.committed.extruder >= 0 && size_t(run.committed.extruder) < extruder_count)
        restored.committed.extruder = run.committed.extruder;
    else
    {
        restored.committed.extruder = now.extruder;
        extruder_out = true;
    }

    // The run's build is kept where an entry of the file's by_flavor has it
    const std::string &build = run.committed.build;
    const bool file_has_build = std::any_of(recipe.in_force.begin(), recipe.in_force.end(),
                                            [&build](const CalibrationRecipeInForce &entry)
                                            { return entry.build == build; });
    bool build_out = false;
    if (!build.empty() && file_has_build)
        restored.committed.build = build;
    else if (!build.empty())
        build_out = true;

    // Then the recipe in force for the presets and the result: a value it does not read is left out, and so is a build
    // its copy of the file does not name. A file with no copies is its own recipe in force.
    const std::shared_ptr<const CalibrationRecipe> in_force = calibration_recipe_in_force(file, presets,
                                                                                          restored.committed);
    if (in_force != nullptr && in_force != file)
    {
        std::vector<CalibrationParamValue> &params = restored.committed.params;
        for (auto param = params.begin(); param != params.end();)
        {
            if (calibration_has_parameter(*in_force, param->id))
                ++param;
            else
            {
                params_out.push_back(param->id);
                param = params.erase(param);
            }
        }
        const auto copy = std::find_if(recipe.in_force.begin(), recipe.in_force.end(),
                                       [&in_force](const CalibrationRecipeInForce &entry)
                                       { return entry.recipe == in_force; });
        if (!restored.committed.build.empty() &&
            (copy == recipe.in_force.end() || copy->build != restored.committed.build))
        {
            restored.committed.build.clear();
            build_out = true;
        }
    }

    // What was left out: the parameters in the run's order, then the variant, the extruder and the build
    for (const std::string &id : met)
        if (std::find(params_out.begin(), params_out.end(), id) != params_out.end())
            restored.left_out.push_back({CalibrationLeftOutKind::Parameter, id});
    if (variant_out)
        restored.left_out.push_back({CalibrationLeftOutKind::Variant, {}});
    if (extruder_out)
        restored.left_out.push_back({CalibrationLeftOutKind::Extruder, {}});
    if (build_out)
        restored.left_out.push_back({CalibrationLeftOutKind::Build, {}});
    return restored;
}

std::string calibration_left_out_token(const CalibrationLeftOut &entry)
{
    switch (entry.kind)
    {
    case CalibrationLeftOutKind::Variant:
        return "variant";
    case CalibrationLeftOutKind::Extruder:
        return "extruder";
    case CalibrationLeftOutKind::Build:
        return "build";
    case CalibrationLeftOutKind::Parameter:
        break;
    }
    return calibration_token(entry.id);
}

// ---- a band read by its number ----------------------------------------------------------------------------------

namespace
{

// The value to enter for a band, worked out by read.expr: value is the band's value and every other name a parameter
// the run recorded as a number, so that a run's value never moves when the presets or the open test change. Nothing,
// counted with its reason, where a name has no such value in the run or the result is not finite.
std::optional<double> read_out(const CalibrationNumber &expr, const CalibrationRun &run, const CalibrationRunBand &band,
                               int count)
{
    std::optional<double> value;
    std::string missing;
    if (!expr.is_expression())
        value = expr.literal;
    else if (expr.expr != nullptr)
    {
        const CalibrationExprLookup lookup = [&](std::string_view name, int index) -> std::optional<double>
        {
            if (index == -1 && name == "value")
                return band.value;
            if (index == -1)
                for (const CalibrationParamValue &param : run.params)
                    if (param.id == name && param.text.empty())
                        return param.value;
            missing = std::string(name);
            return std::nullopt;
        };
        value = evaluate_calibration_expr(*expr.expr, lookup);
    }
    if (value && std::isfinite(*value))
        return value;
    // A run recorded before a parameter existed, or a value the expression cannot work out: no value is shown
    DBG_COUNT_LOAD("CAL_READ_OUT_NOT_FINITE");
    dbg_log(DBG_ALL, 0., "CALLOCK", "READ_OUT_NOT_FINITE band=%d reason=%s name=%s", count,
            !missing.empty()                               ? "name"
            : expr.is_expression() && expr.expr == nullptr ? "unparsed"
                                                           : "value",
            calibration_token(missing).c_str());
    return std::nullopt;
}

} // namespace

std::optional<CalibrationCountRead> calibration_read_by_count(const CalibrationRecipe &recipe,
                                                              const CalibrationRun &run, int count)
{
    if (count < 1 || size_t(count) > run.bands.size())
        return std::nullopt;
    const CalibrationRunBand &band = run.bands[size_t(count) - 1];
    CalibrationCountRead read;
    read.shown = band.shown;
    if (recipe.sweep.display)
        read.unit = recipe.sweep.display->unit;
    read.last = size_t(count) == run.bands.size();
    if (recipe.read.expr)
        read.derived = read_out(*recipe.read.expr, run, band, count);
    return read;
}

} // namespace Luminary
