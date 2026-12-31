// ncaafootball14 - ReXGlue Recompiled Project

#pragma once

#include <atomic>
#include <cstdlib>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/memory/utils.h>
#include <rex/rex_app.h>

#include "ncaa14_cluster_trace.h"
#include "ncaa14_highlight_trace.h"
#include "ncaa14_launcher.h"
#include "ncaa14_resource_load_trace.h"
#include "ncaa14_shadow_trace.h"
#include "ncaa14_service_trace.h"

// The load-flow step that requests in-game services, the step that drains that
// request, and the loading-state transition into pregame.
REX_EXTERN(__imp__sub_82836FD0);
REX_EXTERN(__imp__sub_82837750);
REX_EXTERN(__imp__sub_824F9EA8);

namespace ncaa14 {

// Guest addresses for the base disc (0.0.0.2, no title update).
constexpr uint32_t kStartInGameServicesStep = 0x82836FD0;
constexpr uint32_t kDrainServicesStep = 0x82837750;
constexpr uint32_t kLoadingTransition = 0x824F9EA8;
constexpr uint32_t kFlowDrainReceiverPtr = 0x83DD1A38;
constexpr uint32_t kGameIdMgrPtr = 0x83E51888;

// A mascot game can reach pregame before the queued service request is drained,
// so the transition waits for the GameIDMgr singleton to exist.
inline std::atomic<bool> g_ingame_services_requested{false};
inline std::atomic<uint32_t> g_transition_deferrals{0};

// About 10 s of loading frames; if the services never come up, proceed rather
// than hang.
constexpr uint32_t kMaxTransitionDeferrals = 300;

}  // namespace ncaa14

REX_HOOK_RAW(ncaa14_fix_start_ingame_services) {
  if (ncaa14::trace::Enabled()) {
    ncaa14::trace::Mark(base, "start-services enter", ctx.lr, ctx.r3.u32);
  }
  __imp__sub_82836FD0(ctx, base);
  if (ncaa14::trace::Enabled()) {
    ncaa14::trace::MarkDone(base, "start-services exit", ctx.r3.u32);
  }
  if ((ctx.r3.u32 & 0xFF) != 0) {
    ncaa14::g_ingame_services_requested.store(true, std::memory_order_release);
  }
}

REX_HOOK_RAW(ncaa14_fix_loading_transition) {
  if (ncaa14::g_ingame_services_requested.load(std::memory_order_acquire)) {
    auto guest_u32 = [base](uint32_t address) {
      return rex::memory::load_and_swap<uint32_t>(base + address);
    };
    // Keep running the drain step the loading state ran every frame, so that
    // entering pregame does not stop the queue being serviced.
    const uint32_t receiver = guest_u32(ncaa14::kFlowDrainReceiverPtr);
    uint32_t drained = 1;
    if (receiver != 0) {
      const auto saved_r3 = ctx.r3;
      const auto saved_r4 = ctx.r4;
      const auto saved_f1 = ctx.f1;
      const auto saved_lr = ctx.lr;
      ctx.r3.u32 = receiver;
      __imp__sub_82837750(ctx, base);
      drained = ctx.r3.u32 & 0xFF;
      ctx.r3 = saved_r3;
      ctx.r4 = saved_r4;
      ctx.f1 = saved_f1;
      ctx.lr = saved_lr;
    }
    const bool constructed = guest_u32(ncaa14::kGameIdMgrPtr) != 0;
    if (drained != 0 && constructed) {
      const uint32_t deferred = ncaa14::g_transition_deferrals.exchange(0);
      ncaa14::g_ingame_services_requested.store(false, std::memory_order_release);
      if (deferred != 0) {
        REXLOG_INFO("[pregame] in-game services ready; transition proceeds after {} deferred frame(s)",
                    deferred);
      }
    } else {
      const uint32_t deferred = ncaa14::g_transition_deferrals.fetch_add(1) + 1;
      if (deferred == 1) {
        REXLOG_INFO("[pregame] holding loading->pregame transition until in-game services are up "
                    "(drained={} GameIDMgr constructed={})",
                    drained, constructed ? 1 : 0);
      }
      if (deferred <= ncaa14::kMaxTransitionDeferrals) {
        ctx.r3.u32 = 0;
        return;
      }
      REXLOG_ERROR("[pregame] in-game services still absent after {} deferred frames; proceeding",
                   deferred - 1);
      ncaa14::g_transition_deferrals.store(0);
      ncaa14::g_ingame_services_requested.store(false, std::memory_order_release);
    }
  }
  __imp__sub_824F9EA8(ctx, base);
}

class Ncaafootball14App : public rex::ReXApp {
 public:
  using rex::ReXApp::ReXApp;

  static std::unique_ptr<rex::ui::WindowedApp> Create(
      rex::ui::WindowedAppContext& ctx) {
    return std::unique_ptr<Ncaafootball14App>(new Ncaafootball14App(ctx, "ncaafootball14",
        PPCImageConfig));
  }

  // The launcher runs before the runtime exists and resumes initialisation
  // with the chosen paths. A run that passes --game_data_root skips it.
  std::optional<rex::PathConfig> OnFinalizePaths(
      const rex::PathConfig& defaults, std::function<void(rex::PathConfig)> resume) override {
    if (!ncaa14::launcher::ShouldShow() || !imgui_drawer()) {
      return defaults;
    }
    REXLOG_INFO("[launcher] shown (game directory {})",
                defaults.game_data_root.empty() ? "not set" : "from config");
    new ncaa14::launcher::LauncherDialog(imgui_drawer(), immediate_drawer(), app_context(),
                                         window(), defaults, std::move(resume));
    return std::nullopt;
  }

  void OnConfigureFonts(ImFontAtlas* atlas) override {
    if (!ncaa14::launcher::ShouldShow()) return;
    const float dpi_scale =
        window() ? float(window()->GetDpi()) / float(window()->GetMediumDpi()) : 1.0f;
    ncaa14::launcher::ConfigureFonts(atlas, dpi_scale);
  }

  void OnPostSetup() override {
    if (!ncaa14::trace::Install(runtime()->function_dispatcher())) {
      REXLOG_ERROR("service trace requested but incomplete; its ordering cannot be trusted");
    }
    if (!ncaa14::cluster::Install(runtime()->function_dispatcher(), runtime()->memory())) {
      REXLOG_ERROR("sideline texture build trace requested but incomplete");
    }
    if (!ncaa14::highlight::Install(runtime()->function_dispatcher())) {
      REXLOG_ERROR("highlight export trace requested but incomplete");
    }
    if (!ncaa14::resload::Install(runtime()->function_dispatcher())) {
      REXLOG_ERROR("resource load trace requested but incomplete");
    }
    if (!ncaa14::shadow::Install(runtime()->function_dispatcher())) {
      REXLOG_ERROR("shadow renderer trace requested but incomplete");
    }

    // Install the in-game service ordering. REX_NCAA_PREGAME_CONTROL is a
    // diagnostic that restores the unordered behaviour.
    if (std::getenv("REX_NCAA_PREGAME_CONTROL") != nullptr) {
      REXLOG_WARN("REX_NCAA_PREGAME_CONTROL set; in-game service startup ordering NOT installed");
    } else if (!runtime()->function_dispatcher()->SetFunction(ncaa14::kStartInGameServicesStep,
                                                              &ncaa14_fix_start_ingame_services) ||
               !runtime()->function_dispatcher()->SetFunction(ncaa14::kLoadingTransition,
                                                              &ncaa14_fix_loading_transition)) {
      REXLOG_ERROR("could not order in-game service startup; mascot pregame may crash");
    }

    // The SDK's asynchronous mode skips any draw whose shader is still
    // compiling. The title paints the daylight field once per game, so a
    // skipped draw there leaves the field black for the whole game.
    if (rex::cvar::GetFlagSource("async_shader_compilation") == rex::cvar::Source::kDefault &&
        !rex::cvar::SetFlagByName("async_shader_compilation", "false")) {
      REXLOG_ERROR("could not disable asynchronous shaders; the field may render black");
    }

    if (std::getenv("REX_NCAA_NO_READBACK") != nullptr) {
      REXLOG_WARN("REX_NCAA_NO_READBACK set; the field will render black in daylight");
      return;
    }
    // In daylight the title relights the field on the GPU and reads the result
    // back with the CPU; without readback that read returns zeros.
    if (rex::cvar::HasNonDefaultValue("readback_resolve")) {
      return;
    }
    if (rex::cvar::SetFlagByName("readback_resolve", "fast")) {
      REXLOG_INFO("resolve readback enabled: fast");
    } else {
      REXLOG_ERROR("could not enable resolve readback; the field will render black");
    }
  }

  // The title renders through the Xenos plugin. A double-click passes no
  // flags, so it is the default unless another plugin is named.
  void OnPreSetup(rex::RuntimeConfig& config) override {
    if (config.gpu_plugin.empty()) config.gpu_plugin = "xenos";
    // Default to keyboard and mouse; the SDK's default is a controller only.
    // A config file or a command line option still wins.
    if (rex::cvar::GetFlagSource("mnk_mode") == rex::cvar::Source::kDefault) {
      rex::cvar::SetFlagByName("mnk_mode", "true");
    }
    if (ncaa14::launcher::ShouldShow()) ncaa14::launcher::PrepareWindow();
  }
};
