///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2016 - 2023 Tomáš Mészáros @tamasmeszaros, Oleksandra Iushchenko @YuSanka, Vojtěch Bubník @bubnikv, Lukáš Matěna @lukasmatena, Lukáš Hejl @hejllukas, David Kocík @kocikdav, Enrico Turri @enricoturri1966, Vojtěch Král @vojtechkral
///|/ Copyright (c) 2018 Martin Loidl @LoidlM
///|/ Copyright (c) Slic3r 2015 Alessandro Ranellucci @alranel
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "format.hpp"
#include "I18N.hpp"

#include <LocalesUtils.hpp>

#include <algorithm>
#include <exception>
#include <string>
#include <vector>

#include <wx/utils.h>

#include <boost/algorithm/string.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/any.hpp>
#include <boost/filesystem.hpp>

#if __APPLE__
#import <IOKit/pwr_mgt/IOPMLib.h>
#elif _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include "boost/nowide/convert.hpp"
#endif

#include "AboutDialog.hpp"
#include "MsgDialog.hpp"
#include "format.hpp"

#include "luminary/layer/print/Print.hpp"
// data_dir, which this file reached transitively until Slicing.hpp stopped carrying the Utils.hpp
// umbrella.
#include "luminary/platform/paths/Paths.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "DSKY/Config/Snapshot.hpp"

namespace Luminary
{
class AppConfig;
} // namespace Luminary

namespace DSKY
{
using namespace Luminary;

#if __APPLE__
IOPMAssertionID assertionID;
#endif

void disable_screensaver()
{
#if __APPLE__
    CFStringRef reasonForActivity = CFSTR("preFlight");
    [[maybe_unused]] IOReturn success = IOPMAssertionCreateWithName(kIOPMAssertionTypeNoDisplaySleep,
                                                                    kIOPMAssertionLevelOn, reasonForActivity,
                                                                    &assertionID);
// ignore result: success == kIOReturnSuccess
#elif _WIN32
    SetThreadExecutionState(ES_DISPLAY_REQUIRED | ES_CONTINUOUS);
#endif
}

void enable_screensaver()
{
#if __APPLE__
    IOPMAssertionRelease(assertionID);
#elif _WIN32
    SetThreadExecutionState(ES_CONTINUOUS);
#endif
}

bool debugged()
{
#ifdef _WIN32
    return IsDebuggerPresent() == TRUE;
#else
    return false;
#endif /* _WIN32 */
}

void break_to_debugger()
{
#ifdef _WIN32
    if (IsDebuggerPresent())
        DebugBreak();
#endif /* _WIN32 */
}

const std::string &shortkey_ctrl_prefix()
{
    static const std::string str =
#ifdef __APPLE__
        "⌘"
#else
        "Ctrl+"
#endif
        ;
    return str;
}

const std::string &shortkey_alt_prefix()
{
    static const std::string str =
#ifdef __APPLE__
        "⌥"
#else
        "Alt+"
#endif
        ;
    return str;
}

void show_error(wxWindow *parent, const wxString &message, bool monospaced_font)
{
    ErrorDialog msg(parent, message, monospaced_font);
    msg.ShowModal();
}

void show_error(wxWindow *parent, const char *message, bool monospaced_font)
{
    assert(message);
    show_error(parent, wxString::FromUTF8(message), monospaced_font);
}

void show_error_id(int id, const std::string &message)
{
    auto *parent = id != 0 ? wxWindow::FindWindowById(id) : nullptr;
    show_error(parent, message);
}

void show_info(wxWindow *parent, const wxString &message, const wxString &title)
{
    //wxMessageDialog msg_wingow(parent, message, wxString(PREFLIGHT_APP_NAME " - ") + (title.empty() ? _L("Notice") : title), wxOK | wxICON_INFORMATION);
    MessageDialog msg_wingow(parent, message,
                             wxString(PREFLIGHT_APP_NAME " - ") + (title.empty() ? _L("Notice") : title),
                             wxOK | wxICON_INFORMATION);
    msg_wingow.ShowModal();
}

void show_info(wxWindow *parent, const char *message, const char *title)
{
    assert(message);
    show_info(parent, wxString::FromUTF8(message), title ? wxString::FromUTF8(title) : wxString());
}

void warning_catcher(wxWindow *parent, const wxString &message)
{
    //wxMessageDialog msg(parent, message, _L("Warning"), wxOK | wxICON_WARNING);
    MessageDialog msg(parent, message, _L("Warning"), wxOK | wxICON_WARNING);
    msg.ShowModal();
}

static wxString bold(const wxString &str)
{
    return wxString::Format("<b>%s</b>", str);
};

static wxString bold_string(const wxString &str)
{
    return wxString::Format("<b>\"%s\"</b>", str);
};

// A text read from a profile or a file, its "&", "<" and ">" written so the notice's markup shows it as it is
static wxString escaped_for_markup(const wxString &text)
{
    wxString out = text;
    out.Replace("&", "&amp;");
    out.Replace("<", "&lt;");
    out.Replace(">", "&gt;");
    return out;
}

static void add_config_substitutions(const ConfigSubstitutions &conf_substitutions, wxString &changes)
{
    changes += "<table>";
    for (const ConfigSubstitution &conf_substitution : conf_substitutions)
    {
        wxString new_val;
        const ConfigOptionDef *def = conf_substitution.opt_def;
        if (!def)
            continue;
        switch (def->type)
        {
        case coEnum:
        {
            auto opt = def->enum_def->enum_to_index(conf_substitution.new_value->getInt());
            new_val = opt.has_value() ? wxString("\"") + def->enum_def->value(*opt) + "\"" + " (" +
                                            _(from_u8(def->enum_def->label(*opt))) + ")"
                                      : _L("Undefined");
            break;
        }
        case coBool:
            new_val = conf_substitution.new_value->getBool() ? "true" : "false";
            break;
        case coBools:
            if (conf_substitution.new_value->nullable())
                for (const char v :
                     static_cast<const ConfigOptionBoolsNullable *>(conf_substitution.new_value.get())->values)
                    new_val += std::string(v == ConfigOptionBoolsNullable::nil_value() ? "nil"
                                           : v                                         ? "true"
                                                                                       : "false") +
                               ", ";
            else
                for (const char v : static_cast<const ConfigOptionBools *>(conf_substitution.new_value.get())->values)
                    new_val += std::string(v ? "true" : "false") + ", ";
            if (!new_val.empty())
                new_val.erase(new_val.begin() + new_val.size() - 2, new_val.end());
            break;
        default:
            // A number held to its option's limits, and any other type, as the option serializes it
            new_val = escaped_for_markup(from_u8(conf_substitution.new_value->serialize()));
            break;
        }

        changes += format_wxstr("<tr><td><b>\"%1%\" (%2%)</b></td><td>: ", def->opt_key, _(def->label)) +
                   format_wxstr(_L("%1% was substituted with %2%"),
                                bold_string(escaped_for_markup(from_u8(conf_substitution.old_value))), bold(new_val)) +
                   "</td></tr>";
    }
    changes += "</table>";
}

static wxString substitution_message(const wxString &changes)
{
    return _L("This configuration was likely produced by another slicer or by an older version of preFlight.") + " " +
           _L("The following values were substituted:") + "\n" + changes + "\n\n" +
           _L("Review the substitutions and adjust them if needed.");
}

// What the error box after Accept says of a profile file the rewrite left as it was
static wxString profile_rewrite_phrase(ProfileRewrite outcome)
{
    switch (outcome)
    {
    case ProfileRewrite::Unreadable:
        return _L("the file could not be read");
    case ProfileRewrite::Changed:
        return _L("the file has changed since it was listed");
    case ProfileRewrite::NotWritten:
        return _L("the file cannot be written or is a link, or the new file could not be written");
    case ProfileRewrite::Unstable:
        return _L("a setting of the file does not load back as it is saved");
    case ProfileRewrite::NotReplaced:
        return _L("the new file could not replace the old one");
    case ProfileRewrite::Written:
    case ProfileRewrite::Clean:
        break;
    }
    return wxString();
}

// Accept on the substitution notice: a configuration snapshot first, then each listed profile file saved as this
// version reads it. Nothing is written when the snapshot fails; a file left as it was is named in one error box.
static void accept_substituted_profile_files(const std::vector<const PresetConfigSubstitutions *> &entries)
{
    std::vector<ProfileRewriteResult> results;
    bool snapshot_failed = false;
    wxString snapshot_error;
    {
        // The busy cursor ends before any dialog is shown
        wxBusyCursor busy;
        try
        {
            Config::SnapshotDB::singleton().take_snapshot(
                *wxGetApp().app_config, Config::Snapshot::SNAPSHOT_USER,
                format(_u8L("Before accepting substituted values (profile files: %1%)"), entries.size()));
        }
        catch (const std::exception &err)
        {
            snapshot_failed = true;
            snapshot_error = from_u8(err.what());
        }
        if (!snapshot_failed)
        {
            results.reserve(entries.size());
            for (const PresetConfigSubstitutions *entry : entries)
                results.push_back(rewrite_profile_file(*entry));
        }
    }

    if (snapshot_failed)
    {
        DBG_COUNT_LOAD("SUBSTITUTIONS_SNAPSHOT_FAILED");
        show_error(nullptr, _L("Taking a configuration snapshot failed.") + "\n\n" +
                                escaped_for_markup(snapshot_error) + "\n\n" + _L("No profile file was changed."));
        return;
    }

    // One line per file left as it was; the reason is the rewrite's own English text
    wxString not_updated;
    for (size_t i = 0; i < entries.size(); ++i)
    {
        const ProfileRewriteResult &result = results[i];
        if (result.outcome == ProfileRewrite::Written || result.outcome == ProfileRewrite::Clean)
            continue;
        // The error box is marked, so the path and the reason are escaped to show as they are
        not_updated += "\n" + escaped_for_markup(from_u8(entries[i]->preset_file)) + ": " +
                       profile_rewrite_phrase(result.outcome);
        if (!result.reason.empty())
            not_updated += " (" + escaped_for_markup(from_u8(result.reason)) + ")";
    }
    if (!not_updated.empty())
        show_error(nullptr, _L("The following profile files were not updated:") + "\n" + not_updated);
}

void show_substitutions_info(const PresetsConfigSubstitutions &presets_config_substitutions)
{
    wxString changes;

    auto preset_type_name = [](Preset::Type type)
    {
        switch (type)
        {
        case Preset::TYPE_PRINT:
            return _L("Print settings");
        case Preset::TYPE_FILAMENT:
            return _L("Filament");
        case Preset::TYPE_PRINTER:
            return _L("Printer");
        case Preset::TYPE_PHYSICAL_PRINTER:
            return _L("Physical Printer");
        default:
            assert(false);
            return wxString();
        }
    };

    for (const PresetConfigSubstitutions &substitution : presets_config_substitutions)
    {
        changes += "\n\n" + format_wxstr("%1% : %2%", preset_type_name(substitution.preset_type),
                                         bold_string(escaped_for_markup(from_u8(substitution.preset_name))));
        if (!substitution.preset_file.empty())
            changes += format_wxstr(" (%1%)", escaped_for_markup(from_u8(substitution.preset_file)));

        add_config_substitutions(substitution.substitutions, changes);
    }

    // A listing that names profile files of the user offers to save them as this version reads them
    const std::vector<const PresetConfigSubstitutions *> profile_files = substituted_profile_files(
        presets_config_substitutions);
    if (profile_files.empty())
    {
        InfoDialog msg(nullptr,
                       _L("Configuration bundle was loaded, however some configuration values were not recognized."),
                       substitution_message(changes), true);
        msg.ShowModal();
        return;
    }

    wxString note = _L("The substituted values are already in use, whichever button you press.") + "\n\n" +
                    _L("Accept first saves a backup of all profiles (menu item Configuration Snapshots), then saves "
                       "each listed profile file as this version of preFlight reads it. Settings this version does "
                       "not know are removed from those files.") +
                    "\n\n" +
                    _L("Postpone leaves the files as they are. This notice is shown again the next time they are "
                       "loaded.") +
                    "\n\n" + format_wxstr(_L("Profile files listed: %1%"), profile_files.size());
    // An entry without a file is a built-in profile, which Accept does not change
    if (std::any_of(presets_config_substitutions.begin(), presets_config_substitutions.end(),
                    [](const PresetConfigSubstitutions &entry) { return entry.preset_file.empty(); }))
        note += "\n" + _L("Entries without a file are built-in profiles. Accept does not change them.");

    int answer = wxID_OK;
    {
        // The notice is gone before Accept writes or shows anything
        InfoDialog msg(nullptr,
                       _L("Configuration bundle was loaded, however some configuration values were not recognized."),
                       substitution_message(changes), true, note, _L("Accept"), _L("Postpone"));
        answer = msg.ShowModal();
    }
    // Only Accept writes; every other way of closing the notice writes nothing
    if (answer == wxID_APPLY)
        accept_substituted_profile_files(profile_files);
}

void show_substitutions_info(const ConfigSubstitutions &config_substitutions, const std::string &filename)
{
    wxString changes = "\n";
    add_config_substitutions(config_substitutions, changes);

    InfoDialog msg(
        nullptr,
        // The headline is a label, which would read an "&" in the file's name as a keyboard shortcut
        format_wxstr(_L("Configuration file \"%1%\" was loaded, however some configuration values were not recognized."),
                     wxControl::EscapeMnemonics(from_u8(filename))),
        substitution_message(changes), true);
    msg.ShowModal();
}

AppConfig *get_app_config()
{
    return wxGetApp().app_config;
}

wxString from_u8(const std::string &str)
{
    return wxString::FromUTF8(str.c_str());
}

std::string into_u8(const wxString &str)
{
    auto buffer_utf8 = str.utf8_str();
    return std::string(buffer_utf8.data());
}

wxString from_path(const boost::filesystem::path &path)
{
#ifdef _WIN32
    return wxString(path.string<std::wstring>());
#else
    return from_u8(path.string<std::string>());
#endif
}

boost::filesystem::path into_path(const wxString &str)
{
    return boost::filesystem::path(str.wx_str());
}

void about()
{
    AboutDialog dlg;
    dlg.ShowModal();
}

void desktop_open_datadir_folder()
{
    boost::filesystem::path path(data_dir());
    desktop_open_folder(std::move(path));
}

void desktop_open_folder(const boost::filesystem::path &path)
{
    if (!boost::filesystem::is_directory(path))
        return;

    // Execute command to open a file explorer, platform dependent.
#ifdef _WIN32
    const wxString widepath = path.wstring();
    const wchar_t *argv[] = {L"explorer", widepath.GetData(), nullptr};
    ::wxExecute(const_cast<wchar_t **>(argv), wxEXEC_ASYNC, nullptr);
#elif __APPLE__
    // The path text must outlive the argument array; a temporary would be gone before the execute.
    const std::string narrow = path.string();
    const char *argv[] = {"open", narrow.c_str(), nullptr};
    ::wxExecute(const_cast<char **>(argv), wxEXEC_ASYNC, nullptr);
#else
    // The path text must outlive the argument array; a temporary would be gone before the execute.
    const std::string narrow = path.string();
    const char *argv[] = {"xdg-open", narrow.c_str(), nullptr};
    desktop_execute(argv);
#endif
}

#ifdef __linux__
namespace
{
wxExecuteEnv get_appimage_exec_env()
{
    // If we're running in an AppImage container, we need to remove AppImage's env vars,
    // because they may mess up the environment expected by the file manager.
    // Mostly this is about LD_LIBRARY_PATH, but we remove a few more too for good measure.
    wxEnvVariableHashMap env_vars;
    wxGetEnvMap(&env_vars);

    env_vars.erase("APPIMAGE");
    env_vars.erase("APPDIR");
    env_vars.erase("LD_LIBRARY_PATH");
    env_vars.erase("LD_PRELOAD");
    env_vars.erase("UNION_PRELOAD");

    wxExecuteEnv exec_env;
    exec_env.env = std::move(env_vars);

    wxString owd;
    if (wxGetEnv("OWD", &owd))
    {
        // This is the original work directory from which the AppImage image was run,
        // set it as CWD for the child process:
        exec_env.cwd = std::move(owd);
    }
    return exec_env;
}
} // namespace
void desktop_execute(const char *argv[])
{
    // Check if we're running in an AppImage container, if so, we need to remove AppImage's env vars,
    // because they may mess up the environment expected by the file manager.
    // Mostly this is about LD_LIBRARY_PATH, but we remove a few more too for good measure.
    if (wxGetEnv("APPIMAGE", nullptr))
    {
        // We're running from AppImage
        wxExecuteEnv exec_env = get_appimage_exec_env();
        ::wxExecute(const_cast<char **>(argv), wxEXEC_ASYNC, nullptr, &exec_env);
    }
    else
    {
        // Looks like we're NOT running from AppImage, we'll make no changes to the environment.
        ::wxExecute(const_cast<char **>(argv), wxEXEC_ASYNC, nullptr, nullptr);
    }
}
void desktop_execute_get_result(wxString command, wxArrayString &output)
{
    output.Clear();
    //Check if we're running in an AppImage container, if so, we need to remove AppImage's env vars,
    // because they may mess up the environment expected by the file manager.
    // Mostly this is about LD_LIBRARY_PATH, but we remove a few more too for good measure.
    if (wxGetEnv("APPIMAGE", nullptr))
    {
        // We're running from AppImage
        wxExecuteEnv exec_env = get_appimage_exec_env();
        ::wxExecute(command, output, wxEXEC_SYNC | wxEXEC_NOEVENTS, &exec_env);
    }
    else
    {
        // Looks like we're NOT running from AppImage, we'll make no changes to the environment.
        ::wxExecute(command, output, wxEXEC_SYNC | wxEXEC_NOEVENTS);
    }
}
#endif // __linux__

#ifdef _WIN32
bool create_process(const boost::filesystem::path &path, const std::wstring &cmd_opt, std::string &error_msg)
{
    // find updater exe
    if (boost::filesystem::exists(path))
    {
        // Using quoted string as mentioned in CreateProcessW docs.
        std::wstring wcmd = L"\"" + path.wstring() + L"\"";
        if (!cmd_opt.empty())
            wcmd += L" " + cmd_opt;

        // additional information
        STARTUPINFOW si;
        PROCESS_INFORMATION pi;

        // set the size of the structures
        ZeroMemory(&si, sizeof(si));
        si.cb = sizeof(si);
        ZeroMemory(&pi, sizeof(pi));

        // start the program up
        if (CreateProcessW(NULL,        // the path
                           wcmd.data(), // Command line
                           NULL,        // Process handle not inheritable
                           NULL,        // Thread handle not inheritable
                           FALSE,       // Set handle inheritance to FALSE
                           0,           // No creation flags
                           NULL,        // Use parent's environment block
                           NULL,        // Use parent's starting directory
                           &si,         // Pointer to STARTUPINFO structure
                           &pi          // Pointer to PROCESS_INFORMATION structure (removed extra parentheses)
                           ))
        {
            // Close process and thread handles.
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
            return true;
        }
        else
            error_msg = "CreateProcessW failed to create process " + into_u8(path.wstring());
    }
    else
        error_msg = "Executable doesn't exists. Path: " + into_u8(path.wstring());
    return false;
}
#endif //_WIN32

bool has_illegal_characters(const wxString &wxs_name)
{
    const std::string name = into_u8(wxs_name);
    return has_illegal_characters(name);
}

bool has_illegal_characters(const std::string &name)
{
    for (size_t i = 0; i < std::strlen(illegal_characters); i++)
        if (name.find_first_of(illegal_characters[i]) != std::string::npos)
            return true;

    return false;
}

void show_illegal_characters_warning(wxWindow *parent)
{
    show_error(parent, format_wxstr("%1%\n%2% %3%", _L("The provided name is not valid;"),
                                    _L("the following characters are not allowed:"), illegal_characters));
}

} // namespace DSKY
