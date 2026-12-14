///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "OrcaImportDialog.hpp"
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "MsgDialog.hpp"
#include "ProfileExistsDialog.hpp"
#include "format.hpp"
#include "Widgets/TextInput.hpp"
#include "Widgets/UIColors.hpp"

#include <algorithm>

#include "luminary/presets/orca/OrcaConfigImporter.hpp"
#include "luminary/presets/bundle/PresetBundle.hpp"
#include "luminary/io/zip/miniz_extension.hpp"

#include <boost/filesystem.hpp>

#include <miniz.h>

#include <wx/button.h>
#include <wx/checkbox.h>
#include <wx/filedlg.h>
#include <wx/hyperlink.h>
#include <wx/sizer.h>
#include <wx/panel.h>
#include <wx/stattext.h>

namespace DSKY
{
using namespace Luminary;

// -----------------------------------------------------------------------
// OrcaImportResultsDialog
// -----------------------------------------------------------------------

OrcaImportResultsDialog::OrcaImportResultsDialog(wxWindow *parent, const OrcaConfigImporter::ImportResult &result)
    : DPIDialog(parent, wxID_ANY, _L("OrcaSlicer Import Results"), wxDefaultPosition, wxSize(700, 700),
                wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER)
{
    build_ui(result);

    // Apply dark theme: dark title bar, size grip removal, button theming
    wxGetApp().UpdateDlgDarkUI(this);

    // Re-apply custom colors that UpdateDlgDarkUI overrides with standard theme
    apply_theme_overrides();
}

void OrcaImportResultsDialog::on_dpi_changed(const wxRect &)
{
    if (m_scroll)
        m_scroll->msw_rescale();
    Fit();
    Refresh();
}

void OrcaImportResultsDialog::on_sys_color_changed()
{
    wxGetApp().UpdateDlgDarkUI(this);
    if (m_scroll)
        m_scroll->sys_color_changed();
    apply_theme_overrides();
    Refresh();
}

void OrcaImportResultsDialog::apply_theme_overrides()
{
    // Dialog uses PanelBackground (darker than InputBackground set by UpdateDlgDarkUI)
    SetBackgroundColour(UIColors::PanelBackground());
    SetForegroundColour(UIColors::PanelForeground());

    if (m_scroll)
    {
        // Reset scroll content panel, scrollbar track, and label backgrounds to match PanelBackground
        m_scroll->SetBackgroundColour(UIColors::PanelBackground());
        m_scroll->SetTrackColour(UIColors::PanelBackground());
        wxWindow *content = m_scroll->GetContentPanel();
        if (content)
        {
            content->SetBackgroundColour(UIColors::PanelBackground());
            for (auto *child : content->GetChildren())
            {
                if (dynamic_cast<wxStaticText *>(child) || dynamic_cast<wxPanel *>(child))
                    child->SetBackgroundColour(UIColors::PanelBackground());
            }
        }
    }

    // Error labels use the themed error color so they track the theme (not a fixed red).
    for (auto *label : m_error_labels)
        label->SetForegroundColour(UIColors::Error());

    // Bold section headings use the theme accent so they read as on-theme section dividers.
    for (auto *label : m_section_labels)
        label->SetForegroundColour(UIColors::AccentPrimary());

    // Explanatory subtitles stay dimmer secondary text for visual hierarchy.
    for (auto *label : m_subtitle_labels)
        label->SetForegroundColour(UIColors::SecondaryText());

    // OK button: let UpdateDlgDarkUI handle theming (matches standard dialog buttons)
}

void OrcaImportResultsDialog::build_ui(const OrcaConfigImporter::ImportResult &result)
{
    wxBoxSizer *outer_sizer = new wxBoxSizer(wxVERTICAL);

    // Custom scrollable panel with themed scrollbar
    m_scroll = new ScrollablePanel(this, wxID_ANY);
    wxWindow *content = m_scroll->GetContentPanel();

    wxBoxSizer *main_sizer = new wxBoxSizer(wxVERTICAL);

    // --- Errors section (at top, if any) ---
    if (!result.errors.empty() || !result.not_saved.empty())
    {
        wxStaticText *error_label = new wxStaticText(content, wxID_ANY, _L("Errors:"));
        error_label->SetFont(error_label->GetFont().Bold());
        m_error_labels.push_back(error_label);
        main_sizer->Add(error_label, 0, wxALL, 8);

        for (const auto &err : result.errors)
        {
            wxStaticText *item = new wxStaticText(content, wxID_ANY, wxString::FromUTF8(err));
            m_error_labels.push_back(item);
            main_sizer->Add(item, 0, wxLEFT | wxRIGHT | wxBOTTOM, 12);
        }

        // A profile whose file could not be saved, with the system's own sentence when it gave one
        for (const auto &profile : result.not_saved)
        {
            // TRN: In the import's list of errors. %1% is the profile's name, %2% the file's path, and %3% the
            // system's own sentence on why the file could not be saved, which can be empty.
            wxString line = format_wxstr(_L("The profile \"%1%\" was not imported because the file \"%2%\" could not "
                                            "be saved. %3%"),
                                         profile.name, profile.file, system_error_sentence(profile.error));
            line.Trim();
            wxStaticText *item = new wxStaticText(content, wxID_ANY, wxControl::EscapeMnemonics(line));
            m_error_labels.push_back(item);
            main_sizer->Add(item, 0, wxLEFT | wxRIGHT | wxBOTTOM, 12);
        }

        // Themed separator
        wxPanel *sep = new wxPanel(content, wxID_ANY, wxDefaultPosition, wxSize(-1, 1));
        sep->SetBackgroundColour(UIColors::HeaderDivider());
        main_sizer->Add(sep, 0, wxEXPAND | wxALL, 5);
    }

    // --- Section 1: Imported successfully ---
    {
        wxStaticText *summary_label = new wxStaticText(content, wxID_ANY, _L("Imported Successfully"));
        summary_label->SetFont(summary_label->GetFont().Bold());
        main_sizer->Add(summary_label, 0, wxALL, 8);

        // The width a line may take: the window's, less the margins of the scroll area and of the lines and the
        // scroll bar
        const int line_width = std::max(FromDIP(200), GetClientSize().GetWidth() - 2 * 5 - 2 * 12 - FromDIP(20));
        auto add_count = [&](const wxString &type, const std::vector<OrcaConfigImporter::ImportedProfile> &profiles)
        {
            if (profiles.empty())
                return;
            wxString text = wxString::Format("  %s: %zu", type, profiles.size());
            for (const auto &profile : profiles)
            {
                wxString line = wxString::FromUTF8(profile.name);
                if (!profile.renamed_from.empty())
                    // TRN: In the list of imported profiles. %1% is the name the profile is stored under, %2% the
                    // name the OrcaSlicer bundle gave it.
                    line = format_wxstr(_L("%1% (renamed from \"%2%\")"), profile.name, profile.renamed_from);
                // A name may hold "&", which a label would read as a mnemonic
                text += "\n    - " + wxControl::EscapeMnemonics(line);
            }
            wxStaticText *item = new wxStaticText(content, wxID_ANY, text);
            item->Wrap(line_width);
            main_sizer->Add(item, 0, wxLEFT | wxRIGHT | wxBOTTOM, 12);
        };

        add_count(_L("Printer profiles"), result.imported_printers);
        add_count(_L("Filament profiles"), result.imported_filaments);
        add_count(_L("Process profiles"), result.imported_prints);

        if (result.imported_printers.empty() && result.imported_filaments.empty() && result.imported_prints.empty())
        {
            wxStaticText *none = new wxStaticText(content, wxID_ANY, _L("  No profiles were imported."));
            main_sizer->Add(none, 0, wxLEFT | wxRIGHT | wxBOTTOM, 12);
        }
    }

    // Only show detail sections when at least one profile was actually imported
    bool any_imported = !result.imported_printers.empty() || !result.imported_filaments.empty() ||
                        !result.imported_prints.empty();
    if (any_imported)
    {
        // --- Section 2: Imported with changes (lossy mappings) ---
        if (!result.lossy_mappings.empty())
            add_section(main_sizer, content, _L("Imported with Changes"), result.lossy_mappings, 100, true);

        // --- Section 3: settings without a preFlight counterpart (Orca-only keys, and the keys of
        // features preFlight does not offer, such as arc fitting and thin wall detection) ---
        if (!result.dropped_keys.empty())
            add_section(main_sizer, content, _L("Skipped Settings"), result.dropped_keys, 120, false,
                        _L("These settings have no preFlight counterpart: they exist only in OrcaSlicer, or they "
                           "control a feature preFlight does not offer. They cannot be imported."));

        // --- Section 4: profiles to check before printing, grouped by type: filaments imported with the build plate
        // not heated, and profiles whose OrcaSlicer parent was not found ---
        if (!result.parents_not_found.empty() || !result.bed_not_heated.empty())
        {
            std::vector<std::string> entries;
            // Each profile's lines stay together, the profiles in the order they first appear. The group's label and
            // its count of profiles open its first profile's entry, on a line of their own.
            auto add_group = [&](Preset::Type type, const wxString &label)
            {
                std::vector<std::pair<std::string, std::vector<wxString>>> group;
                auto add_line = [&group](const std::string &name, const wxString &line)
                {
                    auto it = std::find_if(group.begin(), group.end(),
                                           [&name](const auto &profile) { return profile.first == name; });
                    if (it == group.end())
                    {
                        group.emplace_back(name, std::vector<wxString>());
                        it = std::prev(group.end());
                    }
                    it->second.push_back(line);
                };
                if (type == Preset::TYPE_FILAMENT)
                    for (const std::string &name : result.bed_not_heated)
                        // TRN: In the import's list of profiles to check. %1% is the name the filament profile is
                        // stored under. In OrcaSlicer a build plate temperature of 0 means the plate is not heated.
                        add_line(name, format_wxstr(_L("\"%1%\" sets its build plate temperature to 0 in OrcaSlicer, "
                                                       "so it was imported with the build plate not heated. If the "
                                                       "build plate should be heated, set its build plate "
                                                       "temperatures before printing."),
                                                    name));
                for (const auto &profile : result.parents_not_found)
                {
                    if (profile.type != type)
                        continue;
                    if (type == Preset::TYPE_FILAMENT)
                        // TRN: In the import's list of profiles to check. %1% is the name the filament profile is
                        // stored under, %2% the name of the OrcaSlicer built-in profile it is based on.
                        add_line(profile.name,
                                 format_wxstr(_L("\"%1%\" is based on the OrcaSlicer profile \"%2%\", which preFlight "
                                                 "cannot reference, so only the changed settings in \"%1%\" were "
                                                 "imported. Check its temperatures and other settings before "
                                                 "printing."),
                                              profile.name, profile.parent));
                    else
                        // TRN: In the import's list of profiles to check. %1% is the name the printer or process
                        // profile is stored under, %2% the name of the OrcaSlicer built-in profile it is based on.
                        add_line(profile.name,
                                 format_wxstr(_L("\"%1%\" is based on the OrcaSlicer profile \"%2%\", which preFlight "
                                                 "cannot reference, so only the changed settings in \"%1%\" were "
                                                 "imported. Check its settings before printing."),
                                              profile.name, profile.parent));
                }
                // One entry for each profile, its lines one under the other
                for (size_t i = 0; i < group.size(); ++i)
                {
                    wxString entry;
                    for (const wxString &line : group[i].second)
                    {
                        if (!entry.empty())
                            entry += "\n";
                        entry += line;
                    }
                    if (i == 0)
                        entry = wxString::Format("%s (%zu)", label, group.size()) + "\n" + entry;
                    entries.push_back(into_u8(entry));
                }
            };
            add_group(Preset::TYPE_PRINTER, _L("Printer profiles"));
            add_group(Preset::TYPE_FILAMENT, _L("Filament profiles"));
            add_group(Preset::TYPE_PRINT, _L("Process profiles"));
            add_section(main_sizer, content, _L("Profiles to Check"), entries, 120, true);
        }

        // --- Section 5: GCode warnings ---
        if (!result.gcode_warnings.empty())
            add_section(main_sizer, content, _L("GCode Warnings"), result.gcode_warnings, 80);
    }

    m_scroll->SetContentSizer(main_sizer);
    outer_sizer->Add(m_scroll, 1, wxEXPAND | wxALL, 5);

    // --- OK button (outside scroll area, pinned at bottom) ---
    wxBoxSizer *btn_sizer = new wxBoxSizer(wxHORIZONTAL);
    btn_sizer->AddStretchSpacer();
    m_ok_btn = new wxButton(this, wxID_OK, _L("OK"));
    btn_sizer->Add(m_ok_btn, 0, wxALL, 8);
    outer_sizer->Add(btn_sizer, 0, wxEXPAND | wxBOTTOM | wxRIGHT, 5);

    SetSizer(outer_sizer);
    CenterOnParent();
}

void OrcaImportResultsDialog::add_section(wxSizer *parent_sizer, wxWindow *parent, const wxString &title,
                                          const std::vector<std::string> &items, int height, bool double_space,
                                          const wxString &subtitle)
{
    // Section label
    wxString label = wxString::Format("%s (%zu)", title, items.size());
    wxStaticText *section_label = new wxStaticText(parent, wxID_ANY, label);
    section_label->SetFont(section_label->GetFont().Bold());
    m_section_labels.push_back(section_label);
    parent_sizer->Add(section_label, 0, wxLEFT | wxRIGHT | wxTOP, 8);

    if (!subtitle.empty())
    {
        wxStaticText *sub = new wxStaticText(parent, wxID_ANY, subtitle);
        m_subtitle_labels.push_back(sub);
        parent_sizer->Add(sub, 0, wxLEFT | wxRIGHT, 12);
    }

    // Themed read-only text area with custom scrollbar
    wxString separator = double_space ? "\n\n" : "\n";
    wxString all_text;
    for (const auto &item : items)
    {
        if (!all_text.empty())
            all_text += separator;
        all_text += wxString::FromUTF8(item);
    }

    auto *text_input = new ::TextInput(parent, all_text, "", "", wxDefaultPosition, wxSize(-1, height),
                                       wxTE_MULTILINE | wxTE_READONLY);
    wxGetApp().UpdateDarkUI(text_input);
    parent_sizer->Add(text_input, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 8);
}

// -----------------------------------------------------------------------
// Top-level import workflow
// -----------------------------------------------------------------------

void import_orca_bundle(wxWindow *parent)
{
    // Step 1: Check for unsaved preset changes
    if (!wxGetApp().check_and_save_current_preset_changes(_L("Importing OrcaSlicer bundle"), "", false))
        return;

    // Step 2: Warn the user that imported profiles will need manual review
    {
        wxDialog warn_dlg(parent, wxID_ANY, _L("OrcaSlicer Profile Import"), wxDefaultPosition, wxDefaultSize,
                          wxDEFAULT_DIALOG_STYLE);
        wxBoxSizer *sizer = new wxBoxSizer(wxVERTICAL);

        sizer->Add(new wxStaticText(&warn_dlg, wxID_ANY,
                                    _L("OrcaSlicer and preFlight use different parameter sets and defaults. "
                                       "Imported profiles will likely not match OrcaSlicer output exactly.\n\n"
                                       "Many OrcaSlicer settings are exclusive to Orca and have no matching "
                                       "preFlight setting. These will be skipped during import.")),
                   0, wxALL, 15);

        auto *learn_more = new wxGenericHyperlinkCtrl(&warn_dlg, wxID_ANY, _L("Learn more about Orca import"),
                                                      "https://preflight3d.com/features/orca-import");
        wxGetApp().tint_hyperlink(learn_more);
        sizer->Add(learn_more, 0, wxLEFT | wxRIGHT | wxBOTTOM, 15);

        sizer->Add(new wxStaticText(&warn_dlg, wxID_ANY,
                                    _L("You must carefully review all imported profiles before printing.")),
                   0, wxLEFT | wxRIGHT | wxBOTTOM, 15);

        sizer->Add(new wxStaticText(&warn_dlg, wxID_ANY, _L("Do you want to proceed?")), 0, wxLEFT | wxRIGHT | wxBOTTOM,
                   15);

        wxBoxSizer *btn_sizer = new wxBoxSizer(wxHORIZONTAL);
        btn_sizer->AddStretchSpacer();
        wxButton *btn_yes = new wxButton(&warn_dlg, wxID_YES, _L("Yes"));
        wxButton *btn_no = new wxButton(&warn_dlg, wxID_NO, _L("No"));
        btn_no->SetFocus();
        btn_no->SetDefault();
        btn_sizer->Add(btn_yes, 0, wxLEFT, 5);
        btn_sizer->Add(btn_no, 0, wxLEFT, 5);
        btn_yes->Bind(wxEVT_BUTTON, [&warn_dlg](wxCommandEvent &) { warn_dlg.EndModal(wxID_YES); });
        btn_no->Bind(wxEVT_BUTTON, [&warn_dlg](wxCommandEvent &) { warn_dlg.EndModal(wxID_NO); });

        sizer->Add(btn_sizer, 0, wxEXPAND | wxALL, 10);
        warn_dlg.SetSizerAndFit(sizer);
        wxGetApp().UpdateDlgDarkUI(&warn_dlg);
        warn_dlg.CenterOnParent();

        if (warn_dlg.ShowModal() != wxID_YES)
            return;
    }

    // Step 3: File picker
    wxFileDialog file_dlg(
        parent, _L("Select OrcaSlicer bundle to import:"), wxGetApp().app_config->get_last_dir(), "",
        "OrcaSlicer bundles (*.orca_printer;*.orca_filament;*.zip)|*.orca_printer;*.orca_filament;*.zip",
        wxFD_OPEN | wxFD_FILE_MUST_EXIST);
    if (file_dlg.ShowModal() != wxID_OK)
        return;

    wxString file_path = file_dlg.GetPath();
    wxGetApp().app_config->update_config_dir(boost::filesystem::path(file_path.ToUTF8().data()).parent_path().string());

    import_orca_bundle_file(parent, file_path);
}

void import_orca_bundle_file(wxWindow *parent, const wxString &file_path)
{
    // Step 4: Quick-read the manifest to show a preview dialog
    mz_zip_archive zip;
    memset(&zip, 0, sizeof(zip));
    if (!open_zip_reader(&zip, file_path.ToUTF8().data()))
    {
        show_error(parent, _L("Failed to open the selected file as a ZIP archive."));
        return;
    }

    // Read manifest
    std::string manifest_json;
    {
        int idx = mz_zip_reader_locate_file(&zip, "bundle_structure.json", nullptr, 0);
        if (idx >= 0)
        {
            size_t size = 0;
            void *data = mz_zip_reader_extract_to_heap(&zip, (mz_uint) idx, &size, 0);
            if (data)
            {
                manifest_json.assign(static_cast<const char *>(data), size);
                mz_free(data);
            }
        }
    }
    close_zip_reader(&zip);

    if (manifest_json.empty())
    {
        show_error(parent,
                   _L("No bundle_structure.json found in the archive. This may not be a valid OrcaSlicer bundle."));
        return;
    }

    auto manifest = OrcaConfigImporter::parse_manifest(manifest_json);

    // Validate that the manifest contains profiles: a valid ZIP with a corrupt or
    // unrecognized bundle_structure.json would otherwise silently show an empty options dialog.
    if (manifest.printer_configs.empty() && manifest.filament_configs.empty() && manifest.process_configs.empty())
    {
        show_error(parent, _L("The bundle contains no recognizable profiles. The file may be corrupt or in an "
                              "unsupported format."));
        return;
    }

    // Step 5: Show import options dialog
    wxDialog options_dlg(parent, wxID_ANY, _L("Import OrcaSlicer Bundle"), wxDefaultPosition, wxDefaultSize,
                         wxDEFAULT_DIALOG_STYLE);
    wxBoxSizer *dlg_sizer = new wxBoxSizer(wxVERTICAL);

    // Bundle info
    wxString info = wxString::Format(_L("Bundle: %s\nVersion: %s"), wxString::FromUTF8(manifest.printer_preset_name),
                                     wxString::FromUTF8(manifest.version));
    dlg_sizer->Add(new wxStaticText(&options_dlg, wxID_ANY, info), 0, wxALL, 10);

    wxPanel *sep = new wxPanel(&options_dlg, wxID_ANY, wxDefaultPosition, wxSize(-1, 1));
    sep->SetBackgroundColour(UIColors::HeaderDivider());
    dlg_sizer->Add(sep, 0, wxEXPAND | wxLEFT | wxRIGHT, 10);

    // Checkboxes for what to import
    wxCheckBox *chk_printer = new wxCheckBox(&options_dlg, wxID_ANY,
                                             wxString::Format(_L("Printer profiles (%zu)"),
                                                              manifest.printer_configs.size()));
    chk_printer->SetValue(!manifest.printer_configs.empty());
    chk_printer->Enable(!manifest.printer_configs.empty());
    dlg_sizer->Add(chk_printer, 0, wxALL, 10);

    wxCheckBox *chk_filament = new wxCheckBox(&options_dlg, wxID_ANY,
                                              wxString::Format(_L("Filament profiles (%zu)"),
                                                               manifest.filament_configs.size()));
    chk_filament->SetValue(!manifest.filament_configs.empty());
    chk_filament->Enable(!manifest.filament_configs.empty());
    dlg_sizer->Add(chk_filament, 0, wxLEFT | wxRIGHT | wxBOTTOM, 10);

    wxCheckBox *chk_process = new wxCheckBox(&options_dlg, wxID_ANY,
                                             wxString::Format(_L("Process profiles (%zu)"),
                                                              manifest.process_configs.size()));
    chk_process->SetValue(!manifest.process_configs.empty());
    chk_process->Enable(!manifest.process_configs.empty());
    dlg_sizer->Add(chk_process, 0, wxLEFT | wxRIGHT | wxBOTTOM, 10);

    wxBoxSizer *opt_btn_sizer = new wxBoxSizer(wxHORIZONTAL);
    opt_btn_sizer->AddStretchSpacer();
    opt_btn_sizer->Add(new wxButton(&options_dlg, wxID_OK, _L("Import")), 0, wxRIGHT, 5);
    opt_btn_sizer->Add(new wxButton(&options_dlg, wxID_CANCEL), 0);
    dlg_sizer->Add(opt_btn_sizer, 0, wxEXPAND | wxALL, 10);

    options_dlg.SetSizer(dlg_sizer);
    dlg_sizer->SetSizeHints(&options_dlg);
    options_dlg.CenterOnParent();

    // Apply dark theme: dark title bar, button theming, size grip removal
    wxGetApp().UpdateDlgDarkUI(&options_dlg);

    if (options_dlg.ShowModal() != wxID_OK)
        return;

    // Step 6: Run the import
    OrcaConfigImporter::ImportOptions opts;
    opts.import_printer = chk_printer->GetValue();
    opts.import_filaments = chk_filament->GetValue();
    opts.import_processes = chk_process->GetValue();

    if (!opts.import_printer && !opts.import_filaments && !opts.import_processes)
    {
        show_info(parent, _L("Nothing selected to import."), _L("Info"));
        return;
    }

    OrcaConfigImporter importer;
    // One intake for the import: it asks when a profile's name is already the user's and keeps the answer the
    // user gives for every later profile
    ProfileIntake intake(_u8L("Untitled"), [parent](const std::string &existing_name)
                         { return ask_profile_exists(parent, existing_name); });

    // Each extruder's filament is a pointer into the collection and the import's stores move the presets, so the
    // names are taken before the import and the extruders are set from them after it
    wxGetApp().preset_bundle->cache_extruder_filaments_names();

    OrcaConfigImporter::ImportResult import_result;
    try
    {
        import_result = importer.import_bundle(file_path.ToUTF8().data(), *wxGetApp().preset_bundle, opts, intake);
    }
    catch (const std::exception &ex)
    {
        // Don't return early: some profiles may have been saved before the exception.
        // Record the error and fall through to the results dialog so the user can see
        // exactly what was imported before the failure.
        import_result.errors.push_back(std::string("Import failed: ") + ex.what());
    }

    // Step 7: Rebuild extruder filaments and reload presets into the GUI.
    // The import added new presets to the collections, but ExtruderFilaments
    // still has the old count. Must resync before update_compatible or
    // load_current_presets iterate them (would crash on out-of-bounds access).
    try
    {
        wxGetApp().preset_bundle->reset_extruder_filaments();
        wxGetApp().preset_bundle->update_compatible(PresetSelectCompatibleType::Never);
        wxGetApp().load_current_presets();
    }
    catch (const std::exception &ex)
    {
        import_result.errors.push_back(std::string("Warning during preset reload: ") + ex.what());
    }

    // Step 8: Show results dialog
    OrcaImportResultsDialog results_dlg(parent, import_result);
    results_dlg.ShowModal();

    // The notice lists every imported value that changed on its way in: held to its range, converted as a load
    // converts it, or replaced by its default because it could not be saved
    if (!import_result.substitutions.empty())
        show_substitutions_info(import_result.substitutions);
}

} // namespace DSKY
