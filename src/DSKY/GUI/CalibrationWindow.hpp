///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include "luminary/calibration/CalibrationWindowModel.hpp"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace DSKY
{

class Plater;
class GLCanvas3D;

// The calibration window: a window that floats on the 3D canvas, drawn from the rows of the open test.
class CalibrationWindow
{
public:
    // The window's width at 100 percent scale, in pixels.
    static constexpr float WIDTH = 340.f;

    // Draws the window of the open test on the canvas, which is the one shown, and acts on what the user did
    // in it. It draws on every frame while a calibration is open and nothing while none is. It takes the rows
    // from the plater again when the plater's count of them has changed, never otherwise.
    void render(Plater &plater, GLCanvas3D &canvas);

    // One event of the window, as render sends it for what the user did: the state is changed, and each thing
    // the plater is asked is carried out through the plater's own functions, in order. A jump runs after the
    // frame.
    void handle(Plater &plater, const Luminary::CalibrationWindowEvent &event);

    // Where a run's field is in edit, handles Left for it, as when the user leaves the field, so that its text is
    // kept. Nothing happens while no field or a Number field is in edit.
    void leave_run_field(Plater &plater);

#ifdef PREFLIGHT_TEST_HOOKS
    // The window for the calibration test hook, as the fields of one JSON line: its state, its rectangle and
    // the scene's as the last frame drew them, the scale, and each row with its rectangle, the box of a Switch
    // row, the top of the label's first line, and a Run row's field label and sentence.
    std::string probe(const Plater &plater) const;
    // The window put where a drag of its title bar would leave it, in canvas pixels, at the next frame.
    void test_move_to(float left, float top);
    // The keyboard put into the field of that row at the next frame.
    void test_focus(const std::string &row_id);
    // True with rect the text field of the Number row or the Run row row_id, or the box of the Switch row row_id, as
    // the last frame drew it, in the probe's pixels, cut to what the rows' view shows; false, rect untouched, where the
    // last frame drew no such control or the view shows none of it.
    bool test_field_rect(const std::string &row_id, Luminary::CalibrationRect &rect) const;
#endif

private:
    // The plater's rows taken again where its count of them has moved; a row of a kind with no drawing is counted
    void take_rows(const Plater &plater);

    Luminary::CalibrationWindowState m_state;
    std::vector<Luminary::CalibrationRow> m_rows;
    uint64_t m_rows_count = 0;                                // the plater's count when m_rows was taken
    Luminary::CalibrationRect m_rect, m_scene;                // as the last frame drew them
    std::map<std::string, Luminary::CalibrationRect> m_drawn; // each row drawn in the last frame, by its id
    Luminary::CalibrationRect m_opening;                      // the opening place as the last frame computed it
    float m_scale = 1.f;                                      // the scale of the width and margin in the last frame
    std::vector<std::string> m_label_above;                   // the rows whose label the last frame put above
    std::map<std::string, int> m_widget_ids;                  // each row's widget identity, given at its first frame
    float m_body_height = 0.f;                                // the rows' height as the last frame laid them out
    int m_settling = 0;                                       // frames asked for in a row while the size settles
    bool m_changed_last = false;                              // the last frame changed the window's size or rows
    unsigned int m_active_field = 0;                          // the field that held the keyboard in the last frame
    std::string m_active_text;                                // the text its InputText left in the buffer
    Luminary::CalibrationRect m_active_rect;                  // that field's rectangle
    bool m_dragging = false;                                  // the title bar is being dragged
    float m_drag_dx = 0.f, m_drag_dy = 0.f;                   // the pointer's distance from the window's corner
#ifdef PREFLIGHT_TEST_HOOKS
    bool m_test_moved = false; // a place asked for by the hook, taken at the next frame
    float m_test_left = 0.f, m_test_top = 0.f;
    std::string m_test_focus; // the row whose field takes the keyboard at the next frame
    // Each Number row's text field and each Switch row's box drawn in the last frame, cut to the rows' view, by its id
    std::map<std::string, Luminary::CalibrationRect> m_test_fields;
    // The top of each label's first line drawn in the last frame, by its row's id
    std::map<std::string, float> m_test_label_top;
    // The rows that drew a line over a background and the rows that drew their reset arrow, in the last frame
    std::vector<std::string> m_test_bar, m_test_reset;
#endif
};

} // namespace DSKY
