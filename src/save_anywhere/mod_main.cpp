// save_anywhere - makes the pause menu's Save entry selectable anywhere once
// gameplay is live, and tags away-from-save-point saves with the current area's
// name instead of "Debug Save".
//
// Uses only the host's public C APIs (eternalsonata_save_api.h,
// eternalsonata_flag_api.h, eternalsonata_overworld_api.h) and degrades
// gracefully on older hosts that lack the newer location entry points.

#include <rex/logging.h>
#include <rex/runtime.h>
#include <rex/system/mod_plugin.h>
#include <rex/system/mod_registry.h>

#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>

#include <rexmod/eternalsonata_flag_api.h>
#include <rexmod/eternalsonata_overworld_api.h>
#include <rexmod/eternalsonata_save_api.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace {

// The game's own save_locations table (ids 2..86; 0 is "Debug Save" and 1 is
// "Game Clear"). Names use ": " where the raw BTX table has a newline.
struct LocationName {
  int id;
  const char* name;
};
constexpr LocationName kLocationNames[] = {
    {2, "Path to Tenuto: South Section"},
    {3, "Tenuto Village"},
    {4, "Ritardando"},
    {5, "Ritardando Sewers"},
    {6, "Heaven's Mirror Forest: Middle North"},
    {7, "Agogo Forest: Middle South"},
    {8, "Agogo Forest: North"},
    {9, "Agogo Village"},
    {10, "Chorus Plains: East Lake"},
    {11, "Fort Fermata: Central Road - North"},
    {12, "Fort Fermata: Over Central Road"},
    {13, "Hanon Hills: Midway"},
    {14, "Forte City"},
    {15, "Glissando Cliffs: Area 2"},
    {16, "Andantino's Secret Passage: North Section 2"},
    {17, "Adagio Swamp: West Side"},
    {18, "Cantabile Inn"},
    {19, "Woodblock Groves: Waterfall"},
    {20, "Lento Cemetery: Entrance to Spring"},
    {21, "Pirate Ship Dolce: Back Hallway"},
    {22, "Baroque City: Main Street"},
    {23, "Baroque Castle: First Floor - West Hallway"},
    {24, "Sharp Mountains: Eighth Point"},
    {25, "Wah Lava Cave: South Entrance"},
    {26, "Mandolin Church Grotto: North Section"},
    {27, "Aria Temple: Entrance"},
    {28, "Aria Temple: Gallery of Light"},
    {29, "Baroque City: Warp Room"},
    {30, "To Coda Ruins: Sincerity Island"},
    {31, "Mt. Rock: Entrance"},
    {32, "Mt. Rock: Near the Summit"},
    {33, "Elegy of the Moon"},
    {34, "Xylophone Tower: Third Floor"},
    {35, "Noise Dunes"},
    {36, "Double Reed Tower: West Tower - First Floor"},
    {37, "Double Reed Tower: West Tower - Seventh Floor"},
    {38, "Double Reed Tower: East Tower - Seventh Floor"},
    {39, "Double Reed Tower: Hourglass Road"},
    {40, "Mysterious Unison: Entrance"},
    {41, "Baroque Castle: Side Garden"},
    {42, "Double Reed Tower: Core"},
    {43, "Ritardando: Secret Hideout"},
    {44, "Agogo Forest: Middle North"},
    {45, "Chorus Plains: North Side"},
    {46, "Fort Fermata: Central Road - South"},
    {47, "Fort Fermata: West Side"},
    {48, "Fort Fermata: East Side"},
    {49, "Hanon Hills: South Section"},
    {50, "Forte Castle: Dungeon"},
    {51, "Adagio Swamp: East Side"},
    {52, "Woodblock Groves: North Center"},
    {53, "Andante: Entrance"},
    {54, "Lento Cemetery: Main Road"},
    {55, "Baroque Ship: West Hallway"},
    {56, "Pirate Ship Dolce: Deck"},
    {57, "Pirate Ship Dolce: Basement Level 4"},
    {58, "Sharp Mountains: Base"},
    {59, "Wah Lava Cave: North Entrance"},
    {60, "Wah Lava Cave: North Side 2"},
    {61, "Wah Lava Cave: Middle 2"},
    {62, "Mandolin Church Grotto: South Area"},
    {63, "Celesta Forest: West Side"},
    {64, "Aria Temple: Corridor"},
    {65, "To Coda Ruins: False Pride Island"},
    {66, "To Coda Ruins: Conceit Island"},
    {67, "To Coda Ruins: Resentment Island"},
    {68, "To Coda Ruins: Jealousy Island"},
    {69, "To Coda Ruins: Suspicion Island"},
    {70, "To Coda Ruins: Distress Island"},
    {71, "Cowbell Heights: Cello Tree"},
    {72, "Xylophone Tower: First Floor - Landing"},
    {73, "Xylophone Tower: Second Floor - Landing"},
    {74, "Double Reed Tower: West Tower - Third Floor"},
    {75, "Double Reed Tower: East Tower - Third Floor"},
    {76, "Pirate Ship Dolce: Basement Level 3"},
    {77, "Andantino's Secret Passage: Cavern - South"},
    {78, "Andantino's Secret Passage: South Section"},
    {79, "Lament: Mirror's Depths"},
    {80, "Lament: Mirror's Flipside"},
    {81, "Lament: Mirror's Surface"},
    {82, "Church of EZI: Placid Parish"},
    {83, "Lament: Fifth Eve - Full Moon"},
    {84, "Wah Lava Cave: Middle 3"},
    {85, "Church of EZI: Passion Proving Passage"},
    {86, "Lament: Mirror's Edge"},
};

std::string NormalizeAreaName(const char* raw) {
  std::string out;
  if (!raw) {
    return out;
  }
  for (const char* p = raw; *p; ++p) {
    if (*p == '\r') {
      continue;
    }
    if (*p == '\n') {
      if (!out.empty() && out.back() != ' ') {
        out += ": ";
      }
      continue;
    }
    out.push_back(*p);
  }
  while (!out.empty() && (out.front() == ' ' || out.front() == '\t')) {
    out.erase(out.begin());
  }
  while (!out.empty() && (out.back() == ' ' || out.back() == '\t')) {
    out.pop_back();
  }
  return out;
}

int LocationIdForAreaName(const std::string& norm) {
  for (const auto& entry : kLocationNames) {
    if (norm == entry.name) {
      return entry.id;
    }
  }
  return 0;
}

void* HostSymbol(const char* symbol) {
#if defined(_WIN32)
  return reinterpret_cast<void*>(GetProcAddress(GetModuleHandleA(nullptr), symbol));
#else
  return dlsym(RTLD_DEFAULT, symbol);
#endif
}

template <typename Fn>
void Resolve(Fn& out, const char* symbol) {
  out = reinterpret_cast<Fn>(HostSymbol(symbol));
}

struct HostApi {
  EternalSonataSetSaveAlwaysAllowedFn set_allowed = nullptr;
  EternalSonataCanSaveFn can_save = nullptr;
  EternalSonataGetPlayTimeFn play_time = nullptr;
  EternalSonataIsSaveInProgressFn in_progress = nullptr;
  EternalSonataGetSaveLocationFn get_location = nullptr;
  EternalSonataSetSaveLocationFn set_location = nullptr;
  EternalSonataSetSaveLocationNameFn set_location_name = nullptr;
};

class SaveAnywhereMod : public rex::system::IModPlugin {
 public:
  void AttachContext(const rex::system::ModHostContext* ctx) {
    runtime_ = ctx ? ctx->runtime : nullptr;
  }

  void OnModuleLaunched() override {
    Resolve(api_.set_allowed, "EternalSonataSetSaveAlwaysAllowed");
    Resolve(api_.can_save, "EternalSonataCanSave");
    Resolve(api_.play_time, "EternalSonataGetPlayTime");
    Resolve(api_.in_progress, "EternalSonataIsSaveInProgress");
    Resolve(api_.get_location, "EternalSonataGetSaveLocation");
    Resolve(api_.set_location, "EternalSonataSetSaveLocation");
    Resolve(api_.set_location_name, "EternalSonataSetSaveLocationName");

    if (!api_.set_allowed) {
      REXLOG_WARN("save_anywhere: this host has no save API; nothing to do");
      return;
    }

    auto* registry = runtime_ ? runtime_->mod_registry() : nullptr;
    if (!registry || !api_.can_save || !api_.play_time) {
      const int result = api_.set_allowed(1);
      if (result < 0) {
        REXLOG_WARN("save_anywhere: could not force the save gate ({})", result);
        return;
      }
      REXLOG_INFO("save_anywhere: Save is now selectable away from save points");
      return;
    }

    // Keep the gate closed during boot and title-screen save loads; open it
    // once the play clock advances and pause it while a save write is active.
    api_.set_allowed(0);
    applied_gate_ = 0;

    registry->RegisterTick([this] { Tick(); });
    registry->Subscribe(ETERNALSONATA_OVERWORLD_EVENT_AREA_ENTERED,
                        [this](const rex::system::ModRegistry::EventPayload& p) {
                          OnAreaEntered(p);
                        });
    registry->Subscribe(ETERNALSONATA_SAVE_EVENT_STARTED,
                        [this](const rex::system::ModRegistry::EventPayload& p) {
                          OnSaveStarted(static_cast<int>(p.u64));
                        });
    registry->Subscribe(ETERNALSONATA_SAVE_EVENT_COMPLETED,
                        [this](const rex::system::ModRegistry::EventPayload&) {
                          OnSaveFinished();
                        });
    registry->Subscribe(ETERNALSONATA_SAVE_EVENT_FAILED,
                        [this](const rex::system::ModRegistry::EventPayload&) {
                          OnSaveFinished();
                        });
    REXLOG_INFO("save_anywhere: armed (tick gate + area location tagging)");
  }

  void OnShutdown() override {
    if (api_.set_location_name) {
      api_.set_location_name("");
    }
    if (api_.set_allowed) {
      api_.set_allowed(0);
    }
  }

 private:
  void UpdateGateLocked(bool save_in_progress) {
    const int gate = (world_live_ && !save_in_progress) ? 1 : 0;
    if (gate != applied_gate_) {
      api_.set_allowed(gate);
      applied_gate_ = gate;
    }
  }

  void Tick() {
    const int cs = api_.can_save();
    const int pt = api_.play_time();
    const int ip = api_.in_progress ? api_.in_progress() : 0;

    std::lock_guard<std::mutex> lock(gate_mutex_);
    if (cs >= 0 && pt >= 0) {
      if (baseline_pt_ < 0) {
        baseline_pt_ = pt;
      } else if (!world_live_ && pt > baseline_pt_) {
        world_live_ = true;
        REXLOG_INFO("save_anywhere: play time advanced {} -> {}, gate open",
                    baseline_pt_, pt);
      }
    }
    UpdateGateLocked(ip == 1);
  }

  void OnAreaEntered(const rex::system::ModRegistry::EventPayload& p) {
    if (p.bytes.size() < sizeof(EternalSonataOverworldEvent)) {
      return;
    }
    EternalSonataOverworldEvent ev{};
    std::memcpy(&ev, p.bytes.data(), sizeof(ev));
    if (ev.action != ETERNALSONATA_OVERWORLD_ACTION_ENTER_AREA) {
      return;
    }
    ev.area_name[sizeof(ev.area_name) - 1] = '\0';
    const std::string norm = NormalizeAreaName(ev.area_name);
    if (norm.empty()) {
      return;
    }
    const int loc_id = LocationIdForAreaName(norm);
    {
      std::lock_guard<std::mutex> lock(area_mutex_);
      if (loc_id > 0) {
        cur_area_loc_id_ = loc_id;
        cur_area_name_.clear();
      } else {
        cur_area_loc_id_ = 0;
        cur_area_name_ = norm;
      }
    }
    // Also mark gameplay live on area_entered so platforms that do not drive
    // RegisterTick reliably (e.g. Android native renderer) still open the gate.
    {
      std::lock_guard<std::mutex> lock(gate_mutex_);
      if (!world_live_) {
        world_live_ = true;
        REXLOG_INFO("save_anywhere: entered field area [{}], gate open", norm);
      }
      const int ip = api_.in_progress ? api_.in_progress() : 0;
      UpdateGateLocked(ip == 1);
    }
  }

  void OnSaveFinished() {
    std::lock_guard<std::mutex> lock(gate_mutex_);
    UpdateGateLocked(false);
  }

  void OnSaveStarted(int slot) {
    {
      std::lock_guard<std::mutex> lock(gate_mutex_);
      UpdateGateLocked(true);
    }
    int loc_id = 0;
    std::string custom_name;
    {
      std::lock_guard<std::mutex> lock(area_mutex_);
      loc_id = cur_area_loc_id_;
      custom_name = cur_area_name_;
    }

    if (loc_id > 0) {
      if (api_.set_location_name) {
        api_.set_location_name("");
      }
      if (api_.get_location && api_.set_location && api_.get_location() == 0) {
        api_.set_location(loc_id);
        REXLOG_INFO("save_anywhere: slot {} tagged with stock location id {}", slot, loc_id);
      }
    } else if (!custom_name.empty() && api_.set_location_name) {
      const int rc = api_.set_location_name(custom_name.c_str());
      if (rc == ETERNALSONATA_SAVE_OK) {
        REXLOG_INFO("save_anywhere: slot {} tagged with custom location [{}]",
                    slot, custom_name);
      }
    }
  }

  HostApi api_{};
  rex::Runtime* runtime_ = nullptr;
  std::mutex gate_mutex_;
  int baseline_pt_ = -1;
  bool world_live_ = false;
  int applied_gate_ = -1;

  std::mutex area_mutex_;
  int cur_area_loc_id_ = 0;
  std::string cur_area_name_;
};

}  // namespace

extern "C" REX_MOD_PLUGIN_EXPORT uint32_t rex_mod_abi_version(void) {
  return rex::system::kModPluginAbiVersion;
}

extern "C" REX_MOD_PLUGIN_EXPORT rex::system::IModPlugin* rex_mod_create(
    uint32_t abi_version, const rex::system::ModHostContext* ctx) {
  if (abi_version != rex::system::kModPluginAbiVersion || !ctx) {
    return nullptr;
  }
  auto* mod = new SaveAnywhereMod();
  mod->AttachContext(ctx);
  return mod;
}
