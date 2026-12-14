///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "CalibrationWindow.hpp"

#include "GLCanvas3D.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "ImGuiPureWrap.hpp"
#include "ImGuiWrapper.hpp"
#include "Plater.hpp"
#include "Theme.hpp"
#include "ThemePalette.hpp"
#include "format.hpp"

#include "luminary/core/diagnostics/DebugCounters.hpp"
#ifdef PREFLIGHT_TEST_HOOKS
#include "luminary/platform/instance/InstanceMessage.hpp"
#endif

#include <imgui/imgui.h>
#include <imgui/imgui_internal.h>
#include <imgui/imgui_stdlib.h>

#include <wx/datetime.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <locale>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace DSKY
{
using namespace Luminary;

namespace
{

// The window's name for ImGui: fixed, and no text of a recipe
constexpr const char *WINDOW_NAME = "##calibration_window";
// The window's distance from the scene's edges at its opening place, at 100 percent scale
constexpr float OPENING_MARGIN = 10.f;
#ifdef _WIN32
// The font's size the width and the opening margin are given for, in pixels: 1.5 times an em of 11
constexpr float DESIGN_FONT_SIZE = 16.5f;
#endif
// The share of a palette colour laid over the window's background, as the notifications lay theirs
constexpr float NOTIFICATION_SHARE = 0.55f;
// Frames the window asks for in a row while its size settles after its rows changed
constexpr int SETTLE_FRAMES = 4;
// A number field's width, the widest unit column beside it and a tooltip's width, in font sizes
constexpr float FIELD_WIDTH = 4.5f;
constexpr float UNIT_WIDTH_MAX = 4.f;
constexpr float TOOLTIP_WIDTH = 20.f;

// ---- names of the rows' values ----------------------------------------------------------------

const char *kind_name(CalibrationRowKind kind)
{
    switch (kind)
    {
    case CalibrationRowKind::Title:
        return "Title";
    case CalibrationRowKind::Warning:
        return "Warning";
    case CalibrationRowKind::Notice:
        return "Notice";
    case CalibrationRowKind::Choice:
        return "Choice";
    case CalibrationRowKind::Number:
        return "Number";
    case CalibrationRowKind::Switch:
        return "Switch";
    case CalibrationRowKind::Derived:
        return "Derived";
    case CalibrationRowKind::Requirement:
        return "Requirement";
    case CalibrationRowKind::Generated:
        return "Generated";
    case CalibrationRowKind::Text:
        return "Text";
    case CalibrationRowKind::Run:
        return "Run";
    case CalibrationRowKind::More:
        return "More";
    case CalibrationRowKind::Heading:
        return "Heading";
    }
    return "unknown";
}

// Every kind has a drawing. The switch has no default, so a kind added later must be answered here; a row whose kind
// answers false is counted where the rows are taken
bool has_drawing(CalibrationRowKind kind)
{
    switch (kind)
    {
    case CalibrationRowKind::Title:
    case CalibrationRowKind::Warning:
    case CalibrationRowKind::Notice:
    case CalibrationRowKind::Choice:
    case CalibrationRowKind::Number:
    case CalibrationRowKind::Switch:
    case CalibrationRowKind::Derived:
    case CalibrationRowKind::Requirement:
    case CalibrationRowKind::Generated:
    case CalibrationRowKind::Text:
    case CalibrationRowKind::Run:
    case CalibrationRowKind::More:
    case CalibrationRowKind::Heading:
        return true;
    }
    return false;
}

std::string joined(const std::vector<CalibrationRowPart> &parts)
{
    std::string text;
    for (const CalibrationRowPart &part : parts)
        text += part.text;
    return text;
}

// ---- one frame ----------------------------------------------------------------------------------

// What a row drew, in screen pixels
struct RowBox
{
    float x0 = FLT_MAX, y0 = FLT_MAX, x1 = -FLT_MAX, y1 = -FLT_MAX;

    void add(const ImVec2 &min, const ImVec2 &max)
    {
        x0 = std::min(x0, min.x);
        y0 = std::min(y0, min.y);
        x1 = std::max(x1, max.x);
        y1 = std::max(y1, max.y);
    }
    void add_item() { add(ImGui::GetItemRectMin(), ImGui::GetItemRectMax()); }
    bool empty() const { return x0 > x1; }
};

// A run of a line's text: plain where link is -1, else a link by its index into the row's links
struct LineSpan
{
    const char *begin = nullptr;
    const char *end = nullptr;
    int link = -1;
};

// A run of a line as it is laid out, from the line's top left
struct LinePiece
{
    const char *begin = nullptr;
    const char *end = nullptr;
    int link = -1;
    float x = 0.f, y = 0.f, width = 0.f;
};

// A place in the pieces laid out: the piece's index and a character inside it; at is null for no place
struct LinePlace
{
    size_t piece = 0;
    const char *at = nullptr;
};

struct WindowFrame
{
    const CalibrationWindowState &state;
    std::map<std::string, int> &widget_ids;
    std::vector<CalibrationWindowEvent> events; // in the order the user's acts were drawn
    std::map<std::string, CalibrationRect> drawn;
    std::vector<std::string> label_above;
    ImVec2 visible_min{0.f, 0.f}, visible_max{0.f, 0.f}; // the part of the rows the window shows
    float field_width = 0.f, unit_width = 0.f;
    std::string focus;        // the row whose field takes the keyboard
    bool step_held = false;   // a step button is down
    ImGuiID last_field = 0;   // the field active in the last frame
    std::string last_text;    // and the text its InputText left in the buffer
    ImGuiID active_field = 0; // the field active in this frame, its text and its rectangle
    std::string active_text;
    ImVec2 active_min{0.f, 0.f}, active_max{0.f, 0.f};
    ImU32 text_colour = 0, dim_colour = 0, link_colour = 0, hover_colour = 0, warning_colour = 0, error_colour = 0;
#ifdef PREFLIGHT_TEST_HOOKS
    // Each Number row's text field and each Switch row's box, cut to the rows' view, by its id
    std::map<std::string, CalibrationRect> fields;
    std::map<std::string, float> label_top; // the top of each drawn label's first line, by its row's id
    std::vector<std::string> bar;           // the rows that drew a line over a background
    std::vector<std::string> reset;         // the rows that drew their reset arrow
#endif
};

#ifdef PREFLIGHT_TEST_HOOKS
// The row's id in the list once
void note_row(std::vector<std::string> &list, const std::string &id)
{
    if (std::find(list.begin(), list.end(), id) == list.end())
        list.push_back(id);
}

bool noted(const std::vector<std::string> &list, const std::string &id)
{
    return std::find(list.begin(), list.end(), id) != list.end();
}
#endif

CalibrationWindowEvent window_event(CalibrationWindowEventKind kind, const std::string &id = {})
{
    CalibrationWindowEvent event;
    event.kind = kind;
    event.id = id;
    return event;
}

// A widget identity for the row that no text of the row can change: "###" in a string resets ImGui's hash
int widget_id(WindowFrame &frame, const std::string &row_id)
{
    return frame.widget_ids.try_emplace(row_id, int(frame.widget_ids.size()) + 1).first->second;
}

ImVec4 colour_of(const wxColour &colour)
{
    return ImVec4(colour.Red() / 255.f, colour.Green() / 255.f, colour.Blue() / 255.f, 1.f);
}

// The window's background with a palette colour laid over it at the notifications' share
ImU32 tinted_background(const wxColour &colour)
{
    ImVec4 back = ImGui::GetStyleColorVec4(ImGuiCol_WindowBg);
    const ImVec4 over = colour_of(colour);
    back.x += (over.x - back.x) * NOTIFICATION_SHARE;
    back.y += (over.y - back.y) * NOTIFICATION_SHARE;
    back.z += (over.z - back.z) * NOTIFICATION_SHARE;
    return ImGui::GetColorU32(back);
}

bool key_pressed(ImGuiKey key)
{
    return ImGui::IsKeyPressed(ImGui::GetKeyIndex(key), false);
}

// Lets digits, a sign and the two decimal separators into a number field, and a percent sign where the user data says
// the field takes one
int number_filter(ImGuiInputTextCallbackData *data)
{
    const ImWchar c = data->EventChar;
    const bool percent = data->UserData != nullptr && *static_cast<const bool *>(data->UserData);
    const bool kept = (c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.' || c == ',' || (percent && c == '%');
    return kept ? 0 : 1;
}

// A record's time, "2026-11-23T16:40:05Z", as a moment; nothing for a text of another form or a date that is none
std::optional<wxDateTime> record_time(const std::string &time_utc)
{
    const auto digits = [&time_utc](size_t at, size_t count, int &value)
    {
        value = 0;
        for (size_t i = at; i < at + count; ++i)
        {
            if (time_utc[i] < '0' || time_utc[i] > '9')
                return false;
            value = value * 10 + (time_utc[i] - '0');
        }
        return true;
    };
    int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
    const bool form = time_utc.size() == 20 && time_utc[4] == '-' && time_utc[7] == '-' && time_utc[10] == 'T' &&
                      time_utc[13] == ':' && time_utc[16] == ':' && time_utc[19] == 'Z' && digits(0, 4, year) &&
                      digits(5, 2, month) && digits(8, 2, day) && digits(11, 2, hour) && digits(14, 2, minute) &&
                      digits(17, 2, second);
    if (!form || month < 1 || month > 12 || hour > 23 || minute > 59 || second > 59 || day < 1 ||
        day > int(wxDateTime::GetNumberOfDays(wxDateTime::Month(month - 1), year)))
        return std::nullopt;
    wxDateTime moment(wxDateTime::wxDateTime_t(day), wxDateTime::Month(month - 1), year, wxDateTime::wxDateTime_t(hour),
                      wxDateTime::wxDateTime_t(minute), wxDateTime::wxDateTime_t(second));
    if (!moment.IsValid())
        return std::nullopt;
    moment.MakeFromTimezone(wxDateTime::UTC);
    return moment;
}

// A record's time in the user's own date and time form; the text as stored where it is not of the record's form
std::string local_time_text(const std::string &time_utc)
{
    const std::optional<wxDateTime> moment = record_time(time_utc);
    return moment.has_value() ? std::string(moment->Format("%x %X").ToUTF8().data()) : time_utc;
}

// ---- lines ----------------------------------------------------------------------------------------

std::vector<LineSpan> spans_of(const std::vector<CalibrationRowPart> &parts)
{
    std::vector<LineSpan> spans;
    for (const CalibrationRowPart &part : parts)
        spans.push_back({part.text.data(), part.text.data() + part.text.size(), part.link});
    return spans;
}

std::vector<LineSpan> span_of(const std::string &text)
{
    return {{text.data(), text.data() + text.size(), -1}};
}

// The spans' width on one line
float line_width(const std::vector<LineSpan> &spans)
{
    float width = 0.f;
    for (const LineSpan &span : spans)
        width += ImGui::CalcTextSize(span.begin, span.end).x;
    return width;
}

// The length in bytes of the opening bracket that text ends with: ( [ { or the full-width form of one, which the
// Chinese and Japanese catalogs write. 0 where text ends with none.
size_t opening_bracket_at_end(const char *begin, const char *end)
{
    static const char *const brackets[] = {"(", "[", "{", "\xEF\xBC\x88", "\xEF\xBC\xBB", "\xEF\xBD\x9B"};
    for (const char *bracket : brackets)
    {
        const size_t length = std::strlen(bracket);
        if (size_t(end - begin) >= length && std::memcmp(end - length, bracket, length) == 0)
            return length;
    }
    return 0;
}

// True where text starts with a closing bracket or a punctuation mark: ) ] } . , : ; ! ? or the full-width ) ] } and
// the full-width full stop, comma, colon and semicolon
bool closing_mark_at_start(const char *begin, const char *end)
{
    static const char *const marks[] = {")",
                                        "]",
                                        "}",
                                        ".",
                                        ",",
                                        ":",
                                        ";",
                                        "!",
                                        "?",
                                        "\xEF\xBC\x89",
                                        "\xEF\xBC\xBD",
                                        "\xEF\xBD\x9D",
                                        "\xE3\x80\x82",
                                        "\xEF\xBC\x8C",
                                        "\xEF\xBC\x9A",
                                        "\xEF\xBC\x9B"};
    for (const char *mark : marks)
    {
        const size_t length = std::strlen(mark);
        if (size_t(end - begin) >= length && std::memcmp(begin, mark, length) == 0)
            return true;
    }
    return false;
}

// The spans laid out word by word across width: a word that does not fit on its line starts the next, and a word
// wider than the width is broken where it reaches the edge. A piece is a run, the words of one span that stand side
// by side on one line with the blanks between them, so a link is one piece a line and the font spaces its words. Where
// no blank stands between two spans, two breaks are never made there: after an opening bracket that ends a span, and
// before a closing bracket or a punctuation mark that starts one. Where the next span's first word does not fit, the
// bracket, or the word before the mark, moves to the next line with it, together with anything it is kept with in
// the same way. The answer is the lines' height, 0 for no text.
float lay_out(const std::vector<LineSpan> &spans, float width, std::vector<LinePiece> &pieces)
{
    pieces.clear();
    const ImFont *font = ImGui::GetFont();
    const float font_size = ImGui::GetFontSize();
    const float font_scale = font_size / font->FontSize;
    const float line = ImGui::GetTextLineHeight();
    const float space_width = font->GetCharAdvance(ImWchar(' ')) * font_scale;
    // Unrounded, as the font advances when it draws
    const auto measure = [font, font_size](const char *begin, const char *end)
    {
        return font->CalcTextSizeA(font_size, FLT_MAX, 0.f, begin, end).x;
    };
    float x = 0.f, y = 0.f, space = 0.f;
    bool any = false;
    // The run that is open on the current line
    bool open = false;
    LinePiece run;
    const auto close_run = [&]()
    {
        if (open)
            pieces.push_back(run);
        open = false;
    };
    const auto new_line = [&]()
    {
        close_run();
        x = 0.f;
        y += line;
        space = 0.f;
    };
    // What the next span's first word stays with when no blank stands between them: the opening bracket that the span
    // before ends with, and the start of that span's last word, for a word that starts with a closing mark. Where the
    // bracket or the word starts its own span and was kept with the span before it, the place is the one it was kept
    // with. Both are empty where the span before ends with a blank, and the bracket's is empty where it ends with no
    // bracket.
    LinePlace tail_word, tail_bracket;
    // Everything from place to the end of the pieces put at the start of a new line, the pieces keeping their places
    // beside each other. Not where it starts its line already, which gains no room, nor where it is not on the
    // current line, which only a word wider than the line leaves. The answer is where it now starts.
    const auto carry = [&](const LinePlace &place) -> LinePlace
    {
        if (place.piece >= pieces.size())
            return place;
        const LinePiece first = pieces[place.piece];
        const float start_x = first.x + measure(first.begin, place.at);
        if (start_x <= 0.f || first.y != y)
            return place;
        const float carried_x = x - start_x;
        std::vector<LinePiece> moved{{place.at, first.end, first.link, 0.f, 0.f, measure(place.at, first.end)}};
        for (size_t k = place.piece + 1; k < pieces.size(); ++k)
        {
            moved.push_back(pieces[k]);
            moved.back().x -= start_x;
        }
        pieces.resize(place.piece + 1);
        const char *kept_end = place.at;
        while (kept_end > first.begin && kept_end[-1] == ' ')
            --kept_end;
        if (kept_end == first.begin)
            pieces.pop_back();
        else
        {
            pieces.back().end = kept_end;
            pieces.back().width = measure(first.begin, kept_end);
        }
        new_line();
        const LinePlace now{pieces.size(), place.at};
        for (LinePiece &piece : moved)
        {
            piece.y = y;
            pieces.push_back(piece);
        }
        x = carried_x;
        return now;
    };
    for (const LineSpan &span : spans)
    {
        close_run();
        // An empty span lays out nothing and leaves the end of the span before it to the span after it
        if (span.begin == span.end)
            continue;
        // What this span's first word stays with where no blank stands between them; no place where it stays with
        // nothing
        LinePlace glue;
        if (tail_word.at != nullptr && *span.begin != ' ' && *span.begin != '\n')
            glue = tail_bracket.at != nullptr                    ? tail_bracket
                   : closing_mark_at_start(span.begin, span.end) ? tail_word
                                                                 : LinePlace();
        bool glued = glue.at != nullptr;
        const char *s = span.begin;
        while (s < span.end)
        {
            if (*s == '\n')
            {
                new_line();
                any = true;
                ++s;
                continue;
            }
            if (*s == ' ')
            {
                space += space_width;
                ++s;
                continue;
            }
            const char *e = s;
            while (e < span.end && *e != ' ' && *e != '\n')
                ++e;
            any = true;
            // A word that fits behind the open run joins it, the blanks before it with it
            if (open)
            {
                const float joined_width = measure(run.begin, e);
                if (run.x + joined_width <= width)
                {
                    run.end = e;
                    run.width = joined_width;
                    x = run.x + joined_width;
                    space = 0.f;
                    s = e;
                    continue;
                }
                new_line();
            }
            const float word = measure(s, e);
            if (glued)
            {
                // Never the start of a line: a word too wide for the line even with what it stays with is broken
                // behind it
                glued = false;
                space = 0.f;
                if (x + word > width)
                    glue = carry(glue);
            }
            else
            {
                if (x > 0.f && x + space + word > width)
                    new_line();
                else
                    x += space;
                space = 0.f;
                if (x > 0.f && x + word > width)
                    new_line();
            }
            if (x + word <= width)
            {
                run = {s, e, span.link, x, y, word};
                open = true;
                x += word;
            }
            else
            {
                // Wider than the line: broken at the edge, character by character; its last part opens the run
                const char *b = s;
                float part = 0.f;
                for (const char *p = s; p < e;)
                {
                    unsigned int c = 0;
                    const int n = ImTextCharFromUtf8(&c, p, e);
                    const float advance = font->GetCharAdvance(ImWchar(c)) * font_scale;
                    if (p > b && x + part + advance > width)
                    {
                        pieces.push_back({b, p, span.link, x, y, part});
                        new_line();
                        b = p;
                        part = 0.f;
                    }
                    part += advance;
                    p += n > 0 ? n : 1;
                }
                run = {b, e, span.link, x, y, part};
                open = true;
                x += part;
            }
            s = e;
        }
        // The span ends with no blank where its last run ends at the span's end; that run is the next piece
        tail_word = LinePlace();
        tail_bracket = LinePlace();
        if (open && run.end == span.end)
        {
            const auto place_of = [&](const char *at)
            {
                return at == span.begin && glue.at != nullptr ? glue : LinePlace{pieces.size(), at};
            };
            const char *word_start = run.end;
            while (word_start > run.begin && word_start[-1] != ' ')
                --word_start;
            tail_word = place_of(word_start);
            if (const size_t length = opening_bracket_at_end(run.begin, run.end); length > 0)
                tail_bracket = place_of(run.end - length);
        }
    }
    close_run();
    return any ? y + line : 0.f;
}

// The link under the pointer among the pieces laid out from origin; -1 for none
int link_under_pointer(const std::vector<LinePiece> &pieces, const ImVec2 &origin)
{
    // A field that has the keyboard focus gives it up at this press, so the link is not blocked by it
    if (!ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem))
        return -1;
    const float line = ImGui::GetTextLineHeight();
    for (const LinePiece &piece : pieces)
        if (piece.link >= 0 &&
            ImGui::IsMouseHoveringRect(ImVec2(origin.x + piece.x, origin.y + piece.y),
                                       ImVec2(origin.x + piece.x + piece.width, origin.y + piece.y + line)))
            return piece.link;
    return -1;
}

// The pieces drawn from origin: plain text in colour, a link underlined in the link colour and over the hover colour
// while the pointer is on it. A press on a link sends LinkClicked for the row.
void draw_pieces(WindowFrame &frame, const std::string &row_id, const ImVec2 &origin,
                 const std::vector<LinePiece> &pieces, ImU32 colour, RowBox &box)
{
    ImDrawList *draw_list = ImGui::GetWindowDrawList();
    const float line = ImGui::GetTextLineHeight();
    const int hovered = link_under_pointer(pieces, origin);
    for (const LinePiece &piece : pieces)
    {
        const ImVec2 min(origin.x + piece.x, origin.y + piece.y);
        const ImVec2 max(min.x + piece.width, min.y + line);
        if (piece.link >= 0)
        {
            if (piece.link == hovered)
                draw_list->AddRectFilled(min, max, frame.hover_colour);
            draw_list->AddText(min, frame.link_colour, piece.begin, piece.end);
            draw_list->AddLine(ImVec2(min.x, max.y - 1.f), ImVec2(max.x, max.y - 1.f), frame.link_colour);
        }
        else
            draw_list->AddText(min, colour, piece.begin, piece.end);
        box.add(min, max);
    }
    if (hovered >= 0 && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
    {
        CalibrationWindowEvent event = window_event(CalibrationWindowEventKind::LinkClicked, row_id);
        event.number = hovered;
        frame.events.push_back(event);
    }
}

// A line from the cursor across the rows' width, over a background where it is not 0, its height reserved
void draw_line(WindowFrame &frame, const std::string &row_id, const std::vector<LineSpan> &spans, ImU32 colour,
               ImU32 background, RowBox &box)
{
    const ImGuiStyle &style = ImGui::GetStyle();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float width = std::max(1.f, ImGui::GetContentRegionAvail().x);
    const ImVec2 inset = background != 0 ? style.FramePadding : ImVec2(0.f, 0.f);
    std::vector<LinePiece> pieces;
    const float height = lay_out(spans, std::max(1.f, width - 2.f * inset.x), pieces) + 2.f * inset.y;
    if (background != 0)
    {
        ImGui::GetWindowDrawList()->AddRectFilled(at, ImVec2(at.x + width, at.y + height), background,
                                                  style.FrameRounding);
#ifdef PREFLIGHT_TEST_HOOKS
        note_row(frame.bar, row_id);
#endif
    }
    draw_pieces(frame, row_id, ImVec2(at.x + inset.x, at.y + inset.y), pieces, colour, box);
    ImGui::Dummy(ImVec2(width, height));
    box.add_item();
}

// A text drawn on one line between left and right, cut with an ellipsis where it is wider
void draw_clipped(const std::string &text, const ImVec2 &at, float right, ImU32 colour)
{
    const ImVec2 size = ImGui::CalcTextSize(text.data(), text.data() + text.size());
    ImGui::PushStyleColor(ImGuiCol_Text, colour);
    ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(), at, ImVec2(right, at.y + size.y), right, right, text.data(),
                              text.data() + text.size(), &size);
    ImGui::PopStyleColor();
}

void record(WindowFrame &frame, const std::string &id, const RowBox &box)
{
    if (box.empty())
        return;
    // Only the part the rows' scrolled view shows
    const float top = std::max(box.y0, frame.visible_min.y);
    const float bottom = std::min(box.y1, frame.visible_max.y);
    if (bottom < top)
        return;
    frame.drawn[id] = CalibrationRect{box.x0, top, box.x1 - box.x0, bottom - top};
}

// ---- the rows -------------------------------------------------------------------------------------

// Where a field's row puts its field: the field, its two step buttons, the unit and the reset arrow stand together at
// the right of the rows
float field_column(const WindowFrame &frame, float avail)
{
    const float frame_height = ImGui::GetFrameHeight();
    const float spacing = ImGui::GetStyle().ItemInnerSpacing.x;
    const float group = frame.field_width + 2.f * (spacing + frame_height) + spacing + frame.unit_width + spacing +
                        frame_height;
    return std::max(0.f, avail - group);
}

// The label of a field of the row row_id: beside the field where it fits in front of it, else on its own line above.
// The cursor is left where the field goes; the answer is whether the pointer is on the label.
bool draw_label(WindowFrame &frame, const std::string &row_id, const std::vector<LineSpan> &spans, float field_x,
                RowBox &box)
{
    const ImGuiStyle &style = ImGui::GetStyle();
    const float room = field_x - style.ItemSpacing.x;
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const bool hoverable = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
    if (line_width(spans) > room)
    {
        frame.label_above.push_back(row_id);
#ifdef PREFLIGHT_TEST_HOOKS
        frame.label_top[row_id] = at.y;
#endif
        draw_line(frame, row_id, spans, frame.text_colour, 0, box);
        const ImVec2 next = ImGui::GetCursorScreenPos();
        ImGui::SetCursorScreenPos(ImVec2(next.x + field_x, next.y));
        return hoverable && ImGui::IsMouseHoveringRect(at, ImGui::GetItemRectMax());
    }
    std::vector<LinePiece> pieces;
    lay_out(spans, std::max(1.f, room), pieces);
#ifdef PREFLIGHT_TEST_HOOKS
    frame.label_top[row_id] = at.y + style.FramePadding.y;
#endif
    draw_pieces(frame, row_id, ImVec2(at.x, at.y + style.FramePadding.y), pieces, frame.text_colour, box);
    ImGui::SetCursorScreenPos(ImVec2(at.x + field_x, at.y));
    return hoverable && ImGui::IsMouseHoveringRect(at, ImVec2(at.x + room, at.y + ImGui::GetFrameHeight()));
}

#ifdef PREFLIGHT_TEST_HOOKS
// The control just drawn as the hook clicks it, only the part the rows' scrolled view shows; left out where none of
// it shows
void record_field(WindowFrame &frame, const std::string &row_id)
{
    const ImVec2 min = ImGui::GetItemRectMin();
    const ImVec2 max = ImGui::GetItemRectMax();
    const float left = std::max(min.x, frame.visible_min.x);
    const float top = std::max(min.y, frame.visible_min.y);
    const float right = std::min(max.x, frame.visible_max.x);
    const float bottom = std::min(max.y, frame.visible_max.y);
    if (right > left && bottom > top)
        frame.fields[row_id] = CalibrationRect{left, top, right - left, bottom - top};
}
#endif

// The arrow that puts the field's default back where the value is the user's, a refused one too; else its room, so
// the row's controls stand where another field's do
void draw_reset(WindowFrame &frame, const CalibrationRow &row, RowBox &box)
{
    const float frame_height = ImGui::GetFrameHeight();
    if (row.status == CalibrationFieldStatus::Edited || row.status == CalibrationFieldStatus::Refused)
    {
        const std::string reset = std::string(1, char(ImGui::RevertButton)) + "##reset";
        if (ImGui::Button(reset.c_str(), ImVec2(frame_height, frame_height)))
            frame.events.push_back(window_event(CalibrationWindowEventKind::ResetClicked, row.id));
        box.add_item();
#ifdef PREFLIGHT_TEST_HOOKS
        note_row(frame.reset, row.id);
#endif
        if (ImGui::IsItemHovered())
            ImGuiPureWrap::tooltip(_u8L("Reset"), ImGui::GetFontSize() * TOOLTIP_WIDTH);
    }
    else
        ImGui::Dummy(ImVec2(frame_height, frame_height));
}

// What a row's text field did in one frame
struct FieldDone
{
    bool hovered = false; // the pointer is on the field
    bool left = false;    // the field lost the keyboard after an edit, by neither Escape nor Enter
};

// The text field of the row at the cursor. It shows the text in edit, else the row's value, takes the keyboard where the
// hook asks for it, and sends Typed, Escaped and Entered for the row. The caller sends Left, after the controls it
// draws beside the field.
FieldDone draw_text_field(WindowFrame &frame, const CalibrationRow &row, RowBox &box)
{
    const std::string &row_id = row.id;
    const std::string &value = row.value;
    // Read by number_filter while the field takes a key
    bool takes_percent = calibration_field_takes_percent(row);
    const float frame_height = ImGui::GetFrameHeight();
    // The field shows the text in edit, else the value; what takes the text reads the number in it
    const bool in_edit = frame.state.edit.has_value() && frame.state.edit->first == row_id;
    std::string text = in_edit ? frame.state.edit->second : value;
    // ImGui counts a field for a focus only where it is not clipped, and else gives the keyboard to another field
    const ImVec2 field_at = ImGui::GetCursorScreenPos();
    if (frame.focus == row_id &&
        ImGui::IsRectVisible(field_at, ImVec2(field_at.x + frame.field_width, field_at.y + frame_height)))
        ImGui::SetKeyboardFocusHere();
    // An active field writes its own text over a text that changed under it and reports that as a change: where a
    // commit or a rebuild changed the text since the last frame, the edit ends and the field reports nothing
    const ImGuiID field_id = ImGui::GetID("##field");
    const bool overwritten = field_id == frame.last_field && ImGui::GetActiveID() == field_id &&
                             text != frame.last_text;
    if (overwritten)
        ImGuiPureWrap::left_inputs();
    ImGui::SetNextItemWidth(frame.field_width);
    // A focus asked for by code selects the text, so keys typed then replace it
    const bool changed = ImGui::InputText("##field", &text, ImGuiInputTextFlags_CallbackCharFilter, number_filter,
                                          &takes_percent) &&
                         !overwritten;
#ifdef PREFLIGHT_TEST_HOOKS
    record_field(frame, row_id);
#endif
    box.add_item();
    FieldDone done;
    done.hovered = ImGui::IsItemHovered();
    const bool deactivated = ImGui::IsItemDeactivated() && !overwritten;
    const bool after_edit = ImGui::IsItemDeactivatedAfterEdit() && !overwritten;
    if (ImGui::IsItemActive())
    {
        frame.active_field = ImGui::GetItemID();
        frame.active_text = text;
        frame.active_min = ImGui::GetItemRectMin();
        frame.active_max = ImGui::GetItemRectMax();
    }
    // One ending a frame, Escape first: ImGui reports the text it puts back on Escape as a change, which is not typing
    const bool escaped = deactivated && key_pressed(ImGuiKey_Escape);
    const bool entered = !escaped && deactivated && (key_pressed(ImGuiKey_Enter) || key_pressed(ImGuiKey_KeyPadEnter));
    if (changed && !escaped)
    {
        CalibrationWindowEvent event = window_event(CalibrationWindowEventKind::Typed, row_id);
        event.text = text;
        frame.events.push_back(event);
    }
    if (escaped)
        frame.events.push_back(window_event(CalibrationWindowEventKind::Escaped, row_id));
    else if (entered)
        frame.events.push_back(window_event(CalibrationWindowEventKind::Entered, row_id));
    done.left = after_edit && !escaped && !entered;
    return done;
}

void draw_number(WindowFrame &frame, const CalibrationRow &row, RowBox &box)
{
    const ImGuiStyle &style = ImGui::GetStyle();
    const float frame_height = ImGui::GetFrameHeight();
    const float spacing = style.ItemInnerSpacing.x;
    const bool label_hovered = draw_label(frame, row.id, spans_of(row.parts),
                                          field_column(frame, ImGui::GetContentRegionAvail().x), box);
    const FieldDone field = draw_text_field(frame, row, box);

    // The step buttons: one press, a repeat at each of ImGui's repeat ticks while held, one release
    bool step_went_down = false;
    if (row.step.has_value())
    {
        for (const int direction : {-1, 1})
        {
            ImGui::SameLine(0.f, spacing);
            ImGui::Button(direction < 0 ? "-##down" : "+##up", ImVec2(frame_height, frame_height));
            box.add_item();
            CalibrationWindowEvent event = window_event(CalibrationWindowEventKind::StepPressed, row.id);
            event.number = direction;
            if (ImGui::IsItemActivated())
            {
                frame.events.push_back(event);
                step_went_down = true;
            }
            else if (ImGui::IsItemActive() && ImGui::GetIO().MouseDownDuration[ImGuiMouseButton_Left] > 0.f &&
                     ImGui::IsMouseClicked(ImGuiMouseButton_Left, true))
            {
                event.kind = CalibrationWindowEventKind::StepRepeated;
                frame.events.push_back(event);
            }
            if (ImGui::IsItemActive())
                frame.step_held = true;
            if (ImGui::IsItemDeactivated())
                frame.events.push_back(window_event(CalibrationWindowEventKind::StepReleased, row.id));
        }
    }
    else
    {
        ImGui::SameLine(0.f, spacing);
        ImGui::Dummy(ImVec2(2.f * frame_height + spacing, frame_height));
    }

    ImGui::SameLine(0.f, spacing);
    const ImVec2 unit_at = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(frame.unit_width, frame_height));
    if (!row.unit.empty())
    {
        draw_clipped(row.unit, ImVec2(unit_at.x, unit_at.y + style.FramePadding.y), unit_at.x + frame.unit_width,
                     frame.text_colour);
        box.add_item();
    }

    ImGui::SameLine(0.f, spacing);
    draw_reset(frame, row, box);

    // Sent after the row's step buttons, and not in a frame one of them went down: the press that deactivated the
    // field is a step, which starts from the text in edit
    if (field.left && !step_went_down)
        frame.events.push_back(window_event(CalibrationWindowEventKind::Left, row.id));

    if (!row.tooltip.empty() && (label_hovered || field.hovered))
        ImGuiPureWrap::tooltip(row.tooltip, ImGui::GetFontSize() * TOOLTIP_WIDTH);
    if (!row.hint.empty())
        draw_line(frame, row.id, span_of(row.hint), frame.dim_colour, 0, box);
    if (!row.problem.empty())
        draw_line(frame, row.id, span_of(row.problem), frame.text_colour, frame.error_colour, box);
}

// Draws a square box in the field's colours, with a check mark where the value is not "0", and the reset arrow where a
// number row's arrow is. The box is on the label's first line, at the right end of the space that a number row's
// field, step buttons and unit use. The label never goes above the box: it wraps in the room in front of the box, and
// the row is as tall as the taller of the two. The problem is drawn under both. A press on the box sends the other
// value as a pick.
void draw_switch(WindowFrame &frame, const CalibrationRow &row, RowBox &box)
{
    const ImGuiStyle &style = ImGui::GetStyle();
    const float frame_height = ImGui::GetFrameHeight();
    const float spacing = style.ItemInnerSpacing.x;
    const float avail = ImGui::GetContentRegionAvail().x;
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float box_x = field_column(frame, avail) + frame.field_width + 2.f * (spacing + frame_height) + spacing +
                        frame.unit_width - frame_height;

    // The label's first line is at the height of a label beside its field
    std::vector<LinePiece> pieces;
    const float label_height = lay_out(spans_of(row.parts), std::max(1.f, box_x - style.ItemSpacing.x), pieces);
    const ImVec2 label_at(at.x, at.y + style.FramePadding.y);
#ifdef PREFLIGHT_TEST_HOOKS
    frame.label_top[row.id] = label_at.y;
#endif
    draw_pieces(frame, row.id, label_at, pieces, frame.text_colour, box);

    ImGui::SetCursorScreenPos(ImVec2(at.x + box_x, at.y));
    const bool on = row.value != "0";
    if (ImGui::InvisibleButton("##switch", ImVec2(frame_height, frame_height)))
    {
        CalibrationWindowEvent event = window_event(CalibrationWindowEventKind::ChoicePicked, row.id);
        event.text = on ? "0" : "1";
        frame.events.push_back(event);
    }
#ifdef PREFLIGHT_TEST_HOOKS
    record_field(frame, row.id);
#endif
    box.add_item();
    const ImVec2 min = ImGui::GetItemRectMin();
    const ImVec2 max = ImGui::GetItemRectMax();
    const ImU32 fill = ImGui::GetColorU32(ImGui::IsItemHovered() ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg);
    ImGui::RenderFrame(min, max, fill, true, style.FrameRounding);
    if (on)
    {
        // Inset from the box's edges as a check box insets its mark
        const float pad = std::max(1.f, std::floor(frame_height / 6.f));
        ImGui::RenderCheckMark(ImGui::GetWindowDrawList(), ImVec2(min.x + pad, min.y + pad), frame.text_colour,
                               frame_height - 2.f * pad);
    }

    ImGui::SameLine(0.f, spacing);
    draw_reset(frame, row, box);

    // The row's height is reserved from its top, so the next row starts under both the label and the box
    ImGui::SetCursorScreenPos(at);
    ImGui::Dummy(ImVec2(std::max(1.f, avail), std::max(frame_height, label_height + 2.f * style.FramePadding.y)));

    if (!row.problem.empty())
        draw_line(frame, row.id, span_of(row.problem), frame.text_colour, frame.error_colour, box);
}

void draw_choice(WindowFrame &frame, const CalibrationRow &row, RowBox &box)
{
    const ImGuiStyle &style = ImGui::GetStyle();
    const float frame_height = ImGui::GetFrameHeight();
    const bool label_hovered = draw_label(frame, row.id, spans_of(row.parts),
                                          field_column(frame, ImGui::GetContentRegionAvail().x), box);

    // The list spans the field and its step buttons; its preview and its options are drawn as text, never as labels
    const float width = frame.field_width + 2.f * (style.ItemInnerSpacing.x + frame_height);
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImDrawList *draw_list = ImGui::GetWindowDrawList();
    ImGui::SetNextItemWidth(width);
    const bool open = ImGui::BeginCombo("##choice", "");
    box.add(at, ImVec2(at.x + width, at.y + frame_height));
    const bool combo_hovered = ImGui::IsMouseHoveringRect(at, ImVec2(at.x + width, at.y + frame_height));
    for (const CalibrationRowOption &option : row.options)
        if (option.id == row.value)
        {
            draw_list->PushClipRect(at, ImVec2(at.x + width - frame_height, at.y + frame_height), true);
            draw_list->AddText(ImVec2(at.x + style.FramePadding.x, at.y + style.FramePadding.y), frame.text_colour,
                               option.label.data(), option.label.data() + option.label.size());
            draw_list->PopClipRect();
            break;
        }
    if (open)
    {
        const float line = ImGui::GetTextLineHeight();
        for (size_t i = 0; i < row.options.size(); ++i)
        {
            const CalibrationRowOption &option = row.options[i];
            ImGui::PushID(int(i));
            const bool selected = option.id == row.value;
            ImVec2 fill_min, fill_max;
            const bool hovered = ImGuiPureWrap::item_hover_rect(fill_min, fill_max, ImVec2(0.f, line));
            if (ImGui::Selectable("##option", selected, 0, ImVec2(0.f, line)))
            {
                CalibrationWindowEvent event = window_event(CalibrationWindowEventKind::ChoicePicked, row.id);
                event.text = option.id;
                frame.events.push_back(event);
            }
            // On the list's highlight the text takes the colour that reads on it
            const ImU32 colour = hovered || selected
                                     ? ImGui::GetColorU32(ImGuiPureWrap::contrasting_text(ImGui::GetStyleColorVec4(
                                           hovered ? ImGuiCol_HeaderHovered : ImGuiCol_Header)))
                                     : frame.text_colour;
            ImGui::GetWindowDrawList()->AddText(ImGui::GetItemRectMin(), colour, option.label.data(),
                                                option.label.data() + option.label.size());
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    if (!row.tooltip.empty() && (label_hovered || combo_hovered) && !open)
        ImGuiPureWrap::tooltip(row.tooltip, ImGui::GetFontSize() * TOOLTIP_WIDTH);
    if (!row.hint.empty())
        draw_line(frame, row.id, span_of(row.hint), frame.dim_colour, 0, box);
    if (!row.problem.empty())
        draw_line(frame, row.id, span_of(row.problem), frame.text_colour, frame.error_colour, box);
}

void draw_heading(WindowFrame &frame, const CalibrationRow &row, RowBox &box)
{
    const ImGuiStyle &style = ImGui::GetStyle();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float width = std::max(1.f, ImGui::GetContentRegionAvail().x);
    const float arrow = ImGui::GetFontSize();
    const float text_x = style.FramePadding.x + arrow + style.ItemInnerSpacing.x;
    // The heading of the runs carries their count behind its text
    std::string counted;
    if (row.section == CalibrationSection::Runs)
        // TRN Calibration window: a heading and the count of what it holds, as in "Runs (7)"
        counted = format(_u8L("%1% (%2%)"), joined(row.parts), row.count);
    const std::vector<LineSpan> spans = row.section == CalibrationSection::Runs ? span_of(counted)
                                                                                : spans_of(row.parts);
    std::vector<LinePiece> pieces;
    const float text_height = lay_out(spans, std::max(1.f, width - text_x - style.FramePadding.x), pieces);
    const float height = std::max(ImGui::GetFrameHeight(), text_height + 2.f * style.FramePadding.y);
    if (ImGui::InvisibleButton("##heading", ImVec2(width, height)))
    {
        CalibrationWindowEvent event = window_event(CalibrationWindowEventKind::HeadingClicked, row.id);
        event.section = row.section;
        frame.events.push_back(event);
    }
    box.add_item();
    ImDrawList *draw_list = ImGui::GetWindowDrawList();
    if (ImGui::IsItemHovered())
        draw_list->AddRectFilled(at, ImVec2(at.x + width, at.y + height), frame.hover_colour, style.FrameRounding);
    const bool folded = frame.state.folded.count(row.section) != 0;
    ImGui::RenderArrow(draw_list, ImVec2(at.x + style.FramePadding.x, at.y + style.FramePadding.y), frame.text_colour,
                       folded ? ImGuiDir_Right : ImGuiDir_Down, 1.f);
    for (const LinePiece &piece : pieces)
        draw_list->AddText(ImVec2(at.x + text_x + piece.x, at.y + style.FramePadding.y + piece.y), frame.text_colour,
                           piece.begin, piece.end);
}

void draw_more(WindowFrame &frame, const CalibrationRow &row, RowBox &box)
{
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float width = std::max(1.f, ImGui::GetContentRegionAvail().x);
    const float line = ImGui::GetTextLineHeight();
    std::vector<LinePiece> pieces;
    const float height = std::max(line, lay_out(spans_of(row.parts), width, pieces));
    if (ImGui::InvisibleButton("##more", ImVec2(width, height)))
        frame.events.push_back(window_event(CalibrationWindowEventKind::MoreClicked, row.id));
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList *draw_list = ImGui::GetWindowDrawList();
    for (const LinePiece &piece : pieces)
    {
        const ImVec2 min(at.x + piece.x, at.y + piece.y);
        const ImVec2 max(min.x + piece.width, min.y + line);
        if (hovered)
            draw_list->AddRectFilled(min, max, frame.hover_colour);
        draw_list->AddText(min, frame.link_colour, piece.begin, piece.end);
        draw_list->AddLine(ImVec2(min.x, max.y - 1.f), ImVec2(max.x, max.y - 1.f), frame.link_colour);
        box.add(min, max);
    }
}

// The field of a Run row of a test read by count, on its own line: the label, the field in the column of a Number row's
// field, and the unit where the row has one, with no step buttons and no reset arrow. Under it the row's hint, or its
// problem over the error colour.
void draw_run_field(WindowFrame &frame, const CalibrationRow &row, RowBox &box)
{
    const ImGuiStyle &style = ImGui::GetStyle();
    const float frame_height = ImGui::GetFrameHeight();
    const float spacing = style.ItemInnerSpacing.x;
    draw_label(frame, row.id, span_of(row.measure_label), field_column(frame, ImGui::GetContentRegionAvail().x), box);
    const FieldDone field = draw_text_field(frame, row, box);

    // The unit stands where a Number row's unit stands, past the room of its step buttons
    ImGui::SameLine(0.f, spacing);
    ImGui::Dummy(ImVec2(2.f * frame_height + spacing, frame_height));
    ImGui::SameLine(0.f, spacing);
    const ImVec2 unit_at = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(frame.unit_width, frame_height));
    if (!row.unit.empty())
    {
        draw_clipped(row.unit, ImVec2(unit_at.x, unit_at.y + style.FramePadding.y), unit_at.x + frame.unit_width,
                     frame.text_colour);
        box.add_item();
    }

    if (field.left)
        frame.events.push_back(window_event(CalibrationWindowEventKind::Left, row.id));
    if (!row.hint.empty())
        draw_line(frame, row.id, span_of(row.hint), frame.dim_colour, 0, box);
    if (!row.problem.empty())
        draw_line(frame, row.id, span_of(row.problem), frame.text_colour, frame.error_colour, box);
}

// A run's line, then its time and its two buttons; a run whose row asks "Delete?" has Yes and No in their place. A Run
// row with a field label has its field after them.
void draw_run(WindowFrame &frame, const CalibrationRow &row, RowBox &box)
{
    const ImGuiStyle &style = ImGui::GetStyle();
    const float spacing = style.ItemSpacing.x;
    draw_line(frame, row.id, spans_of(row.parts), frame.text_colour, 0, box);

    const bool asking = frame.state.delete_asked == row.run;
    const std::string question = _u8L("Delete?");
    const std::string first = asking ? _u8L("Yes") : _u8L("Restore");
    const std::string second = asking ? _u8L("No") : _u8L("Delete");
    float controls = ImGuiPureWrap::calc_button_size(first).x + spacing + ImGuiPureWrap::calc_button_size(second).x;
    if (asking)
        controls += ImGuiPureWrap::calc_text_size(question).x + spacing;

    const std::string when = local_time_text(row.time_utc);
    const float avail = ImGui::GetContentRegionAvail().x;
    ImVec2 at = ImGui::GetCursorScreenPos();
    const ImVec2 when_size = ImGui::CalcTextSize(when.data(), when.data() + when.size());
    if (when_size.x + spacing + controls <= avail)
    {
        const ImVec2 when_at(at.x, at.y + style.FramePadding.y);
        ImGui::GetWindowDrawList()->AddText(when_at, frame.dim_colour, when.data(), when.data() + when.size());
        box.add(when_at, ImVec2(when_at.x + when_size.x, when_at.y + when_size.y));
    }
    else
    {
        draw_line(frame, row.id, span_of(when), frame.dim_colour, 0, box);
        at = ImGui::GetCursorScreenPos();
    }

    ImGui::SetCursorScreenPos(ImVec2(at.x + std::max(0.f, avail - controls), at.y));
    if (asking)
    {
        ImGui::AlignTextToFramePadding();
        ImGuiPureWrap::text(question);
        box.add_item();
        ImGui::SameLine(0.f, spacing);
    }
    const bool first_clicked = ImGui::Button((first + (asking ? "##yes" : "##restore")).c_str());
    box.add_item();
    ImGui::SameLine(0.f, spacing);
    const bool second_clicked = ImGui::Button((second + (asking ? "##no" : "##delete")).c_str());
    box.add_item();

    CalibrationWindowEvent event = window_event(CalibrationWindowEventKind::RestoreClicked, row.id);
    event.run = row.run;
    if (asking && (first_clicked || second_clicked))
    {
        event.kind = CalibrationWindowEventKind::DeleteAnswered;
        event.yes = first_clicked;
        frame.events.push_back(event);
    }
    else if (first_clicked)
        frame.events.push_back(event);
    else if (second_clicked)
    {
        event.kind = CalibrationWindowEventKind::DeleteClicked;
        frame.events.push_back(event);
    }

    if (!row.measure_label.empty())
        draw_run_field(frame, row, box);
    // A run with no Band field shows its hint on its own line
    else if (!row.hint.empty())
        draw_line(frame, row.id, span_of(row.hint), frame.dim_colour, 0, box);
}

// Draws the title row's summary and its line of version and author under the title bar
void draw_title_lines(WindowFrame &frame, const CalibrationRow &row, RowBox &box)
{
    if (!row.summary.empty())
        draw_line(frame, row.id, span_of(row.summary), frame.text_colour, 0, box);
    if (!row.version_line.empty())
        draw_line(frame, row.id, span_of(row.version_line), frame.dim_colour, 0, box);
}

void draw_rows(WindowFrame &frame, const std::vector<CalibrationRow> &rows, RowBox &title_box)
{
    const float indent = ImGui::GetFontSize();
    for (const CalibrationRow &row : rows)
    {
        if (!has_drawing(row.kind))
            continue;
        // A folded heading's rows are left out, and so are the runs behind More until it is clicked
        const bool under_heading = row.kind != CalibrationRowKind::Heading && row.section != CalibrationSection::None;
        if (under_heading && frame.state.folded.count(row.section) != 0)
            continue;
        if (row.kind == CalibrationRowKind::Run && row.beyond_more && !frame.state.all_runs)
            continue;
        if (row.kind == CalibrationRowKind::More && frame.state.all_runs)
            continue;

        ImGui::PushID(widget_id(frame, row.id));
        if (under_heading)
            ImGui::Indent(indent);
        RowBox box;
        switch (row.kind)
        {
        case CalibrationRowKind::Title:
            draw_title_lines(frame, row, box);
            break;
        case CalibrationRowKind::Warning:
            draw_line(frame, row.id, spans_of(row.parts), frame.text_colour, frame.warning_colour, box);
            break;
        case CalibrationRowKind::Notice:
            draw_line(frame, row.id, spans_of(row.parts), frame.text_colour, frame.error_colour, box);
            break;
        case CalibrationRowKind::Choice:
            draw_choice(frame, row, box);
            break;
        case CalibrationRowKind::Number:
            draw_number(frame, row, box);
            break;
        case CalibrationRowKind::Switch:
            draw_switch(frame, row, box);
            break;
        case CalibrationRowKind::Requirement:
            // An unmet requirement carries the bar a notice carries: its cause is no Notice row
            draw_line(frame, row.id, spans_of(row.parts), frame.text_colour, row.unmet ? frame.error_colour : 0, box);
            break;
        case CalibrationRowKind::Run:
            draw_run(frame, row, box);
            break;
        case CalibrationRowKind::More:
            draw_more(frame, row, box);
            break;
        case CalibrationRowKind::Heading:
            draw_heading(frame, row, box);
            break;
        case CalibrationRowKind::Derived:
        case CalibrationRowKind::Generated:
        case CalibrationRowKind::Text:
            draw_line(frame, row.id, spans_of(row.parts), frame.text_colour, 0, box);
            break;
        }
        if (under_heading)
            ImGui::Unindent(indent);
        ImGui::PopID();

        if (row.kind != CalibrationRowKind::Title)
            record(frame, row.id, box);
        else if (!box.empty())
        {
            // The title row is its bar and its lines: the lines as far as the rows' view shows them
            const float top = std::max(box.y0, frame.visible_min.y);
            const float bottom = std::min(box.y1, frame.visible_max.y);
            if (bottom >= top)
                title_box.add(ImVec2(box.x0, top), ImVec2(box.x1, bottom));
        }
    }
}

// The window's own title bar across its top: the arrow that folds it and the title. The bar has no close button,
// because the window stays while its test is open. A drag on the title moves the window; moved_to is where this
// frame's pointer puts the window's corner.
void draw_title_bar(WindowFrame &frame, const std::string &title, bool &dragging, float &offset_x, float &offset_y,
                    std::optional<ImVec2> &moved_to, RowBox &box)
{
    const ImGuiStyle &style = ImGui::GetStyle();
    const ImVec2 window = ImGui::GetWindowPos();
    const float window_width = ImGui::GetWindowWidth();
    const float height = ImGui::GetFrameHeight();
    const float font = ImGui::GetFontSize();
    ImDrawList *draw_list = ImGui::GetWindowDrawList();
    // The pop-outs' title bar: the accent fill, and the palette's text for an accent fill on it
    const ImVec4 on_bar = colour_of(active_palette().accent_text);
    const ImU32 on_bar_colour = ImGui::GetColorU32(on_bar);
    const ImU32 hovered_fill = ImGui::GetColorU32(ImGuiCol_ButtonHovered);
    draw_list->AddRectFilled(window, ImVec2(window.x + window_width, window.y + height),
                             ImGui::GetColorU32(ImGuiCol_TitleBgActive), style.WindowRounding,
                             frame.state.collapsed ? ImDrawFlags_RoundCornersAll : ImDrawFlags_RoundCornersTop);
    box.add(window, ImVec2(window.x + window_width, window.y + height));

    // The controls stand inside the window's padding, so the window has nothing to scroll sideways. The bar leaves
    // room for the fold arrow and at least one bar's height of title.
    const float left = window.x + style.WindowPadding.x;
    const float right = std::max(left + 2.f * height, window.x + window_width - style.WindowPadding.x);
    const float glyph = (height - font) * 0.5f;

    ImGui::SetCursorScreenPos(ImVec2(left, window.y));
    if (ImGui::InvisibleButton("##fold", ImVec2(height, height)))
        frame.events.push_back(window_event(CalibrationWindowEventKind::CollapseClicked));
    if (ImGui::IsItemHovered())
        draw_list->AddCircleFilled(ImVec2(left + height * 0.5f, window.y + height * 0.5f), font * 0.5f + 1.f,
                                   hovered_fill, 12);
    ImGui::RenderArrow(draw_list, ImVec2(left + glyph, window.y + glyph), on_bar_colour,
                       frame.state.collapsed ? ImGuiDir_Right : ImGuiDir_Down, 1.f);

    // The title and its drag area run from the fold arrow to the bar's right end
    const float title_left = left + height;
    const float title_right = right;
    ImGui::SetCursorScreenPos(ImVec2(title_left, window.y));
    ImGui::InvisibleButton("##drag", ImVec2(std::max(1.f, title_right - title_left), height));
    const ImVec2 pointer = ImGui::GetMousePos();
    if (ImGui::IsItemActivated())
    {
        dragging = true;
        offset_x = pointer.x - window.x;
        offset_y = pointer.y - window.y;
    }
    if (!ImGui::IsItemActive())
        dragging = false;
    if (dragging)
        moved_to = ImVec2(pointer.x - offset_x, pointer.y - offset_y);
    const bool title_hovered = ImGui::IsItemHovered();

    const float text_left = title_left + style.FramePadding.x;
    const float text_right = std::max(text_left, title_right - style.FramePadding.x);
    draw_clipped(title, ImVec2(text_left, window.y + style.FramePadding.y), text_right, on_bar_colour);
    if (title_hovered && !dragging &&
        ImGui::CalcTextSize(title.data(), title.data() + title.size()).x > text_right - text_left)
        ImGuiPureWrap::tooltip(title, font * TOOLTIP_WIDTH);
}

#ifdef PREFLIGHT_TEST_HOOKS
// ---- the probe ------------------------------------------------------------------------------------

const char *section_name(CalibrationSection section)
{
    switch (section)
    {
    case CalibrationSection::None:
        return "None";
    case CalibrationSection::BeforeYouSlice:
        return "BeforeYouSlice";
    case CalibrationSection::SetByThisTest:
        return "SetByThisTest";
    case CalibrationSection::ReadThePrint:
        return "ReadThePrint";
    case CalibrationSection::Runs:
        return "Runs";
    }
    return "unknown";
}

const char *status_name(CalibrationFieldStatus status)
{
    switch (status)
    {
    case CalibrationFieldStatus::Default:
        return "Default";
    case CalibrationFieldStatus::Edited:
        return "Edited";
    case CalibrationFieldStatus::Refused:
        return "Refused";
    }
    return "unknown";
}

const char *preset_name(CalibrationPreset preset)
{
    switch (preset)
    {
    case CalibrationPreset::Print:
        return "Print";
    case CalibrationPreset::Filament:
        return "Filament";
    case CalibrationPreset::Printer:
        return "Printer";
    }
    return "unknown";
}

std::string json_text(const std::string &text)
{
    return "\"" + escape_json_string(text) + "\"";
}

std::string json_yes_no(bool value)
{
    return value ? "\"yes\"" : "\"no\"";
}

// A number bare, in the C locale whatever the process's; null for one that is not finite
std::string json_number(double value)
{
    if (!std::isfinite(value))
        return "null";
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(10) << value;
    return out.str();
}

// left, top, width, height
std::string json_rect(const CalibrationRect &rect)
{
    return "[" + json_number(rect.left) + ", " + json_number(rect.top) + ", " + json_number(rect.width) + ", " +
           json_number(rect.height) + "]";
}

std::string json_field(const char *name, const std::string &value)
{
    return std::string(", \"") + name + "\": " + value;
}

// box is the Switch row's box and null on every other row; label_top is the top of the label's first line, null on a
// row with no label and on a row the view does not show. A Run row's label is the label of its field.
std::string json_row(const CalibrationRow &row, const std::map<std::string, CalibrationRect> &drawn,
                     const std::vector<std::string> &label_above, const std::vector<std::string> &bar,
                     const std::vector<std::string> &reset, const std::map<std::string, CalibrationRect> &fields,
                     const std::map<std::string, float> &label_top)
{
    std::string links = "[";
    for (const CalibrationRowLink &link : row.links)
        links += (links.size() > 1 ? ", " : "") + std::string("{\"key\": ") + json_text(link.key) +
                 ", \"preset\": " + json_text(preset_name(link.preset)) +
                 ", \"extruder\": " + std::to_string(link.extruder) + "}";
    links += "]";
    const auto at = drawn.find(row.id);
    const bool above = std::find(label_above.begin(), label_above.end(), row.id) != label_above.end();
    std::string out = "{\"kind\": " + json_text(kind_name(row.kind));
    out += json_field("id", json_text(row.id));
    out += json_field("section", json_text(section_name(row.section)));
    out += json_field("text", json_text(joined(row.parts)));
    out += json_field("links", links);
    out += json_field("value", json_text(row.value));
    out += json_field("unit", json_text(row.unit));
    out += json_field("hint", json_text(row.hint));
    out += json_field("problem", json_text(row.problem));
    out += json_field("status", json_text(status_name(row.status)));
    out += json_field("run", std::to_string(row.run));
    out += json_field("count", std::to_string(row.count));
    out += json_field("drawn", json_yes_no(at != drawn.end()));
    out += json_field("rect", at != drawn.end() ? json_rect(at->second) : std::string("null"));
    out += json_field("label_above", json_yes_no(above));
    out += json_field("unmet", json_yes_no(row.unmet));
    out += json_field("bar", json_yes_no(noted(bar, row.id)));
    out += json_field("reset", json_yes_no(noted(reset, row.id)));
    const auto field = row.kind == CalibrationRowKind::Switch ? fields.find(row.id) : fields.end();
    out += json_field("box", field != fields.end() ? json_rect(field->second) : std::string("null"));
    const auto top = at != drawn.end() ? label_top.find(row.id) : label_top.end();
    out += json_field("label_top", top != label_top.end() ? json_number(top->second) : std::string("null"));
    // A Run row's field: its label, empty where the row has no field, and the sentence of what the run printed in the
    // band entered, which is the row's hint. Its refusal is the row's problem.
    if (row.kind == CalibrationRowKind::Run)
    {
        out += json_field("measure", json_text(row.measure_label));
        out += json_field("read_out", json_text(row.hint));
    }
    return out + "}";
}
#endif

} // namespace

void CalibrationWindow::take_rows(const Plater &plater)
{
    const uint64_t count = plater.calibration_rows_count();
    if (count == m_rows_count)
        return;
    m_rows = plater.calibration_rows();
    m_rows_count = count;
    // Counted where the rows are taken, not at each frame: the list of kinds is closed, and a run's time is written
    // in the record's form
    for (const CalibrationRow &row : m_rows)
    {
        if (!has_drawing(row.kind))
        {
            DBG_COUNT_LOAD("CAL_ROW_NOT_DRAWN");
            dbg_log(DBG_ALL, 0., "CALLOCK", "ROW_NOT_DRAWN kind=%s", kind_name(row.kind));
        }
        if (row.kind == CalibrationRowKind::Run && !record_time(row.time_utc).has_value())
        {
            DBG_COUNT_LOAD("CAL_RUN_TIME_UNREAD");
            dbg_log(DBG_ALL, 0., "CALLOCK", "RUN_TIME_UNREAD run=%llu", static_cast<unsigned long long>(row.run));
        }
    }
}

void CalibrationWindow::render(Plater &plater, GLCanvas3D &canvas)
{
    ImGuiWrapper *imgui = canvas.get_imgui();
    if (imgui == nullptr || !plater.is_calibration_open())
    {
        m_drawn.clear();
#ifdef PREFLIGHT_TEST_HOOKS
        m_test_fields.clear();
        m_test_label_top.clear();
        m_test_bar.clear();
        m_test_reset.clear();
#endif
        m_label_above.clear();
        m_active_field = 0;
        m_active_text.clear();
        m_dragging = false;
#ifdef PREFLIGHT_TEST_HOOKS
        // A focus asked for while nothing is drawn is dropped, not kept for a later frame
        m_test_focus.clear();
#endif
        return;
    }
    take_rows(plater);

    // A press anywhere but on the field that has the keyboard focus ends its edit before any control of this frame is
    // asked: ImGui lets no control take a press while another item is active, and the rows above the field are asked
    // before it
    if (m_active_field != 0 && ImGui::GetActiveID() == m_active_field && ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
        !ImGui::IsMouseHoveringRect(ImVec2(float(m_active_rect.left), float(m_active_rect.top)),
                                    ImVec2(float(m_active_rect.left + m_active_rect.width),
                                           float(m_active_rect.top + m_active_rect.height)),
                                    false))
        ImGuiPureWrap::left_inputs();
    const unsigned int last_field = m_active_field;
    const std::string last_text = m_active_text;
    m_active_field = 0;

    const ImGuiStyle &style = ImGui::GetStyle();
    // The scale of the window's width and opening margin. On Windows the wrapper's style scale is 1 at every display
    // setting while the font follows the display and the application's font size, so the scale is the font's: its
    // size over the size the width is given for, in tenths and rounded up, so that the window is never narrower
    // against its text than at that size
#ifdef _WIN32
    m_scale = std::ceil(10.f * imgui->get_font_size() / DESIGN_FONT_SIZE) / 10.f;
#else
    m_scale = imgui->get_style_scaling();
#endif

    // The scene is the canvas less the strip the sidebar or the legend shows on it
    const Size size = canvas.get_canvas_size();
    const double left_panel = canvas.get_shown_left_panel();
    const double right_panel = canvas.get_shown_right_panel();
    m_scene = CalibrationRect{left_panel, 0., std::max(0., double(size.get_width()) - left_panel - right_panel),
                              double(size.get_height())};

    // The width and the margin in whole pixels: a scale in tenths can leave a product a hair under its whole number,
    // which ImGui floors
    const float width = std::round(WIDTH * m_scale);
    const float bar_height = ImGui::GetFrameHeight();
    // On the first frame after a test is opened, the window forgets the size that the test before left it. It is
    // placed with the bar's height, and the rows' height starts from 0, as on the first open of a session. With the
    // old height, keeping the window inside the scene could push it up and away from its opening place.
    const bool place_reset = m_state.place_reset;
    m_state.place_reset = false;
    if (place_reset)
        m_body_height = 0.f;
    const double height = !place_reset && m_rect.height > 0. ? m_rect.height : double(bar_height);
    // The sidebar stands on the left but in the legacy layout; the gizmo toolbar stands on the other side
    m_opening = calibration_window_opening(m_scene, !wxGetApp().legacy_prepare_layout(),
                                           double(canvas.get_main_toolbar_height()), double(width), height,
                                           double(std::round(OPENING_MARGIN * m_scale)));
    CalibrationRect wanted{m_rect.left, m_rect.top, double(width), height};
    if (place_reset)
    {
        wanted.left = m_opening.left;
        wanted.top = m_opening.top;
    }
#ifdef PREFLIGHT_TEST_HOOKS
    if (m_test_moved)
    {
        wanted.left = m_test_left;
        wanted.top = m_test_top;
        m_test_moved = false;
    }
#endif
    // Kept inside the scene each frame, so a smaller canvas, a strip shown or swapped and a drag all end inside
    const CalibrationRect placed = calibration_window_inside(wanted, m_scene);

    // Folded to its title bar, the window is the bar alone
    if (m_state.collapsed)
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(style.WindowPadding.x, 0.f));
    ImGui::SetNextWindowPos(ImVec2(float(placed.left), float(placed.top)), ImGuiCond_Always);
    ImGui::SetNextWindowSizeConstraints(ImVec2(width, 0.f), ImVec2(width, FLT_MAX));
    const int flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                      ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
                      ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoScrollbar |
                      ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoFocusOnAppearing;
    ImGuiPureWrap::begin(WINDOW_NAME, flags);
    if (m_state.collapsed)
        ImGui::PopStyleVar();

    WindowFrame frame{m_state, m_widget_ids};
    frame.last_field = last_field;
    frame.last_text = last_text;
    const ThemePalette &palette = active_palette();
    frame.text_colour = ImGui::GetColorU32(ImGuiCol_Text);
    frame.dim_colour = ImGui::GetColorU32(ImGuiCol_TextDisabled);
    frame.link_colour = ImGui::GetColorU32(Theme::Primary::GetImGuiColor());
    frame.hover_colour = ImGui::GetColorU32(ImGuiCol_FrameBgHovered);
    frame.warning_colour = tinted_background(palette.warning);
    frame.error_colour = tinted_background(palette.error);
    frame.field_width = ImGui::GetFontSize() * FIELD_WIDTH;
    // A Run row's field has its unit in the same column
    for (const CalibrationRow &row : m_rows)
        if (row.kind == CalibrationRowKind::Number ||
            (row.kind == CalibrationRowKind::Run && !row.measure_label.empty()))
            frame.unit_width = std::max(frame.unit_width,
                                        ImGui::CalcTextSize(row.unit.data(), row.unit.data() + row.unit.size()).x);
    frame.unit_width = std::min(frame.unit_width, ImGui::GetFontSize() * UNIT_WIDTH_MAX);
#ifdef PREFLIGHT_TEST_HOOKS
    frame.focus = m_test_focus;
    m_test_focus.clear();
#endif

    const ImVec2 window_pos = ImGui::GetWindowPos();
    const ImVec2 window_size = ImGui::GetWindowSize();
    const CalibrationRect drawn_rect{window_pos.x, window_pos.y, window_size.x, window_size.y};

    const CalibrationRow *title_row = nullptr;
    for (const CalibrationRow &row : m_rows)
        if (row.kind == CalibrationRowKind::Title)
        {
            title_row = &row;
            break;
        }
    RowBox title_box;
    std::optional<ImVec2> moved_to;
    draw_title_bar(frame, title_row != nullptr ? joined(title_row->parts) : std::string(), m_dragging, m_drag_dx,
                   m_drag_dy, moved_to, title_box);

    // The rows scroll under the bar where they are taller than the scene leaves room for
    float body_height = m_body_height;
    if (!m_state.collapsed)
    {
        ImGui::SetCursorScreenPos(
            ImVec2(window_pos.x + style.WindowPadding.x, window_pos.y + bar_height + style.ItemSpacing.y));
        const float room = std::max(1.f,
                                    float(m_scene.height) - bar_height - style.ItemSpacing.y - style.WindowPadding.y);
        // ImGui decides a child's scrollbar from the frame before: rows that fit take none, so a frame in which they
        // grew does not draw them narrower and below the window, which fits itself a frame later
        const ImGuiWindowFlags child_flags = m_body_height <= room ? ImGuiWindowFlags_NoScrollbar
                                                                   : ImGuiWindowFlags_None;
        ImGui::BeginChild("##rows", ImVec2(0.f, std::clamp(m_body_height, 1.f, room)), false, child_flags);
        // What the rows show is what the child shows of them, inside the window's own rectangle
        const ImVec2 child_pos = ImGui::GetWindowPos();
        frame.visible_min = ImVec2(std::max(child_pos.x, window_pos.x), std::max(child_pos.y, window_pos.y));
        frame.visible_max = ImVec2(std::min(child_pos.x + ImGui::GetWindowWidth(), window_pos.x + window_size.x),
                                   std::min(child_pos.y + ImGui::GetWindowHeight(), window_pos.y + window_size.y));
        draw_rows(frame, m_rows, title_box);
        body_height = ImGui::GetCursorPosY();
        ImGui::EndChild();
    }
    ImGuiPureWrap::end();

    if (title_row != nullptr && !title_box.empty())
        frame.drawn[title_row->id] = CalibrationRect{title_box.x0, title_box.y0, title_box.x1 - title_box.x0,
                                                     title_box.y1 - title_box.y0};
    const bool changed = !(drawn_rect == m_rect) || std::abs(body_height - m_body_height) > 0.5f;
    m_rect = drawn_rect;
    // ImGui sizes the window from what the frame before drew, so on the first frame after a test is opened the drawn
    // height is still the height of the test before. The bar's height is kept in its place, so the next frame also
    // places the window with the bar's height. From that frame on, ImGui sizes the window from the new test's rows.
    if (place_reset)
        m_rect.height = double(bar_height);
    m_body_height = body_height;
    m_drawn = std::move(frame.drawn);
#ifdef PREFLIGHT_TEST_HOOKS
    m_test_fields = std::move(frame.fields);
    m_test_label_top = std::move(frame.label_top);
    m_test_bar = std::move(frame.bar);
    m_test_reset = std::move(frame.reset);
#endif
    m_label_above = std::move(frame.label_above);
    m_active_field = frame.active_field;
    m_active_text = frame.active_text;
    m_active_rect = CalibrationRect{frame.active_min.x, frame.active_min.y, frame.active_max.x - frame.active_min.x,
                                    frame.active_max.y - frame.active_min.y};
    if (moved_to.has_value())
    {
        m_rect.left = moved_to->x;
        m_rect.top = moved_to->y;
    }

    // Frames while the size settles, while a step button repeats, during a drag and for a focus asked for. ImGui sizes
    // the window from what the frame before drew, so it takes its new size a frame after the rows that changed it, and
    // a frame is asked for after each frame that changed
    m_settling = changed ? m_settling + 1 : 0;
    const bool confirm = m_changed_last && !changed;
    m_changed_last = changed;
    if ((changed && m_settling <= SETTLE_FRAMES) || confirm || frame.step_held || m_dragging || !frame.focus.empty())
        imgui->set_requires_extra_frame();

    // What the user did, in the order it was drawn, after the window's frame
    for (const CalibrationWindowEvent &event : frame.events)
        handle(plater, event);
    // The frame was drawn before its events changed the state, and a key draws no frame behind it
    if (!frame.events.empty())
        imgui->set_requires_extra_frame();
}

void CalibrationWindow::handle(Plater &plater, const CalibrationWindowEvent &event)
{
    take_rows(plater);
    for (const CalibrationWindowAction &action : calibration_window_event(m_state, event, m_rows))
    {
        switch (action.kind)
        {
        case CalibrationWindowActionKind::SetPending:
            plater.set_calibration_pending_edit(action.id, action.text);
            break;
        case CalibrationWindowActionKind::ClearPending:
            plater.clear_calibration_pending_edit();
            break;
        case CalibrationWindowActionKind::CommitPending:
            plater.commit_calibration_edit();
            break;
        case CalibrationWindowActionKind::CommitDefault:
            plater.commit_calibration_default(action.id);
            break;
        case CalibrationWindowActionKind::CommitChoice:
            plater.commit_calibration_choice(action.id, action.text);
            break;
        case CalibrationWindowActionKind::Jump:
        {
            // A jump can ask about unsaved changes in a modal dialog, which is never opened inside a canvas frame
            const CalibrationRowLink link = action.link;
            plater.CallAfter([&plater, link]() { plater.jump_to_calibration_link(link); });
            break;
        }
        case CalibrationWindowActionKind::Restore:
            plater.restore_calibration_run(action.run);
            break;
        case CalibrationWindowActionKind::DeleteRun:
            plater.delete_calibration_run(action.run);
            break;
        case CalibrationWindowActionKind::SetMeasured:
            plater.set_calibration_measured(action.run, action.text);
            break;
        }
    }
}

void CalibrationWindow::leave_run_field(Plater &plater)
{
    // A Number field's edit is the plater's pending edit, which the plater commits itself
    static const std::string run_prefix = "run:";
    if (!m_state.edit.has_value() || m_state.edit->first.compare(0, run_prefix.size(), run_prefix) != 0)
        return;
    // The id copied first: the event changes the state that holds it
    const std::string id = m_state.edit->first;
    handle(plater, window_event(CalibrationWindowEventKind::Left, id));
}

#ifdef PREFLIGHT_TEST_HOOKS
std::string CalibrationWindow::probe(const Plater &plater) const
{
    // The rows as they now stand, should the plater have built them again since the last frame
    const std::vector<CalibrationRow> rows = plater.calibration_rows_count() == m_rows_count
                                                 ? m_rows
                                                 : plater.calibration_rows();
    // The window is drawn whenever a test is open, so it is hidden only while none is
    const char *window = !plater.is_calibration_open() ? "hidden" : m_state.collapsed ? "collapsed" : "shown";
    std::string folded = "[";
    for (const CalibrationSection section : m_state.folded)
        folded += (folded.size() > 1 ? ", " : "") + json_text(section_name(section));
    folded += "]";
    std::string list = "[";
    for (const CalibrationRow &row : rows)
        list += (list.size() > 1 ? ", " : "") +
                json_row(row, m_drawn, m_label_above, m_test_bar, m_test_reset, m_test_fields, m_test_label_top);
    list += "]";

    std::string out;
    out += json_field("window", json_text(window));
    out += json_field("rect", json_rect(m_rect));
    out += json_field("scene", json_rect(m_scene));
    out += json_field("opening", json_rect(m_opening));
    out += json_field("scale", json_number(m_scale));
    out += json_field("folded", folded);
    out += json_field("edit", m_state.edit.has_value() ? "{\"id\": " + json_text(m_state.edit->first) +
                                                             ", \"text\": " + json_text(m_state.edit->second) + "}"
                                                       : std::string("null"));
    out += json_field("all_runs", json_yes_no(m_state.all_runs));
    out += json_field("delete_asked", std::to_string(m_state.delete_asked));
    out += json_field("rows", list);
    return out;
}

void CalibrationWindow::test_move_to(float left, float top)
{
    m_test_moved = true;
    m_test_left = left;
    m_test_top = top;
}

void CalibrationWindow::test_focus(const std::string &row_id)
{
    m_test_focus = row_id;
}

bool CalibrationWindow::test_field_rect(const std::string &row_id, CalibrationRect &rect) const
{
    const auto at = m_test_fields.find(row_id);
    if (at == m_test_fields.end())
        return false;
    rect = at->second;
    return true;
}
#endif

} // namespace DSKY
