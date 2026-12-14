///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2017 - 2023 Vojtěch Bubník @bubnikv, David Kocík @kocikdav, Lukáš Matěna @lukasmatena, Filip Sykala @Jony01, Enrico Turri @enricoturri1966, Oleksandra Iushchenko @YuSanka, Vojtěch Král @vojtechkral
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include <set>
#include <map>
#include <string>

#include <boost/algorithm/string/trim_all.hpp>

#include "luminary/config/model/Config.hpp"
#include "luminary/core/Semver.hpp"

namespace Luminary
{

class AppConfig
{
public:
    enum class EAppMode : unsigned char
    {
        Editor,
        GCodeViewer
    };

    explicit AppConfig(EAppMode mode) : m_mode(mode) { this->reset(); }

    // Clear and reset to defaults.
    void reset();
    // Override missing or keys with their defaults.
    void set_defaults();

    // Load preFlight.ini from a user profile directory (or a datadir, if configured).
    // return error string or empty strinf
    std::string load();
    // Load from an explicit path.
    std::string load(const std::string &path);
    // Store preFlight.ini into a user profile directory (or a datadir, if configured).
    void save();

    // Does this config need to be saved?
    bool dirty() const { return m_dirty; }

    // Const accessor, it will return false if a section or a key does not exist.
    bool get(const std::string &section, const std::string &key, std::string &value) const
    {
        value.clear();
        auto it = m_storage.find(section);
        if (it == m_storage.end())
            return false;
        auto it2 = it->second.find(key);
        if (it2 == it->second.end())
            return false;
        value = it2->second;
        return true;
    }
    std::string get(const std::string &section, const std::string &key) const
    {
        std::string value;
        this->get(section, key, value);
        return value;
    }
    bool get_bool(const std::string &section, const std::string &key) const { return this->get(section, key) == "1"; }
    std::string get(const std::string &key) const
    {
        std::string value;
        this->get("", key, value);
        return value;
    }
    bool get_bool(const std::string &key) const { return this->get(key) == "1"; }
    bool set(const std::string &section, const std::string &key, const std::string &value)
    {
#ifndef NDEBUG
        {
            std::string key_trimmed = key;
            boost::trim_all(key_trimmed);
            assert(key_trimmed == key);
            assert(!key_trimmed.empty());
        }
#endif // NDEBUG
        std::string &old = m_storage[section][key];
        if (old != value)
        {
            old = value;
            m_dirty = true;
            return true;
        }
        return false;
    }
    bool set(const std::string &key, const std::string &value) { return this->set("", key, value); }
    bool has(const std::string &section, const std::string &key) const
    {
        auto it = m_storage.find(section);
        if (it == m_storage.end())
            return false;
        auto it2 = it->second.find(key);
        return it2 != it->second.end() && !it2->second.empty();
    }
    bool has(const std::string &key) const { return this->has("", key); }

    bool erase(const std::string &section, const std::string &key);

    bool has_section(const std::string &section) const { return m_storage.find(section) != m_storage.end(); }
    const std::map<std::string, std::string> &get_section(const std::string &section) const
    {
        auto it = m_storage.find(section);
        assert(it != m_storage.end());
        return it->second;
    }
    bool set_section(const std::string &section, std::map<std::string, std::string> data);
    bool clear_section(const std::string &section);

    typedef std::map<std::string, std::map<std::string, std::set<std::string>>> VendorMap;
    bool get_variant(const std::string &vendor, const std::string &model, const std::string &variant) const;
    bool set_variant(const std::string &vendor, const std::string &model, const std::string &variant, bool enable);
    bool set_vendors(const AppConfig &from) { return this->set_vendors(from.vendors()); }
    bool set_vendors(const VendorMap &vendors);
    bool set_vendors(VendorMap &&vendors);
    const VendorMap &vendors() const { return m_vendors; }

    // return recent/skein_directory or recent/config_directory or empty string.
    std::string get_last_dir() const;
    bool update_config_dir(const std::string &dir);
    bool update_skein_dir(const std::string &dir);

    //std::string 		get_last_output_dir(const std::string &alt) const;
    //void                update_last_output_dir(const std::string &dir);
    std::string get_last_output_dir(const std::string &alt, const bool removable = false) const;
    bool update_last_output_dir(const std::string &dir, const bool removable = false);

    // reset the current print / filament / printer selections, so that
    // the  PresetBundle::load_selections(const AppConfig &config) call will select
    // the first non-default preset when called.
    void reset_selections();

    // Get the default config path from Luminary::data_dir().
    std::string config_path() const;

    // Returns true if the user's data directory predates the config updating mechanism (no updating)
    bool legacy_datadir() const { return m_legacy_datadir; }
    void set_legacy_datadir(bool value) { m_legacy_datadir = value; }

    // Get the version check url.
    // This returns a hardcoded string unless it is overriden by "version_check_url" in the ini file.
    std::string version_check_url() const;
    // Get the release notes URL for displaying in the update dialog.
    std::string release_notes_url() const;
    // Get the url to the vendor index archive zip.
    std::string index_archive_url() const;
    // Get the url to the folder with vendor profile files.
    std::string profile_folder_url() const;

    // Returns the original application version found in the ini file before it was overwritten
    // by the current version
    Semver orig_version() const { return m_orig_version; }

    // Does the config file exist?
    bool exists() const;

    std::vector<std::string> get_recent_projects() const;
    bool set_recent_projects(const std::vector<std::string> &recent_projects);

    bool set_mouse_device(const std::string &name, double translation_speed, double translation_deadzone,
                          float rotation_speed, float rotation_deadzone, double zoom_speed, bool swap_yz);
    std::vector<std::string> get_mouse_device_names() const;
    bool get_mouse_device_translation_speed(const std::string &name, double &speed) const
    {
        return get_3dmouse_device_numeric_value(name, "translation_speed", speed);
    }
    bool get_mouse_device_translation_deadzone(const std::string &name, double &deadzone) const
    {
        return get_3dmouse_device_numeric_value(name, "translation_deadzone", deadzone);
    }
    bool get_mouse_device_rotation_speed(const std::string &name, float &speed) const
    {
        return get_3dmouse_device_numeric_value(name, "rotation_speed", speed);
    }
    bool get_mouse_device_rotation_deadzone(const std::string &name, float &deadzone) const
    {
        return get_3dmouse_device_numeric_value(name, "rotation_deadzone", deadzone);
    }
    bool get_mouse_device_zoom_speed(const std::string &name, double &speed) const
    {
        return get_3dmouse_device_numeric_value(name, "zoom_speed", speed);
    }
    bool get_mouse_device_swap_yz(const std::string &name, bool &swap) const
    {
        return get_3dmouse_device_numeric_value(name, "swap_yz", swap);
    }

    static const std::string SECTION_FILAMENTS;
    static const std::string SECTION_EMBOSS_STYLE;

private:
    template<typename T>
    bool get_3dmouse_device_numeric_value(const std::string &device_name, const char *parameter_name, T &out) const
    {
        std::string key = std::string("mouse_device:") + device_name;
        auto it = m_storage.find(key);
        if (it == m_storage.end())
            return false;
        auto it_val = it->second.find(parameter_name);
        if (it_val == it->second.end())
            return false;
        out = T(string_to_double_decimal_point(it_val->second));
        return true;
    }

    // Type of application: Editor or GCodeViewer
    EAppMode m_mode{EAppMode::Editor};
    // Map of section, name -> value
    std::map<std::string, std::map<std::string, std::string>> m_storage;
    // Map of enabled vendors / models / variants
    VendorMap m_vendors;
    // Has any value been modified since the config.ini has been last saved or loaded?
    bool m_dirty;
    // The last save failed: a run of failed saves is logged and counted once, a successful save resets it
    bool m_save_failed{false};
    // Original version found in the ini file before it was overwritten
    Semver m_orig_version;
    // Whether the existing version is before system profiles & configuration updating
    bool m_legacy_datadir;
};

} // namespace Luminary
