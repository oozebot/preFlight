///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2018 - 2023 David Kocík @kocikdav, Vojtěch Bubník @bubnikv, Oleksandra Iushchenko @YuSanka, Lukáš Matěna @lukasmatena, Vojtěch Král @vojtechkral
///|/ Copyright (c) 2018 Martin Loidl @LoidlM
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include <chrono>
#include <deque>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>
#include <boost/filesystem/path.hpp>

#include <wx/string.h>
#include <wx/event.h>
#include <wx/dialog.h>
#include <wx/bitmap.h>
#include <wx/variant.h>

#include "GUI_Utils.hpp"
#include "MsgDialog.hpp"
#include "../Utils/PrintHost.hpp"

class wxButton;
class wxTextCtrl;
class wxChoice;
class wxComboBox;
class wxDataViewCtrl;
class wxDataViewItem;
class wxDataViewListCtrl;
class wxDataViewEvent;
class wxStaticText;
class wxSplitterWindow;
class wxTimer;

namespace Luminary::PrintHostIO
{
struct DeleteTreeSummary;
}

namespace DSKY
{
using namespace Luminary;

class CustomMenu;
struct PrintHostFolderNode;
class PrintHostFolderModel;
class PrintHostFileListStore;
class PrintHostBrowserPane;

class PrintHostSendDialog : public DSKY::MsgDialog
{
public:
    // host is not owned and may be null. It is used only until ShowModal returns; a host that browses
    // folders gets the folder tree and file list while the printhost_folder_browser preference is on,
    // every other host, and every host with the preference off, gets the plain file name box.
    PrintHostSendDialog(const boost::filesystem::path &path, PrintHostPostUploadActions post_actions,
                        const wxArrayString &groups, const wxArrayString &storage_paths,
                        const wxArrayString &storage_names, const PrintHost *host);
    ~PrintHostSendDialog() override;

    // ShowModal()'s result when Save locally... closed the dialog: nothing is uploaded, and the caller runs the
    // local export once the dialog is gone
    static constexpr int ID_SAVE_LOCALLY = wxID_HIGHEST + 1;

    boost::filesystem::path filename() const;
    PrintHostPostUploadAction post_action() const;
    std::string group() const;
    std::string storage() const;

    virtual void EndModal(int ret) override;

private:
    wxTextCtrl *txt_filename;
    wxComboBox *combo_groups;
    wxComboBox *combo_storage;
    PrintHostPostUploadAction post_upload_action;
    wxString m_valid_suffix;
    wxString m_preselected_storage;
    wxArrayString m_paths;

    // Folder browsing, active only when the host supports it
    enum class StatusKind
    {
        Notice,
        Error
    };

    // An entry of the browser as a menu or the Delete key took it: the folder that lists it, its name and kind.
    // The top folder is the empty folder with the empty name.
    struct BrowseEntry
    {
        std::string folder;
        std::string name;
        bool is_dir{false};

        std::string path() const { return folder.empty() ? name : folder + "/" + name; }
    };

    void build_browser();
    void open_browser();
    PrintHostBrowseResult call_hook(const std::function<PrintHostBrowseResult(wxString &)> &call, wxString &error,
                                    bool busy_cursor = true);
    PrintHostBrowseResult load_node(PrintHostFolderNode *node, bool show_loading_row, wxString &error);
    void end_first_view(std::chrono::steady_clock::time_point started, size_t listings, const char *outcome);
    void queue_peeks(PrintHostFolderNode *node);
    void start_peeks();
    const char *peek_blocker() const;
    void on_peek_timer();
    size_t drop_peek_queue();
    void stop_peeks_after_failure();
    void cancel_peeks();
    void end_peek_run(const char *how, size_t skipped, size_t dropped);
    void load_path(const std::string &path, bool expand);
    void show_folder(PrintHostFolderNode *node, bool write);
    void fill_list(PrintHostFolderNode *node);
    void show_loading_row();
    void select_tree_node(PrintHostFolderNode *node);
    void refresh_node(PrintHostFolderNode *node);
    void report_failure(PrintHostBrowseResult result, const wxString &error, std::function<void()> retry);
    void set_status(const wxString &text, StatusKind kind, std::function<void()> retry);
    void clear_status();
    void on_tree_selection();
    void on_tree_expanding(wxDataViewEvent &evt);
    void on_tree_expanded(wxDataViewEvent &evt);
    void on_tree_activated(wxDataViewEvent &evt);
    void on_list_selection();
    void on_list_activated();
    void on_new_folder();
    void new_folder_in(const std::string &parent_path);
    void create_folder(const std::string &parent_path, const std::string &name);
    void on_refresh();
    void on_tree_context_menu(wxDataViewEvent &evt);
    void on_list_context_menu(wxDataViewEvent &evt);
    void on_menu_key(wxContextMenuEvent &evt, bool tree);
    void on_browser_key(wxKeyEvent &evt, bool tree);
    PrintHostFolderNode *take_tree_item(const wxDataViewItem &item);
    int take_list_item(const wxDataViewItem &item);
    void open_tree_menu(const wxDataViewItem &item, const wxPoint &screen_pos);
    void open_list_menu(const wxDataViewItem &item, const wxPoint &screen_pos);
    void show_browser_menu(wxDataViewCtrl *source, const wxPoint &screen_pos, const std::string *folder,
                           const BrowseEntry *entry);
    void release_browser_menu();
#ifndef _WIN32
    void on_menu_char_hook(wxKeyEvent &evt);
#endif
    void new_folder_from_menu(const std::string &folder, wxWindow *source);
    void run_delete(const BrowseEntry &entry, wxWindow *source, bool confirmed);
    bool confirm_delete(const BrowseEntry &entry);
    void refuse_delete(const wxString &text, const char *reason, std::function<void()> retry);
    PrintHostBrowseResult delete_folder(const BrowseEntry &entry, wxString &error,
                                        PrintHostIO::DeleteTreeSummary &summary);
    void show_delete_outcome(const BrowseEntry &entry, PrintHostBrowseResult result, const wxString &error,
                             const PrintHostIO::DeleteTreeSummary &summary);
    bool entry_listed(const BrowseEntry &entry) const;
    PrintHostFolderNode *node_on_path(const std::string &path, bool &complete) const;
    void refresh_after_change(const std::string &folder);
    bool box_path_as_listed(std::string &path) const;
    void move_box_out_of(const std::string &folder, PrintHostBrowseResult result);
    void on_box_edited();
    void validate_box();
    PrintHostFolderNode *box_folder_node() const;
    void follow_box();
    void update_mark();
    void write_box(const std::string &folder, const std::string &name);
    std::string box_name() const;
    wxVariant list_name_value(size_t row, bool marked) const;
    void load_icons();
    void apply_browser_colors();
    void on_sys_color_changed();

    const PrintHost *m_host{nullptr};
    bool m_browse{false};
    bool m_open_started{false};
    std::string m_recent_dir;
    std::string m_unusable_symbols;
    wxSplitterWindow *m_splitter{nullptr};
    wxDataViewCtrl *m_tree{nullptr};
    PrintHostFolderModel *m_tree_model{nullptr};
    wxDataViewListCtrl *m_list{nullptr};
    PrintHostFileListStore *m_list_store{nullptr};
    // The splitter's panes holding the tree and the list with their drawn scroll bars; Windows only, null elsewhere
    [[maybe_unused]] PrintHostBrowserPane *m_tree_pane{nullptr};
    [[maybe_unused]] PrintHostBrowserPane *m_list_pane{nullptr};
    wxStaticText *m_status{nullptr};
    wxButton *m_btn_retry{nullptr};
    wxStaticText *m_path_issue{nullptr};
    StatusKind m_status_kind{StatusKind::Notice};
    std::function<void()> m_retry;
    wxBitmap m_folder_bitmap;
    wxBitmap m_file_bitmap;
    // The rows of the file list, by index: the shown folder's folders, then its files
    std::vector<PrintHostDirEntry> m_list_entries;
    std::string m_list_dir;
    bool m_list_valid{false};
    int m_marked_row{-1};
    bool m_path_ok{true};
    bool m_following{false};
    bool m_filling_list{false};
    // Set from a Delete's start to its end, confirmation included; blocks a second Delete, the menus and the Delete key
    bool m_deleting{false};
    // The last right-click menu, which owns itself; closing the dialog hides it when it is still open
    std::weak_ptr<CustomMenu> m_browser_menu;
#ifndef _WIN32
    // Every right-click menu created on this dialog that may still be alive, closed ones included: each owns itself
    // and can outlive the dialog, so each is detached before the dialog's teardown would delete it
    std::vector<std::weak_ptr<CustomMenu>> m_created_menus;
#endif
    // Host calls in progress; a background peek never starts while one runs
    int m_host_calls{0};
    // Folder listings sent by this dialog, explicit and background
    size_t m_listings{0};
    // Set while open_browser lists the first view; its peeks are queued and start when it ends
    bool m_opening{false};
    // The background peeks: the paths of the folders waiting for a one-level listing, the next one first, and the
    // one-shot timer that runs them one at a time from the dialog's event loop
    std::deque<std::string> m_peek_queue;
    std::unique_ptr<wxTimer> m_peek_timer;
    // Set while the timer finds a peek may not start; a pause is counted once
    bool m_peek_paused{false};
    // The current run of background peeks, from its first queued folder until the queue drains, stops or is dropped
    bool m_peek_run_active{false};
    size_t m_peek_run_done{0};
    std::chrono::steady_clock::time_point m_peek_run_start;
};

class PrintHostQueueDialog : public DPIDialog
{
public:
    class Event : public wxEvent
    {
    public:
        size_t job_id;
        int progress = 0; // in percent
        wxString tag;
        wxString status;

        Event(wxEventType eventType, int winid, size_t job_id);
        Event(wxEventType eventType, int winid, size_t job_id, int progress);
        Event(wxEventType eventType, int winid, size_t job_id, wxString error);
        Event(wxEventType eventType, int winid, size_t job_id, wxString tag, wxString status);

        virtual wxEvent *Clone() const;
    };

    PrintHostQueueDialog(wxWindow *parent);

    void append_job(const PrintHostJob &job);
    void get_active_jobs(std::vector<std::pair<std::string, std::string>> &ret);

    virtual bool Show(bool show = true) override
    {
        if (!show)
            save_user_data(UDT_SIZE | UDT_POSITION | UDT_COLS);
        return DPIDialog::Show(show);
    }

protected:
    void on_dpi_changed(const wxRect &suggested_rect) override;
    void on_sys_color_changed() override;

private:
    enum Column
    {
        COL_ID,
        COL_PROGRESS,
        COL_STATUS,
        COL_HOST,
        COL_SIZE,
        COL_FILENAME,
        COL_ERRORMSG
    };

    enum JobState
    {
        ST_NEW,
        ST_PROGRESS,
        ST_ERROR,
        ST_CANCELLING,
        ST_CANCELLED,
        ST_COMPLETED,
    };

    enum
    {
        HEIGHT = 60,
        WIDTH = 30,
        SPACING = 5
    };

    enum UserDataType
    {
        UDT_SIZE = 1,
        UDT_POSITION = 2,
        UDT_COLS = 4
    };

    wxButton *btn_cancel;
    wxButton *btn_error;
    wxDataViewListCtrl *job_list;
    // Note: EventGuard prevents delivery of progress evts to a freed PrintHostQueueDialog
    EventGuard on_progress_evt;
    EventGuard on_error_evt;
    EventGuard on_cancel_evt;
    EventGuard on_info_evt;

    JobState get_state(int idx);
    void set_state(int idx, JobState);
    void on_list_select();
    void on_progress(Event &);
    void on_error(Event &);
    void on_cancel(Event &);
    void on_info(Event &);
    // This vector keep adress and filename of uploads. It is used when checking for running uploads during exit.
    std::vector<std::pair<std::string, std::string>> upload_names;
    void save_user_data(int);
    bool load_user_data(int, std::vector<int> &);
};

wxDECLARE_EVENT(EVT_PRINTHOST_PROGRESS, PrintHostQueueDialog::Event);
wxDECLARE_EVENT(EVT_PRINTHOST_ERROR, PrintHostQueueDialog::Event);
wxDECLARE_EVENT(EVT_PRINTHOST_CANCEL, PrintHostQueueDialog::Event);
wxDECLARE_EVENT(EVT_PRINTHOST_INFO, PrintHostQueueDialog::Event);
} // namespace DSKY
