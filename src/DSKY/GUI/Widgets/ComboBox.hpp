///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include "TextInput.hpp"
#include "DropDown.hpp"

#define CB_NO_DROP_ICON DD_NO_DROP_ICON
#define CB_NO_TEXT DD_NO_TEXT

class ComboBox : public wxWindowWithItems<TextInput, wxItemContainer>
{
    std::vector<wxString> texts;
    std::vector<wxBitmapBundle> icons;
    std::vector<void *> datas;
    std::vector<wxClientDataType> types;

    DropDown drop;
    bool drop_down = false;
    bool text_off = false;
    bool m_readonly = false;
    // The left icon stays whatever the selection (SetFixedIcon), instead of following the selected item's icon
    bool fixed_icon = false;
    // Whether the arrow keys and type-ahead move the selection (the default) or only RETURN and ESCAPE act
    bool keyboard_selection = true;

public:
    ComboBox(wxWindow *parent, wxWindowID id, const wxString &value = wxEmptyString,
             const wxPoint &pos = wxDefaultPosition, const wxSize &size = wxDefaultSize, int n = 0,
             const wxString choices[] = NULL, long style = 0);

    DropDown &GetDropDown() { return drop; }

    bool SetFont(wxFont const &font) override;

    bool SetBackgroundColour(const wxColour &colour) override;
    bool SetForegroundColour(const wxColour &colour) override;
    bool Enable(bool enable = true) override;

    void SetBorderColor(StateColor const &color);

    int Append(const wxString &item, const wxBitmapBundle &bitmap = wxNullBitmap);
    int Append(const wxString &item, const wxBitmapBundle &bitmap, void *clientData);

    int Insert(const wxString &item, const wxBitmapBundle &bitmap, unsigned int pos);
    int Insert(const wxString &item, const wxBitmapBundle &bitmap, unsigned int pos, void *clientData);

    unsigned int GetCount() const override;

    int GetSelection() const override;

    void SetSelection(int n) override;

    // A left icon that stays whatever the selection; the per-item icons are then drawn in the list only
    void SetFixedIcon(const wxBitmapBundle &icon);

    // While off, UP, DOWN, LEFT, RIGHT and typed characters change nothing; RETURN and ESCAPE still close the list
    void SetKeyboardSelection(bool enable);

    virtual void Rescale() override;

    void SysColorsChanged();

    wxString GetValue() const;
    void SetValue(const wxString &value);

    void SetLabel(const wxString &label) override;
    wxString GetLabel() const override;

    void SetTextLabel(const wxString &label);
    wxString GetTextLabel() const;

    wxString GetString(unsigned int n) const override;
    void SetString(unsigned int n, wxString const &value) override;

    wxBitmap GetItemBitmap(unsigned int n);

    void OnKeyDown(wxKeyEvent &event);

protected:
    virtual int DoInsertItems(const wxArrayStringsAdapter &items, unsigned int pos, void **clientData,
                              wxClientDataType type) override;
    void DoClear() override;

    void DoDeleteOneItem(unsigned int pos) override;

    void *DoGetItemClientData(unsigned int n) const override;
    void DoSetItemClientData(unsigned int n, void *data) override;

    void OnEdit() override;

#ifdef __WIN32__
    WXLRESULT MSWWindowProc(WXUINT nMsg, WXWPARAM wParam, WXLPARAM lParam) override;
#endif

private:
    // some useful events
    void mouseDown(wxMouseEvent &event);
    void mouseMove(wxMouseEvent &event);
    void mouseWheelMoved(wxMouseEvent &event);
    void keyDown(wxKeyEvent &event);

    void sendComboBoxEvent();

    DECLARE_EVENT_TABLE()
};
