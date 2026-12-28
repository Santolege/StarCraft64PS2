// Lightweight no-op mod subsystem stubs for PlayStation 2 (avoids sljit/miniz/json bloat).
#include "librecomp/mods.hpp"
#include "librecomp/game.hpp"
#include <filesystem>
#include <string>
#include <vector>

namespace N64Recomp {
    struct LiveGeneratorOutput {};
    struct ShimFunction {};
    struct Context {};
}

namespace recomp::mods {

class DynamicLibrary {};

std::string error_to_string(ModOpenError) { return "unsupported"; }
std::string error_to_string(ModLoadError) { return "unsupported"; }

ModHandle::~ModHandle() = default;
ModHandle::ModHandle(ModHandle&&) = default;
ModHandle& ModHandle::operator=(ModHandle&&) = default;

ModContext::ModContext() = default;
ModContext::~ModContext() = default;

void ModContext::register_game(const std::string&) {}
void ModContext::set_mods_config_path(const std::filesystem::path&) {}
void ModContext::set_mod_config_directory(const std::filesystem::path&) {}
void ModContext::register_embedded_mod(const std::string&, std::span<const uint8_t>) {}
void ModContext::register_deprecated_mod(const std::string&, DeprecationStatus, const Version&) {}
std::vector<ModOpenErrorDetails> ModContext::scan_mod_folder(const std::filesystem::path&) { return {}; }
void ModContext::load_mods_config() {}
void ModContext::close_mods() {}
void ModContext::enable_mod(const std::string&, bool, bool) {}
bool ModContext::is_mod_enabled(const std::string&) const { return false; }
bool ModContext::is_mod_auto_enabled(const std::string&) const { return false; }
bool ModContext::is_mod_deprecated(const std::string&, const Version&) const { return false; }
DeprecationStatus ModContext::get_mod_deprecation_status(const std::string&) const { return DeprecationStatus{}; }
Version ModContext::get_mod_deprecation_version(const std::string&) const { return {}; }
size_t ModContext::num_opened_mods() { return 0; }
std::vector<ModLoadErrorDetails> ModContext::load_mods(const GameEntry&, const std::string&, uint8_t*, int32_t, uint32_t& ram_used) {
    ram_used = 0;
    return {};
}
void ModContext::unload_mods() {}
std::string ModContext::get_mod_id_from_filename(const std::filesystem::path&) const { return {}; }
std::filesystem::path ModContext::get_mod_filename(const std::string&) const { return {}; }
size_t ModContext::get_mod_order_index(const std::string&) const { return 0; }
size_t ModContext::get_mod_order_index(size_t) const { return 0; }
std::optional<ModDetails> ModContext::get_details_for_mod(const std::string&) const { return std::nullopt; }
std::vector<ModDetails> ModContext::get_all_mod_details(const std::string&) { return {}; }
size_t ModContext::game_mode_count(const std::string&, bool) const { return 0; }
recomp::Version ModContext::get_mod_version(size_t) { return {}; }
std::string ModContext::get_mod_id(size_t) { return {}; }
void ModContext::set_mod_index(const std::string&, const std::string&, size_t) {}
const config::ConfigSchema& ModContext::get_mod_config_schema(const std::string&) const { return empty_schema; }
config::Config* ModContext::get_mod_config(const std::string&) { return nullptr; }
const std::vector<char>& ModContext::get_mod_thumbnail(const std::string&) const { return empty_bytes; }
void ModContext::set_mod_config_value(size_t, const std::string&, const config::ConfigValueVariant&) {}
void ModContext::set_mod_config_value(const std::string&, const std::string&, const config::ConfigValueVariant&) {}
config::ConfigValueVariant ModContext::get_mod_config_value(size_t, const std::string&) const { return {}; }
config::ConfigValueVariant ModContext::get_mod_config_value(const std::string&, const std::string&) const { return {}; }
std::string ModContext::get_latest_game_mode_id() const { return {}; }
void ModContext::set_latest_game_mode_id(const std::string&) {}
ModContentTypeId ModContext::register_content_type(const ModContentType&) { return ModContentTypeId{}; }
bool ModContext::register_container_type(const std::string&, const std::vector<ModContentTypeId>&, bool) { return true; }
std::string ModContext::get_mod_display_name(size_t) const { return {}; }
std::filesystem::path ModContext::get_mod_path(size_t) const { return {}; }
std::pair<std::string, std::string> ModContext::get_mod_import_info(size_t, size_t) const { return {}; }
DependencyStatus ModContext::is_dependency_met(size_t, const std::string&) const { return DependencyStatus{}; }

void register_config_exports() {}
void register_hook_exports() {}
void run_hook(uint8_t*, recomp_context*, size_t) {}

} // namespace recomp::mods

extern "C" void recomp_trigger_event(uint8_t*, recomp_context*, uint32_t) {}
