///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include "GUI_Utils.hpp"
#include "Widgets/ScrollablePanel.hpp"

#include <string>
#include <vector>

#include "luminary/presets/orca/OrcaConfigImporter.hpp"

class wxButton;
class wxStaticText;

namespace DSKY
{
using namespace Luminary;

// Dialog shown after import completes, displaying the four-section results report.
class OrcaImportResultsDialog : public DPIDialog
{
public:
    OrcaImportResultsDialog(wxWindow *parent, const OrcaConfigImporter::ImportResult &result);

protected:
    void on_dpi_changed(const wxRect &) override;
    void on_sys_color_changed() override;

private:
    void build_ui(const OrcaConfigImporter::ImportResult &result);
    void apply_theme_overrides();

    // Add a labeled read-only text area section with optional subtitle.
    void add_section(wxSizer *parent_sizer, wxWindow *parent, const wxString &title,
                     const std::vector<std::string> &items, int height, bool double_space = false,
                     const wxString &subtitle = "");

    ScrollablePanel *m_scroll{nullptr};
    wxButton *m_ok_btn{nullptr};
    std::vector<wxStaticText *> m_error_labels;
    std::vector<wxStaticText *> m_section_labels;  // bold section headings -> accent
    std::vector<wxStaticText *> m_subtitle_labels; // explanatory subtitles -> secondary text
};

// Runs the OrcaSlicer import from the MainFrame menu: offers to save preset changes, warns that imported profiles
// need review and lets the user pick a bundle, then imports it with import_orca_bundle_file.
void import_orca_bundle(wxWindow *parent);

// Imports the bundle at file_path: shows its manifest and lets the user choose what to import, runs the import,
// reloads the presets and shows the results.
void import_orca_bundle_file(wxWindow *parent, const wxString &file_path);

} // namespace DSKY
