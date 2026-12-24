#include <unordered_map>
#include "kmachine.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <random>

#include "common/global_profiler/GlobalProfiler.h"
#include "common/log/log.h"
#include "common/symbols.h"
#include "common/util/FileUtil.h"
#include "common/util/enhanced_light.h"
#include "common/util/Timer.h"
#include "common/util/font/font_utils.h"
#include "common/util/string_util.h"

#include "game/external/discord.h"
#include "game/graphics/display.h"
#include "game/graphics/gfx.h"
#include "game/graphics/enhanced_state.h"
#include "game/graphics/opengl_renderer/EnhancedTune.h"
#include "game/graphics/screenshot.h"
#include "game/kernel/common/Ptr.h"
#include "game/kernel/common/kboot.h"
#include "game/kernel/common/kernel_types.h"
#include "game/kernel/common/kprint.h"
#include "game/kernel/common/kscheme.h"
#include "game/mips2c/mips2c_table.h"
#include "game/runtime.h"
#include "game/sce/libcdvd_ee.h"
#include "game/sce/libpad.h"
#include "game/sce/libscf.h"
#include "game/sce/sif_ee.h"

/*!
 * Where does OVERLORD load its data from?
 */
OverlordDataSource isodrv;

// Get IOP modules from DVD or from dsefilesv
u32 modsrc;

// Reboot IOP with IOP kernel from DVD/CD on boot
u32 reboot_iop;

const char* init_types[] = {"fakeiso", "deviso", "iso_cd"};
u8 pad_dma_buf[2 * SCE_PAD_DMA_BUFFER_SIZE];

// added
u32 vif1_interrupt_handler = 0;
u32 vblank_interrupt_handler = 0;

Timer ee_clock_timer;

void kmachine_init_globals_common() {
  memset(pad_dma_buf, 0, sizeof(pad_dma_buf));
  isodrv = fakeiso;  // changed. fakeiso is the only one that works in opengoal.
  modsrc = 1;
  reboot_iop = 1;
  vif1_interrupt_handler = 0;
  vblank_interrupt_handler = 0;
  ee_clock_timer = Timer();
}

/*!
 * Initialize the CD Drive
 * DONE, EXACT
 */
void InitCD() {
  lg::info("Initializing CD drive. This may take a while...");
  ee::sceCdInit(SCECdINIT);
  ee::sceCdMmode(SCECdDVD);
  while (ee::sceCdDiskReady(0) == SCECdNotReady) {
    lg::debug("Drive not ready... insert a disk!");
  }
  lg::debug("Disk type {}\n", ee::sceCdGetDiskType());
}

/*!
 * Initialize the GS and display the splash screen.
 */
void InitVideo() {
  if (!SplashScreen) {
    lg::info("InitVideo: skipping splash!\n");
    return;
  }
  std::map<int, std::string> lang_to_splash_map{
      {SCE_JAPANESE_LANGUAGE, "JAP"},   {SCE_ENGLISH_LANGUAGE, "USA"},
      {SCE_FRENCH_LANGUAGE, "FRE"},     {SCE_SPANISH_LANGUAGE, "SPA"},
      {SCE_GERMAN_LANGUAGE, "GER"},     {SCE_ITALIAN_LANGUAGE, "ITA"},
      {SCE_PORTUGUESE_LANGUAGE, "POR"}, {SCE_KOREAN_LANGUAGE, "KOR"},
  };
  auto lang = ee::sceScfGetLanguage();
  if (!lang_to_splash_map.contains(lang)) {
    lg::warn("InitVideo: no splash for lang {}, falling back to english...\n", lang);
    lang = SCE_ENGLISH_LANGUAGE;
  }
  auto filename = "SCREEN1." + lang_to_splash_map.at(lang);
  auto path = file_util::get_jak_project_dir() / "out" / game_version_names[g_game_version] /
              "iso" / filename;
  if (lang != SCE_ENGLISH_LANGUAGE && !fs::exists(path)) {
    lg::warn("InitVideo: file {} not found, falling back to english...\n", filename);
    path = file_util::get_jak_project_dir() / "out" / game_version_names[g_game_version] / "iso" /
           "SCREEN1.USA";
  }
  if (!fs::exists(path)) {
    lg::warn("InitVideo: splash screen not found!\n");
    return;
  }
  auto data = file_util::read_binary_file(path);
  // width is always 512, height is sometimes different (e.g. demo screens), so we infer from file
  // size
  constexpr int kWidth = 512;
  if (data.size() % (kWidth * 4) != 0) {
    lg::error("InitVideo: splash size {} not divisible by stride {}", data.size(), kWidth * 4);
    return;
  }
  int kHeight = data.size() / (kWidth * 4);
  if ((int)data.size() != kWidth * kHeight * 4) {
    lg::error("InitVideo: unexpected size {}, expected {} for splash screen", data.size(),
              kWidth * kHeight * 4);
    return;
  }
  Gfx::g_splash.data = std::move(data);
  Gfx::g_splash.width = kWidth;
  Gfx::g_splash.height = kHeight;
  Gfx::g_splash.ready.store(true);
  SplashTimer.start();
  while (SplashTimer.getSeconds() < SPLASH_SCREEN_TIME) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
}

/*!
 * Flush caches.  Does all the memory, regardless of what you specify
 */
void CacheFlush(void* mem, int size) {
  (void)mem;
  (void)size;
  // FlushCache(0);
  // FlushCache(2);
}

/*!
 * Open a new controller pad.
 * Set the new_pad flag to 1 and state to 0.
 * Prints an error if it fails to open.
 */
u64 CPadOpen(u64 cpad_info, s32 pad_number) {
  auto cpad = Ptr<CPadInfo>(cpad_info).c();
  if (cpad->cpad_file == 0) {
    // not open, so we will open it
    cpad->cpad_file =
        ee::scePadPortOpen(pad_number, 0, pad_dma_buf + pad_number * SCE_PAD_DMA_BUFFER_SIZE);
    if (cpad->cpad_file < 1) {
      MsgErr("dkernel: !open cpad #%d (%d)\n", pad_number, cpad->cpad_file);
    }
    cpad->new_pad = 1;
    cpad->state = 0;
  }
  return cpad_info;
}

/*!
 * Not checked super carefully for jak 2, but looks the same
 */
u64 CPadGetData(u64 cpad_info) {
  using namespace ee;
  auto cpad = Ptr<CPadInfo>(cpad_info).c();
  auto pad_state = scePadGetState(cpad->number, 0);
  if (pad_state == scePadStateDiscon) {
    cpad->state = 0;
  }
  cpad->valid = pad_state | 0x80;
  switch (cpad->state) {
    // case 99: // functional
    default:  // controller is functioning as normal
      if (pad_state == scePadStateStable || pad_state == scePadStateFindCTP1) {
        scePadRead(cpad->number, 0, (u8*)cpad);
        // ps2 controllers would send an enabled bit if the button was NOT pressed, but we don't do
        // that here. removed code that flipped the bits.

        if (cpad->change_time) {
          scePadSetActDirect(cpad->number, 0, cpad->direct);
        }
        cpad->valid = pad_state;
      }
      break;
    case 0:  // unavailable
      if (pad_state == scePadStateStable || pad_state == scePadStateFindCTP1) {
        auto pad_mode = scePadInfoMode(cpad->number, 0, InfoModeCurID, 0);
        if (pad_mode != 0) {
          auto vibration_mode = scePadInfoMode(cpad->number, 0, InfoModeCurExID, 0);
          if (vibration_mode > 0) {
            // vibration supported
            pad_mode = vibration_mode;
          }
          if (pad_mode == 4) {
            // controller mode
            cpad->state = 40;
          } else if (pad_mode == 7) {
            // dualshock mode
            cpad->state = 70;
          } else {
            // who knows mode
            cpad->state = 90;
          }
        }
      }
      break;
    case 40:  // controller mode - check for extra modes
      // cpad->change_time = 0;
      cpad->change_time = 0;
      if (scePadInfoMode(cpad->number, 0, InfoModeIdTable, -1) == 0) {
        // no controller modes
        cpad->state = 90;
        return cpad_info;
      }
      cpad->state = 41;
    case 41:  // controller mode - change to dualshock mode!
      // try to enter the 2nd controller mode (dualshock for ds2's)
      if (scePadSetMainMode(cpad->number, 0, 1, 3) == 1) {
        cpad->state = 42;
      }
      break;
    case 42:  // controller mode change check
      if (scePadGetReqState(cpad->number, 0) == scePadReqStateFailed) {
        // failed to change to DS2
        cpad->state = 41;
      }
      if (scePadGetReqState(cpad->number, 0) == scePadReqStateComplete) {
        // change successful. go back to the beginning.
        cpad->state = 0;
      }
      break;
    case 70:  // dualshock mode - check vibration
      // get number of actuators (2 for DS2)
      if (scePadInfoAct(cpad->number, 0, -1, 0) < 1) {
        // no actuators means no vibration. skip to end!
        // cpad->change_time = 0;
        cpad->change_time = 0;
        cpad->state = 99;
      } else {
        // we have actuators to use.
        // cpad->change_time = 1;  // remember to update pad times.
        cpad->change_time = 1;
        cpad->state = 75;
      }
      break;
    case 75:  // set actuator vib param info
      if (scePadSetActAlign(cpad->number, 0, cpad->align) != 0) {
        if (scePadInfoPressMode(cpad->number, 0) == 1) {
          // pressure buttons supported
          cpad->state = 76;
        } else {
          // no pressure buttons, done with controller setup
          cpad->state = 99;
        }
      }
      break;
    case 76:  // enter pressure mode
      if (scePadEnterPressMode(cpad->number, 0) == 1) {
        cpad->state = 78;
      }
      break;
    case 78:  // pressure mode request check
      if (scePadGetReqState(cpad->number, 0) == scePadReqStateFailed) {
        cpad->state = 76;
      }
      if (scePadGetReqState(cpad->number, 0) == scePadReqStateComplete) {
        cpad->state = 99;
      }
      break;
    case 90:
      break;  // unsupported controller. too bad!
  }
  return cpad_info;
}

// should make sure this works the same way in jak 2
void InstallHandler(u32 handler_idx, u32 handler_func) {
  switch (handler_idx) {
    case 3:
      vblank_interrupt_handler = handler_func;
      break;
    case 5:
      vif1_interrupt_handler = handler_func;
      break;
    default:
      lg::error("unknown handler: {}\n", handler_idx);
      ASSERT(false);
  }
}

// nothing used this in jak1, hopefully same for 2
void InstallDebugHandler() {
  ASSERT(false);
}

/*!
 * Get length of a file.
 */
s32 klength(u64 fs) {
  auto file_stream = Ptr<FileStream>(fs).c();
  if ((file_stream->flags ^ 1) & 1) {
    // first flag bit not set. This means no errors
    auto end_seek = ee::sceLseek(file_stream->file, 0, SCE_SEEK_END);
    auto reset_seek = ee::sceLseek(file_stream->file, 0, SCE_SEEK_SET);
    if (reset_seek < 0 || end_seek < 0) {
      // seeking failed, flag it
      file_stream->flags |= 1;
    }
    return end_seek;
  } else {
    return 0;
  }
}

/*!
 * Seek a file stream.
 */
s32 kseek(u64 fs, s32 offset, s32 where) {
  s32 result = -1;
  auto file_stream = Ptr<FileStream>(fs).c();
  if ((file_stream->flags ^ 1) & 1) {
    result = ee::sceLseek(file_stream->file, offset, where);
    if (result < 0) {
      file_stream->flags |= 1;
    }
  }
  return result;
}

/*!
 * Read from a file stream.
 */
s32 kread(u64 fs, u64 buffer, s32 size) {
  s32 result = -1;
  auto file_stream = Ptr<FileStream>(fs).c();
  if ((file_stream->flags ^ 1) & 1) {
    result = ee::sceRead(file_stream->file, Ptr<u8>(buffer).c(), size);
    if (result < 0) {
      file_stream->flags |= 1;
    }
  }
  return result;
}

/*!
 * Write to a file stream.
 */
s32 kwrite(u64 fs, u64 buffer, s32 size) {
  s32 result = -1;
  auto file_stream = Ptr<FileStream>(fs).c();
  if ((file_stream->flags ^ 1) & 1) {
    result = ee::sceWrite(file_stream->file, Ptr<u8>(buffer).c(), size);
    if (result < 0) {
      file_stream->flags |= 1;
    }
  }
  return result;
}

s32 kmkdir(u64 name) {
  char acStack_90[128];
  if (Ptr<String>(name)->data()[4] == '/') {  // start from the fourth character?
    sprintf(acStack_90, "%s", Ptr<String>(name)->data() + 5);
  } else {
    sprintf(acStack_90, "host:%s", Ptr<String>(name)->data() + 4);
  }
  return ee::sceMkDir(acStack_90, 0x1fd);
}

/*!
 * Close a file stream.
 */
u64 kclose(u64 fs) {
  auto file_stream = Ptr<FileStream>(fs).c();
  if ((file_stream->flags ^ 1) & 1) {
    ee::sceClose(file_stream->file);
    file_stream->file = -1;
  }
  file_stream->flags = 0;
  return fs;
}

// TODO dma_to_iop
void dma_to_iop() {
  ASSERT(false);
}

u64 DecodeLanguage() {
  return masterConfig.language;
}

u64 DecodeAspect() {
  return masterConfig.aspect;
}

u64 DecodeVolume() {
  return masterConfig.volume;
}

// NOTE: this is originally hardcoded, and returns different values depending on the disc region.
// it returns 0 for NTSC-U, 1 for PAL and 2 for NTSC-J
u64 DecodeTerritory() {
  return GAME_TERRITORY_SCEA;
}

u64 DecodeTimeout() {
  return masterConfig.timeout;
}

u64 DecodeInactiveTimeout() {
  return masterConfig.inactive_timeout;
}

void DecodeTime(u32 ptr) {
  Ptr<ee::sceCdCLOCK> clock(ptr);
  // in jak2, if this fails, they do a sceScfGetLocalTimefromRTC
  sceCdReadClock(clock.c());
}

void vif_interrupt_callback(int bucket_id) {
  // added for the PC port for faking VIF interrupts from the graphics system.
  if (vif1_interrupt_handler && MasterExit == RuntimeExitStatus::RUNNING) {
    call_goal(Ptr<Function>(vif1_interrupt_handler), bucket_id, 0, 0, s7.offset, g_ee_main_mem);
  }
}

/// PC PORT FUNCTIONS BEGIN

u32 offset_of_s7() {
  return s7.offset;
}

inline bool symbol_to_bool(const u32 symptr) {
  return symptr != s7.offset;
}

inline u64 bool_to_symbol(const bool val) {
  return val ? static_cast<u64>(s7.offset) + true_symbol_offset(g_game_version) : s7.offset;
}

u64 pc_filter_debug_string(u32 str_ptr, u32 dist_ptr) {
  auto str = std::string(Ptr<String>(str_ptr).c()->data());
  float dist;
  memcpy(&dist, &dist_ptr, 4);

  // Check distance first
  if (Gfx::g_debug_settings.text_check_range) {
    if (dist / 4096.F > Gfx::g_debug_settings.text_max_range) {
      return bool_to_symbol(true);
    }
  }

  // Get the current filters
  const auto& filters = Gfx::g_debug_settings.text_filters;
  if (filters.empty()) {
    // there are no filters, exit early
    return bool_to_symbol(false);
  }

  // Currently very dumb contains check
  for (const auto& filter : filters) {
    if (filter.type == DebugTextFilter::Type::CONTAINS) {
      if (!str.empty() && !filter.content.empty() && !str_util::contains(str, filter.content)) {
        return bool_to_symbol(true);
      }
    } else if (filter.type == DebugTextFilter::Type::NOT_CONTAINS) {
      if (!str.empty() && !filter.content.empty() && str_util::contains(str, filter.content)) {
        return bool_to_symbol(true);
      }
    } else if (filter.type == DebugTextFilter::Type::REGEX) {
      if (str_util::valid_regex(filter.content) &&
          std::regex_match(str, std::regex(filter.content))) {
        return bool_to_symbol(true);
      }
    }
  }
  return bool_to_symbol(false);
}

CommonPCPortFunctionWrappers g_pc_port_funcs;

u64 read_ee_timer() {
  u64 ns = ee_clock_timer.getNs();
  return (ns * 3) / 10;
}

void pc_memmove(u32 dst, u32 src, u32 size) {
  memmove(Ptr<u8>(dst).c(), Ptr<u8>(src).c(), size);
}

void send_gfx_dma_chain(u32 /*bank*/, u32 chain) {
  if (Gfx::GetCurrentRenderer()) {
    Gfx::GetCurrentRenderer()->send_chain(g_ee_main_mem, chain);
  }
}

void pc_texture_upload_now(u32 page, u32 mode) {
  if (Gfx::GetCurrentRenderer()) {
    Gfx::GetCurrentRenderer()->texture_upload_now(Ptr<u8>(page).c(), mode, s7.offset);
  }
}

void pc_force_reload_all() {
  if (Gfx::GetCurrentRenderer()) {
    Gfx::GetCurrentRenderer()->force_reload_all();
  }
}

void pc_force_reload_level(u32 name) {
  if (Gfx::GetCurrentRenderer()) {
    Gfx::GetCurrentRenderer()->force_reload_level(std::string(Ptr<String>(name).c()->data()));
  }
}

void pc_force_reload_common() {
  if (Gfx::GetCurrentRenderer()) {
    Gfx::GetCurrentRenderer()->force_reload_common();
  }
}

void pc_texture_relocate(u32 dst, u32 src, u32 format) {
  if (Gfx::GetCurrentRenderer()) {
    Gfx::GetCurrentRenderer()->texture_relocate(dst, src, format);
  }
}

u64 pc_get_mips2c(u32 name) {
  const char* n = Ptr<String>(name).c()->data();
  return Mips2C::gLinkedFunctionTable.get(n);
}

u64 pc_get_display_id() {
  if (Display::GetMainDisplay()) {
    return Display::GetMainDisplay()->get_display_manager()->get_active_display_index();
  }
  return 0;
}

void pc_set_display_id(u64 display_id) {
  if (Display::GetMainDisplay()) {
    Display::GetMainDisplay()->get_display_manager()->enqueue_set_display_id(display_id);
  }
}

u64 pc_get_display_name(u32 id, u32 str_dest_ptr) {
  std::string name = "";
  if (Display::GetMainDisplay()) {
    name = Display::GetMainDisplay()->get_display_manager()->get_connected_display_name(id);
  }
  if (name.empty()) {
    return bool_to_symbol(false);
  }
  if (g_game_version == GameVersion::Jak1) {
    // The Jak 1 font has only caps
    name = str_util::to_upper(name).c_str();
  }
  // Encode the string to the game font
  const auto encoded_name = get_font_bank_from_game_version(g_game_version)
                                ->convert_utf8_to_game(str_util::titlize(name).c_str());
  strcpy(Ptr<String>(str_dest_ptr).c()->data(), encoded_name.c_str());
  strcpy(Ptr<String>(str_dest_ptr).c()->data(), str_util::titlize(encoded_name).c_str());
  return bool_to_symbol(true);
}

u32 pc_get_display_mode() {
  auto display_mode = game_settings::DisplaySettings::DisplayMode::Windowed;
  if (Display::GetMainDisplay()) {
    display_mode = Display::GetMainDisplay()->get_display_manager()->get_display_mode();
  }
  switch (display_mode) {
    case game_settings::DisplaySettings::DisplayMode::Borderless:
      return g_pc_port_funcs.intern_from_c("borderless").offset;
    case game_settings::DisplaySettings::DisplayMode::Fullscreen:
      return g_pc_port_funcs.intern_from_c("fullscreen").offset;
    default:
      return g_pc_port_funcs.intern_from_c("windowed").offset;
  }
}

void pc_set_display_mode(u32 symptr, u64 window_width, u64 window_height) {
  if (!Display::GetMainDisplay()) {
    return;
  }
  if (symptr == g_pc_port_funcs.intern_from_c("windowed").offset || symptr == s7.offset) {
    Display::GetMainDisplay()->get_display_manager()->enqueue_set_window_display_mode(
        game_settings::DisplaySettings::DisplayMode::Windowed, window_width, window_height);
  } else if (symptr == g_pc_port_funcs.intern_from_c("borderless").offset) {
    Display::GetMainDisplay()->get_display_manager()->enqueue_set_window_display_mode(
        game_settings::DisplaySettings::DisplayMode::Borderless, window_width, window_height);
  } else if (symptr == g_pc_port_funcs.intern_from_c("fullscreen").offset) {
    Display::GetMainDisplay()->get_display_manager()->enqueue_set_window_display_mode(
        game_settings::DisplaySettings::DisplayMode::Fullscreen, window_width, window_height);
  }
}

u64 pc_get_display_count() {
  if (Display::GetMainDisplay()) {
    return Display::GetMainDisplay()->get_display_manager()->num_connected_displays();
  }
  return 0;
}

void pc_get_active_display_size(u32 w_ptr, u32 h_ptr) {
  if (!Display::GetMainDisplay()) {
    return;
  }
  if (w_ptr) {
    auto w_out = Ptr<s64>(w_ptr).c();
    if (w_out) {
      *w_out = Display::GetMainDisplay()->get_display_manager()->get_screen_width();
    }
  }
  if (h_ptr) {
    auto h_out = Ptr<s64>(h_ptr).c();
    if (h_out) {
      *h_out = Display::GetMainDisplay()->get_display_manager()->get_screen_height();
    }
  }
}

s64 pc_get_active_display_refresh_rate() {
  if (Display::GetMainDisplay()) {
    return Display::GetMainDisplay()->get_display_manager()->get_active_display_refresh_rate();
  }
  return 0;
}

void pc_get_window_size(u32 w_ptr, u32 h_ptr) {
  if (!Display::GetMainDisplay()) {
    return;
  }
  if (w_ptr) {
    auto w = Ptr<s64>(w_ptr).c();
    if (w) {
      *w = Display::GetMainDisplay()->get_display_manager()->get_window_width();
    }
  }
  if (h_ptr) {
    auto h = Ptr<s64>(h_ptr).c();
    if (h) {
      *h = Display::GetMainDisplay()->get_display_manager()->get_window_height();
    }
  }
}

void pc_get_window_scale(u32 x_ptr, u32 y_ptr) {
  if (!Display::GetMainDisplay()) {
    return;
  }
  if (x_ptr) {
    auto x = Ptr<float>(x_ptr).c();
    if (x) {
      *x = Display::GetMainDisplay()->get_display_manager()->get_window_scale_x();
    }
  }
  if (y_ptr) {
    auto y = Ptr<float>(y_ptr).c();
    if (y) {
      *y = Display::GetMainDisplay()->get_display_manager()->get_window_scale_y();
    }
  }
}

void pc_set_window_size(u64 width, u64 height) {
  if (Display::GetMainDisplay()) {
    Display::GetMainDisplay()->get_display_manager()->enqueue_set_window_size(width, height);
  }
}

s64 pc_get_num_resolutions(u32 for_windowed) {
  if (Display::GetMainDisplay()) {
    return Display::GetMainDisplay()->get_display_manager()->get_num_resolutions(
        symbol_to_bool(for_windowed));
  }
  return 0;
}

void pc_get_resolution(u32 id, u32 for_windowed, u32 w_ptr, u32 h_ptr) {
  if (Display::GetMainDisplay()) {
    auto res = Display::GetMainDisplay()->get_display_manager()->get_resolution(
        id, symbol_to_bool(for_windowed));
    auto w = Ptr<s64>(w_ptr).c();
    if (w) {
      *w = res.width;
    }
    auto h = Ptr<s64>(h_ptr).c();
    if (h) {
      *h = res.height;
    }
  }
}

u64 pc_is_supported_resolution(u64 width, u64 height) {
  if (Display::GetMainDisplay()) {
    return bool_to_symbol(
        Display::GetMainDisplay()->get_display_manager()->is_supported_resolution(width, height));
  }
  return bool_to_symbol(false);
}

u64 pc_get_controller_name(u32 id, u32 str_dest_ptr) {
  std::string name = "";
  if (Display::GetMainDisplay()) {
    name = Display::GetMainDisplay()->get_input_manager()->get_controller_name(id);
  }
  if (name.empty()) {
    return bool_to_symbol(false);
  }

  if (g_game_version == GameVersion::Jak1) {
    // The Jak 1 font has only caps
    name = str_util::to_upper(name).c_str();
  }
  // Encode the string to the game font
  const auto encoded_name = get_font_bank_from_game_version(g_game_version)
                                ->convert_utf8_to_game(str_util::titlize(name).c_str());
  strcpy(Ptr<String>(str_dest_ptr).c()->data(), encoded_name.c_str());
  strcpy(Ptr<String>(str_dest_ptr).c()->data(), str_util::titlize(encoded_name).c_str());
  return bool_to_symbol(true);
}

u64 pc_get_current_bind(s32 bind_assignment_info, u32 str_dest_ptr) {
  if (!Display::GetMainDisplay()) {
    // TODO - return something that lets the runtime use a translatable string if unknown
    strcpy(Ptr<String>(str_dest_ptr).c()->data(), str_util::to_upper("unknown").c_str());
    return bool_to_symbol(true);
  }

  auto info = bind_assignment_info ? Ptr<BindAssignmentInfo>(bind_assignment_info).c() : NULL;
  auto port = (int)info->port;
  auto device_type = (int)info->device_type;
  auto for_button = info->buttons != s7.offset;
  auto input_idx = (int)info->input_idx;
  auto analog_min_range = info->analog_min_range != s7.offset;

  if (Display::GetMainDisplay()) {
    auto name = Display::GetMainDisplay()->get_input_manager()->get_current_bind(
        port, (InputDeviceType)device_type, for_button, input_idx, analog_min_range);
    if (name.empty()) {
      return bool_to_symbol(false);
    }
    if (g_game_version == GameVersion::Jak1) {
      // The Jak 1 font has only caps
      name = str_util::to_upper(name).c_str();
    }
    // Encode the string to the game font
    const auto encoded_name = get_font_bank_from_game_version(g_game_version)
                                  ->convert_utf8_to_game(str_util::titlize(name).c_str());
    strcpy(Ptr<String>(str_dest_ptr).c()->data(), encoded_name.c_str());
    return bool_to_symbol(true);
  }
  // TODO - return something that lets the runtime use a translatable string if unknown
  strcpy(Ptr<String>(str_dest_ptr).c()->data(), str_util::to_upper("unknown").c_str());
  return bool_to_symbol(true);
}

u64 pc_get_controller_count() {
  if (Display::GetMainDisplay()) {
    return Display::GetMainDisplay()->get_input_manager()->get_num_controllers();
  }
  return 0;
}

u64 pc_get_controller_index(u32 port) {
  if (Display::GetMainDisplay()) {
    return Display::GetMainDisplay()->get_input_manager()->get_controller_index(port);
  }
  return 0;
}

void pc_set_controller(u32 controller_id, u32 port) {
  if (Display::GetMainDisplay()) {
    Display::GetMainDisplay()->get_input_manager()->set_controller_for_port(controller_id, port);
  }
}

u32 pc_get_keyboard_enabled() {
  if (Display::GetMainDisplay()) {
    return bool_to_symbol(Display::GetMainDisplay()->get_input_manager()->is_keyboard_enabled());
  }
  return bool_to_symbol(false);
}

void pc_set_keyboard_enabled(u32 sym_val) {
  if (Display::GetMainDisplay()) {
    Display::GetMainDisplay()->get_input_manager()->enable_keyboard(symbol_to_bool(sym_val));
  }
}

void pc_set_mouse_options(u32 enabled, u32 control_camera, u32 control_movement) {
  if (Display::GetMainDisplay()) {
    Display::GetMainDisplay()->get_input_manager()->enqueue_update_mouse_options(
        symbol_to_bool(enabled), symbol_to_bool(control_camera), symbol_to_bool(control_movement));
  }
}

void pc_set_mouse_camera_sens(u32 xsens, u32 ysens) {
  float xsens_val;
  memcpy(&xsens_val, &xsens, 4);
  float ysens_val;
  memcpy(&ysens_val, &ysens, 4);
  if (Display::GetMainDisplay()) {
    Display::GetMainDisplay()->get_input_manager()->set_camera_sens(xsens_val, ysens_val);
  }
}

void pc_ignore_background_controller_events(u32 sym_val) {
  if (Display::GetMainDisplay()) {
    Display::GetMainDisplay()->get_input_manager()->enqueue_ignore_background_controller_events(
        symbol_to_bool(sym_val));
  }
}

u64 pc_current_controller_has_led() {
  if (Display::GetMainDisplay()) {
    return bool_to_symbol(Display::GetMainDisplay()->get_input_manager()->controller_has_led(0));
  }
  return bool_to_symbol(false);
}

u64 pc_current_controller_has_rumble() {
  if (Display::GetMainDisplay()) {
    return bool_to_symbol(Display::GetMainDisplay()->get_input_manager()->controller_has_rumble(0));
  }
  return bool_to_symbol(false);
}

void pc_set_controller_led(const int port, const u8 red, const u8 green, const u8 blue) {
  if (Display::GetMainDisplay()) {
    Display::GetMainDisplay()->get_input_manager()->enqueue_set_controller_led(port, red, green,
                                                                               blue);
  }
}

u64 pc_waiting_for_bind() {
  if (Display::GetMainDisplay()) {
    return bool_to_symbol(Display::GetMainDisplay()->get_input_manager()->get_waiting_for_bind());
  }
  return bool_to_symbol(false);
}

void pc_set_waiting_for_bind(InputDeviceType device_type,
                             u32 for_analog,
                             u32 for_minimum_analog,
                             s32 input_idx) {
  if (Display::GetMainDisplay()) {
    Display::GetMainDisplay()->get_input_manager()->set_wait_for_bind(
        device_type, symbol_to_bool(for_analog), symbol_to_bool(for_minimum_analog), input_idx);
  }
}

void pc_stop_waiting_for_bind() {
  if (Display::GetMainDisplay()) {
    return Display::GetMainDisplay()->get_input_manager()->stop_waiting_for_bind();
  }
}

void pc_reset_bindings_to_defaults(const int port, const InputDeviceType device_type) {
  if (Display::GetMainDisplay()) {
    Display::GetMainDisplay()->get_input_manager()->reset_input_bindings_to_defaults(port,
                                                                                     device_type);
  }
}

void pc_set_auto_hide_cursor(u32 val) {
  if (Display::GetMainDisplay()) {
    Display::GetMainDisplay()->get_input_manager()->enqueue_set_auto_hide_mouse(
        symbol_to_bool(val));
  }
}

u64 pc_get_pressure_sensitivity_enabled() {
  if (Display::GetMainDisplay()) {
    return bool_to_symbol(
        Display::GetMainDisplay()->get_input_manager()->is_pressure_sensitivity_enabled());
  }
  return bool_to_symbol(false);
}

void pc_set_pressure_sensitivity_enabled(u32 val) {
  if (Display::GetMainDisplay()) {
    Display::GetMainDisplay()->get_input_manager()->set_pressure_sensitivity_enabled(
        symbol_to_bool(val));
  }
}

void pc_set_axis_scale(u32 val) {
  if (Display::GetMainDisplay()) {
    // wow dangerous i guess
    Display::GetMainDisplay()->get_input_manager()->set_axis_scale(*((float*)&val));
  }
}

u32 pc_get_axis_scale() {
  float out = 1.33f;
  if (Display::GetMainDisplay()) {
    out = Display::GetMainDisplay()->get_input_manager()->axis_scale();
  }
  // wow dangerous i guess
  return *((u32*)&out);
}

u64 pc_current_controller_has_pressure_sensitivity() {
  if (Display::GetMainDisplay()) {
    return bool_to_symbol(
        Display::GetMainDisplay()->get_input_manager()->controller_has_pressure_sensitivity_support(
            0));
  }
  return bool_to_symbol(false);
}

u64 pc_current_controller_has_trigger_effect_support() {
  if (Display::GetMainDisplay()) {
    return bool_to_symbol(
        Display::GetMainDisplay()->get_input_manager()->controller_has_trigger_effect_support(0));
  }
  return bool_to_symbol(false);
}

u64 pc_get_trigger_effects_enabled() {
  if (Display::GetMainDisplay()) {
    return bool_to_symbol(
        Display::GetMainDisplay()->get_input_manager()->are_trigger_effects_enabled());
  }
  return bool_to_symbol(false);
}

void pc_set_trigger_effects_enabled(u32 val) {
  if (Display::GetMainDisplay()) {
    Display::GetMainDisplay()->get_input_manager()->enqueue_set_trigger_effects_enabled(
        symbol_to_bool(val));
  }
}

void pc_clear_trigger_effect(dualsense_effects::TriggerEffectOption option) {
  if (Display::GetMainDisplay()) {
    Display::GetMainDisplay()->get_input_manager()->enqueue_controller_clear_trigger_effect(0,
                                                                                            option);
  }
}

void pc_send_trigger_effect_feedback(dualsense_effects::TriggerEffectOption option,
                                     u8 position,
                                     u8 strength) {
  if (Display::GetMainDisplay()) {
    Display::GetMainDisplay()->get_input_manager()->enqueue_controller_send_trigger_effect_feedback(
        0, option, position, strength);
  }
}

void pc_send_trigger_effect_vibrate(dualsense_effects::TriggerEffectOption option,
                                    u8 position,
                                    u8 amplitude,
                                    u8 frequency) {
  if (Display::GetMainDisplay()) {
    Display::GetMainDisplay()->get_input_manager()->enqueue_controller_send_trigger_effect_vibrate(
        0, option, position, amplitude, frequency);
  }
}

void pc_send_trigger_effect_weapon(dualsense_effects::TriggerEffectOption option,
                                   u8 start_position,
                                   u8 end_position,
                                   u8 strength) {
  if (Display::GetMainDisplay()) {
    Display::GetMainDisplay()->get_input_manager()->enqueue_controller_send_trigger_effect_weapon(
        0, option, start_position, end_position, strength);
  }
}

void pc_send_trigger_rumble(u16 left_rumble, u16 right_rumble, u32 duration_ms) {
  if (Display::GetMainDisplay()) {
    Display::GetMainDisplay()->get_input_manager()->enqueue_controller_send_trigger_rumble(
        0, left_rumble, right_rumble, duration_ms);
  }
}

void pc_set_vsync(u32 sym_val) {
  Gfx::g_global_settings.vsync = symbol_to_bool(sym_val);
}

void pc_set_msaa(int samples) {
  Gfx::g_global_settings.msaa_samples = samples;
}

void pc_set_frame_rate(int rate) {
  Gfx::g_global_settings.target_fps = rate;
}

void pc_set_game_resolution(int w, int h) {
  Gfx::g_global_settings.game_res_w = w;
  Gfx::g_global_settings.game_res_h = h;
}

void pc_set_letterbox(int w, int h) {
  Gfx::g_global_settings.lbox_w = w;
  Gfx::g_global_settings.lbox_h = h;
}

void pc_set_brightness_contrast(s32 color, s32 alpha) {
  Gfx::g_global_settings.brightness_contrast_color = color;
  Gfx::g_global_settings.brightness_contrast_alpha = alpha;
}

void pc_renderer_tree_set_lod(Gfx::RendererTreeType tree, int lod) {
  switch (tree) {
    case Gfx::RendererTreeType::TFRAG3:
      Gfx::g_global_settings.lod_tfrag = lod;
      break;
    case Gfx::RendererTreeType::TIE3:
      Gfx::g_global_settings.lod_tie = lod;
      break;
    default:
      lg::error("Invalid tree {} specified for SetLod ({})", fmt::underlying(tree), lod);
      break;
  }
}

void pc_set_collision_mask(GfxGlobalSettings::CollisionRendererMode mode, s64 mask, u32 symptr) {
  if (symbol_to_bool(symptr)) {
    Gfx::CollisionRendererSetMask(mode, mask);
  } else {
    Gfx::CollisionRendererClearMask(mode, mask);
  }
}

u32 pc_get_collision_mask(GfxGlobalSettings::CollisionRendererMode mode, s64 mask) {
  return Gfx::CollisionRendererGetMask(mode, mask) ? s7.offset + true_symbol_offset(g_game_version)
                                                   : s7.offset;
}

void pc_set_collision_wireframe(u32 symptr) {
  Gfx::g_global_settings.collision_wireframe = symbol_to_bool(symptr);
}

void pc_set_collision(u32 symptr) {
  Gfx::g_global_settings.collision_enable = symbol_to_bool(symptr);
}

void pc_set_gfx_hack(u64 which, u32 symptr) {
  switch (which) {
    case 0:  // no tex
      Gfx::g_global_settings.hack_no_tex = symbol_to_bool(symptr);
      break;
  }
}

u32 pc_get_os() {
#ifdef _WIN32
  return g_pc_port_funcs.intern_from_c("windows").offset;
#elif __linux__
  return g_pc_port_funcs.intern_from_c("linux").offset;
#elif __APPLE__
  return g_pc_port_funcs.intern_from_c("darwin").offset;
#else
  return s7.offset;
#endif
}

time_t pc_get_unix_timestamp() {
  return std::time(nullptr);
}

u64 pc_filepath_exists(u32 filepath) {
  auto filepath_str = std::string(Ptr<String>(filepath).c()->data());
  return bool_to_symbol(fs::exists(filepath_str));
}

u64 pc_mkdir_filepath(u32 filepath) {
  auto filepath_str = std::string(Ptr<String>(filepath).c()->data());
  return bool_to_symbol(file_util::create_dir_if_needed_for_file(filepath_str));
}

void pc_prof(u32 name, ProfNode::Kind kind) {
  prof().event(Ptr<String>(name).c()->data(), kind);
}

std::mt19937 extra_random_generator;
u32 pc_rand() {
  return (u32)extra_random_generator();
}

void pc_treat_pad0_as_pad1(u32 symptr) {
  Gfx::g_debug_settings.treat_pad0_as_pad1 = symbol_to_bool(symptr);
}

u32 pc_is_imgui_visible() {
  return bool_to_symbol(Gfx::g_debug_settings.show_imgui);
}

void pc_enhanced_set_sun(u32 vec_ptr) {
  auto* v = Ptr<float>(vec_ptr).c();
  g_enhanced_sun.dir[0] = v[0];
  g_enhanced_sun.dir[1] = v[1];
  g_enhanced_sun.dir[2] = v[2];
  g_enhanced_sun.shadow = g_game_version != GameVersion::Jak1 ? v[3] : 1.f;
  g_enhanced_sun.valid = true;
}

// Enhanced: Jak's position, for the grass that bends away from him
void pc_enhanced_set_player(u32 vec_ptr) {
  auto* v = Ptr<float>(vec_ptr).c();
  g_enhanced_player.pos[0] = v[0];
  g_enhanced_player.pos[1] = v[1];
  g_enhanced_player.pos[2] = v[2];
  // w: the state, plus 8 x the count of lantern switches (holding triangle), mod 64
  g_enhanced_player.state = (int)v[3] & 7;
  g_enhanced_player.lamp_toggles = ((int)v[3] >> 3) & 63;
  // (+ 512 x the flags: in water, Dark Jak, just hit)
  g_enhanced_player.flags = (int)v[3] >> 9;
  // jak 3: the jetboard's throttle (a second vector after it): in v[4] the boost the game made of
  // it (0..1), for the speed effects; out v[5] the pad's left trigger as pressed (0..1). Its own
  // kernel function would be simpler, but one more C function symbol crashes jak3 on boot
  if (g_game_version == GameVersion::Jak3) {
    g_enhanced_board_boost = v[4];
    g_enhanced_aim = v[6];
    v[5] = g_enhanced_l2_trigger;
  } else if (g_game_version == GameVersion::Jak2) {
    g_enhanced_aim = v[6];
  }
  g_enhanced_player.valid = true;
}

// Enhanced: the test switches that queue menu requests (JAK_ENHANCED_MENU=<kind>:<value>,
// JAK_ENHANCED_NAP, JAK_ENHANCED_MENU_SCRIPT). Run on the game's thread once a frame from
// pc-enhanced-set-scene, so they work without a renderer too (gk --no-display, the release gate's
// headless rows). One request slot: at most one request a frame.
static void enhanced_test_switches(const std::string& level) {
  using clock = std::chrono::steady_clock;
  static const clock::time_point t_start = clock::now();
  const double now = std::chrono::duration<double>(clock::now() - t_start).count();
  // JAK_ENHANCED_MENU=<kind>:<value> (e.g. 1:23, 2:ctysluma-alley): one request in the first frames
  // (the menu itself is opened by the renderer)
  static bool boot_asked = false;
  if (!boot_asked) {
    boot_asked = true;
    if (const char* menu = std::getenv("JAK_ENHANCED_MENU")) {
      if (const char* colon = std::strchr(menu, ':')) {
        g_enhanced_menu.ask(std::atoi(menu), colon + 1);
        return;
      }
    }
  }
  // JAK_ENHANCED_NAP=<hours> asks for a nap 8 s into the first level ("window": the nap window)
  {
    static const char* nap = std::getenv("JAK_ENHANCED_NAP");
    static double first_level_t = -1;
    if (nap && first_level_t < 0 && !level.empty() && level != "none") {
      first_level_t = now;
    }
    if (nap && first_level_t >= 0 && now - first_level_t > 8.0) {
      g_enhanced_menu.ask(std::strcmp(nap, "window") == 0 ? 12 : 11, nap);
      nap = nullptr;
      return;
    }
  }
  // JAK_ENHANCED_MENU_SCRIPT=<s>:<kind>:<value>,... queues menu requests that many seconds after the
  // first frame (before any level is up, if early enough), e.g. "0.5:1:23,1:1:6,2:1:12": three hour
  // picks in a burst
  struct Step {
    double t;
    int kind;
    std::string value;
  };
  static std::vector<Step> steps = [] {
    std::vector<Step> out;
    if (const char* e = std::getenv("JAK_ENHANCED_MENU_SCRIPT")) {
      std::string str(e);
      size_t pos = 0;
      while (pos < str.size()) {
        size_t end = str.find(',', pos);
        std::string item = str.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
        size_t c1 = item.find(':');
        size_t c2 = c1 == std::string::npos ? std::string::npos : item.find(':', c1 + 1);
        if (c2 != std::string::npos) {
          // ('/' in a value stands for ',': a teleport "3:x/y/z" late in the script, after the
          // boot's own continue has placed Jak and would undo JAK_ENHANCED_TP)
          std::string value = item.substr(c2 + 1);
          std::replace(value.begin(), value.end(), '/', ',');
          out.push_back({std::atof(item.c_str()), std::atoi(item.c_str() + c1 + 1), value});
        }
        if (end == std::string::npos) {
          break;
        }
        pos = end + 1;
      }
    }
    return out;
  }();
  static size_t next = 0;
  if (next < steps.size() && now >= steps[next].t) {
    lg::info("[enhanced] menu script {:.1f} s: request {} '{}' in {}", now, steps[next].kind,
             steps[next].value, level.empty() ? "none" : level);
    g_enhanced_menu.ask(steps[next].kind, steps[next].value);
    next++;
  }
  // (test: tuning debug.hour = an hour of the day asks for it once per change, -1 off: the hours
  // compared in one run, picked from outside)
  static const EnhancedTune t_hour("debug.hour", -1.f);
  static float asked_hour = -1.f;
  if ((float)t_hour >= 0.f && (float)t_hour != asked_hour) {
    asked_hour = (float)t_hour;
    g_enhanced_menu.ask(1, fmt::format("{}", asked_hour));
    return;
  }
  // (test: the menu's other requests from the tuning file too, each asked once per change, so one
  // run visits several places: debug.travel = a place of the list below (-1 off), debug.tp = [x, y,
  // z, yaw] (meters, degrees; in the loaded levels), debug.clock = 0 frozen / 1 running, debug.blast
  // = a harmless explosion in front of Jak every that many frames (0 stops), debug.vehicle = into a
  // vehicle of that type)
  static const char* const kTravel[] = {"desert-start",   "desert-facing-wasdoors", "wascitya-start",
                                        "ctyport-start",  "ctysluma-alley",         "ctygenb-start",
                                        "ctyinda-start",  "mhcitya-near-ctyport",   "ctyport-hiphog",
                                        "wasstada-start", "wascityb-start",         "ctyslumb-start",
                                        // (12-16: the green places, for the grass and the trees)
                                        "desert-bbush-dese", "foresta-start",       "volcanoa-start",
                                        "stadium-start",  "rubblea2-start"};
  // (Jak II's: 0-9 the city, 10-19 out of it and its other levels under the sky, 20-29 its rooms, the
  // last two just inside a door that opens)
  static const char* const kTravel2[] = {
      "ctysluma-alley", "ctyport-start",  "ctypal-tomb",    "ctymarkb-tanker",  "ctyfarma-start",
      "ctygenb-start",  "stadium-start",  "ctyslumc-slums", "ctyinda-start",    "ctyport-hiphog",
      "forest-start",   "ruins-start",    "mountain-start", "strip-start",      "atoll-start",
      "palroof-boss",   "consite-airlock", "mincan-start",  "stadiumb-start",   "skatea-start",
      "hiphog-start",   "hideout-start",  "gungame-start",  "onintent-start",   "oracle-start",
      "vinroom-start",  "kiosk-start",    "sewer-start",
      "garage-start-class3", "vinroom-face-door"};
  // (the requests below wait until a level has been up for 6 s: a debug.tp left in the tuning file
  // from the last run crashed gk (0xC0000005) while Spargus was loading. They are kept, not dropped,
  // and fire once the level is ready)
  static double level_up_t = -1;
  if (level.empty() || level == "none") {
    level_up_t = -1;
  } else if (level_up_t < 0) {
    level_up_t = now;
  }
  if (level_up_t < 0 || now - level_up_t < 6.0) {
    return;
  }
  static const EnhancedTune t_travel("debug.travel", -1.f);
  static float asked_travel = -1.f;
  if ((float)t_travel >= 0.f && (float)t_travel != asked_travel) {
    asked_travel = (float)t_travel;
    const bool jak2 = g_game_version == GameVersion::Jak2;
    const int i = std::min((int)asked_travel, (int)(jak2 ? std::size(kTravel2) : std::size(kTravel)) - 1);
    const char* const place = jak2 ? kTravel2[i] : kTravel[i];
    lg::info("[enhanced] debug.travel {} in {}", place, level.empty() ? "none" : level);
    g_enhanced_menu.ask(2, place);
    return;
  }
  static const EnhancedTune t_tp("debug.tp", {0.f, 0.f, 0.f, 0.f});
  static float asked_tp[4] = {0.f, 0.f, 0.f, 0.f};
  if (t_tp.is_set() && t_tp.size() >= 3 &&
      (t_tp[0] != asked_tp[0] || t_tp[1] != asked_tp[1] || t_tp[2] != asked_tp[2] ||
       t_tp[3] != asked_tp[3])) {
    for (int i = 0; i < 4; i++) {
      asked_tp[i] = t_tp[i];
    }
    lg::info("[enhanced] debug.tp {} {} {} yaw {}", asked_tp[0], asked_tp[1], asked_tp[2],
             t_tp.size() >= 4 ? asked_tp[3] : 0.f);
    g_enhanced_menu.ask(3, fmt::format("{},{},{},{}", asked_tp[0], asked_tp[1], asked_tp[2],
                                       t_tp.size() >= 4 ? asked_tp[3] : 0.f));
    return;
  }
  static const EnhancedTune t_clock("debug.clock", -1.f);
  static float asked_clock = -1.f;
  if ((float)t_clock >= 0.f && (float)t_clock != asked_clock) {
    asked_clock = (float)t_clock;
    g_enhanced_menu.ask(4, asked_clock > 0.5f ? "1" : "0");
    return;
  }
  static const EnhancedTune t_blast("debug.blast", -1.f);
  static float asked_blast = -1.f;
  if ((float)t_blast >= 0.f && (float)t_blast != asked_blast) {
    asked_blast = (float)t_blast;
    g_enhanced_menu.ask(7, fmt::format("{}", (int)asked_blast));
    return;
  }
  static const EnhancedTune t_vehicle("debug.vehicle", -1.f);
  static float asked_vehicle = -1.f;
  if ((float)t_vehicle >= 0.f && (float)t_vehicle != asked_vehicle) {
    asked_vehicle = (float)t_vehicle;
    g_enhanced_menu.ask(8, fmt::format("{}", (int)asked_vehicle));
    return;
  }
  // (debug.photo = 1 photo mode on, 0 off: with debug.view, a camera held anywhere)
  static const EnhancedTune t_photo("debug.photo", -1.f);
  static float asked_photo = -1.f;
  if ((float)t_photo >= 0.f && (float)t_photo != asked_photo) {
    asked_photo = (float)t_photo;
    g_enhanced_menu.photo = asked_photo > 0.5f;
    return;
  }
}

// Enhanced: the level Jak is in, the hour (0-24) and whether a cutscene plays
void pc_enhanced_set_scene(u32 name, u32 hour, u32 movie) {
  float h;
  memcpy(&h, &hour, 4);
  std::string level = Ptr<String>(name).c()->data();
  {
    std::lock_guard<std::mutex> lock(g_enhanced_scene.mutex);
    g_enhanced_scene.level = level;
    g_enhanced_scene.hour = h;
    g_enhanced_scene.movie = symbol_to_bool(movie);
    g_enhanced_scene.valid = true;
  }
  enhanced_test_switches(level);
}

// Enhanced: the game's current continue point
u64 pc_enhanced_blank_world() {
  return bool_to_symbol(g_enhanced_menu.blank_world);
}

void pc_enhanced_set_continue(u32 name) {
  std::lock_guard<std::mutex> lock(g_enhanced_scene.mutex);
  g_enhanced_scene.continue_point = Ptr<String>(name).c()->data();
}

// Enhanced: how ready the renderer has the level whose bsp name this is (the game's load doors wait for
// it): 1 its data is uploaded (geometry, textures with HD and PBR maps, detailed scenery), 2 it is
// drawn and still fading in, 4 placed objects' models are still loading (any level)
u64 pc_enhanced_level_ready(u32 name) {
  std::string n = Ptr<String>(name).c()->data();
  std::lock_guard<std::mutex> lock(g_enhanced_level_ready.mutex);
  auto& r = g_enhanced_level_ready;
  u64 out = 0;
  if (std::find(r.loaded.begin(), r.loaded.end(), n) != r.loaded.end()) {
    out |= 1;
  }
  if (std::find(r.fading.begin(), r.fading.end(), n) != r.fading.end()) {
    out |= 2;
  }
  if (r.placed_loading > 0) {
    out |= 4;
  }
  return out;
}

// Enhanced: a load door opens onto this level (bsp name) after waiting for it: show it whole, not
// dithered in, when it starts being drawn
void pc_enhanced_level_whole(u32 name) {
  std::lock_guard<std::mutex> lock(g_enhanced_level_ready.mutex);
  g_enhanced_level_ready.whole.push_back(Ptr<String>(name).c()->data());
}

// Enhanced: the game's sandstorm this frame (intensity, wind direction xz, wind speed)
void pc_enhanced_set_dust(u32 intensity, u32 wind_x, u32 wind_z, u32 vel) {
  auto f = [](u32 v) {
    float r;
    memcpy(&r, &v, 4);
    return r;
  };
  auto& d = g_enhanced_dust;
  d.intensity = f(intensity);
  d.wind_x = f(wind_x);
  d.wind_z = f(wind_z);
  d.wind_vel = f(vel);
  d.frame = d.now.load();
}

// Enhanced: thunder to play (see g_enhanced_thunder), taken once
u64 pc_enhanced_thunder() {
  return g_enhanced_thunder.exchange(0);
}

// Enhanced: the enemies and vehicles near Jak (count x y z radius), for the grass too
void pc_enhanced_set_pushers(u32 data_ptr, u32 count) {
  auto* v = Ptr<float>(data_ptr).c();
  auto& p = g_enhanced_pushers;
  p.count = std::min((int)count, EnhancedPushers::kMax);
  for (int i = 0; i < p.count; i++) {
    for (int k = 0; k < 4; k++) {
      p.pos[i][k] = v[i * 4 + k];
    }
  }
}

// Enhanced: an explosion went off (position, w = radius; game units)
void pc_enhanced_explosion(u32 vec_ptr) {
  auto* v = Ptr<float>(vec_ptr).c();
  std::lock_guard<std::mutex> lock(g_enhanced_explosions.mutex);
  if (g_enhanced_explosions.count < EnhancedExplosions::kMax) {
    float* e = g_enhanced_explosions.pending[g_enhanced_explosions.count++];
    std::memcpy(e, v, sizeof(float) * 4);
    std::memset(e + 4, 0, sizeof(float) * 4);
  }
}

// Enhanced: a gun's blast at the muzzle: pos (w = radius) and the direction it's fired (w = kind,
// see EnhancedExplosions)
void pc_enhanced_gun_blast(u32 pos_ptr, u32 dir_ptr) {
  auto* p = Ptr<float>(pos_ptr).c();
  auto* d = Ptr<float>(dir_ptr).c();
  std::lock_guard<std::mutex> lock(g_enhanced_explosions.mutex);
  if (g_enhanced_explosions.count < EnhancedExplosions::kMax) {
    float* e = g_enhanced_explosions.pending[g_enhanced_explosions.count++];
    std::memcpy(e, p, sizeof(float) * 4);
    std::memcpy(e + 4, d, sizeof(float) * 4);
  }
}

// Enhanced: where a gun's shot is, or where it hit (see EnhancedShots)
void pc_enhanced_shot(u32 pos_ptr, u32 kind, u32 id) {
  auto* p = Ptr<float>(pos_ptr).c();
  std::lock_guard<std::mutex> lock(g_enhanced_shots.mutex);
  if (g_enhanced_shots.count < EnhancedShots::kMax) {
    auto& e = g_enhanced_shots.pending[g_enhanced_shots.count++];
    std::memcpy(e.pos, p, sizeof(e.pos));
    e.kind = (int)kind;
    e.id = (int)id;
  }
}

// Enhanced: a vehicle's headlight this frame: position + strength, direction
void pc_enhanced_headlight(u32 pos_ptr, u32 dir_ptr) {
  auto* p = Ptr<float>(pos_ptr).c();
  auto* d = Ptr<float>(dir_ptr).c();
  std::lock_guard<std::mutex> lock(g_enhanced_headlights.mutex);
  if (g_enhanced_headlights.count < EnhancedHeadlights::kMax) {
    float* e = g_enhanced_headlights.pending[g_enhanced_headlights.count++];
    std::memcpy(e, p, sizeof(float) * 4);
    std::memcpy(e + 4, d, sizeof(float) * 4);
  }
}

// Enhanced: what a particle group's name says it is: a fire, a lamp, a blue lamp, a candle, or
// nothing that lights (holograms, explosions, shots, thrusters, smoke, lava)
static int enhanced_fire_kind(const std::string& name) {
  auto has = [&](const char* w) { return name.find(w) != std::string::npos; };
  for (const char* w : {"holo", "explosion", "shot", "trail", "thrust", "afterburn", "interceptor",
                        "tracer", "missile", "fma-", "smoke", "dest", "lava", "fireball", "embers",
                        "flash", "geyser"}) {
    if (has(w)) {
      return -1;
    }
  }
  if (g_game_version == GameVersion::Jak1 && name == "group-village1-pot") {
    return EnhancedFires::HEARTH;  // the fire under the kettle in Sandover's huts
  }
  const bool lamp = has("lamp") || has("lantern");
  if (has("blue") && (lamp || has("fire"))) {
    return EnhancedFires::BLUE;
  }
  if (lamp) {
    return EnhancedFires::LAMP;
  }
  if (has("candle")) {
    return EnhancedFires::CANDLE;
  }
  if (has("torch") || has("fire") || has("flame") || has("brazier") || has("burn")) {
    return EnhancedFires::FIRE;
  }
  return -1;
}

// Enhanced: a particle spawner near the camera, its position and its group's name
void pc_enhanced_fire(u32 pos_ptr, u32 name_ptr) {
  static std::unordered_map<u32, int> kinds;  // by the name's address (the groups are static)
  auto it = kinds.find(name_ptr);
  if (it == kinds.end()) {
    it = kinds.emplace(name_ptr, enhanced_fire_kind(Ptr<String>(name_ptr).c()->data())).first;
  }
  if (it->second < 0) {
    return;
  }
  auto* p = Ptr<float>(pos_ptr).c();
  std::lock_guard<std::mutex> lock(g_enhanced_fires.mutex);
  if (g_enhanced_fires.count < EnhancedFires::kMax) {
    std::memcpy(g_enhanced_fires.pending[g_enhanced_fires.count], p, sizeof(float) * 3);
    g_enhanced_fires.kind[g_enhanced_fires.count] = it->second;
    g_enhanced_fires.count++;
  }
}

// Enhanced: the lamps near the camera, count pairs of vectors (position + radius, color)
void pc_enhanced_set_lights(u32 vec_ptr, u32 count) {
  auto* v = Ptr<float>(vec_ptr).c();
  std::lock_guard<std::mutex> lock(g_enhanced_game_lights.mutex);
  int n = std::min((int)count, EnhancedGameLights::kMax);
  for (int i = 0; i < n; i++) {
    std::memcpy(g_enhanced_game_lights.pos[i], v + i * 8, sizeof(float) * 4);
    std::memcpy(g_enhanced_game_lights.color[i], v + i * 8 + 4, sizeof(float) * 4);
  }
  g_enhanced_game_lights.count = n;
}

// Enhanced: the in-game menu's pending request (see EnhancedMenu): its kind (0 = none), the value
// copied into dest (a GOAL string of max_len chars)
u64 pc_enhanced_poll_request(u32 dest, u32 max_len) {
  std::lock_guard<std::mutex> lock(g_enhanced_menu.mutex);
  int kind = g_enhanced_menu.request;
  if (kind) {
    auto* data = Ptr<String>(dest).c()->data();
    strncpy(data, g_enhanced_menu.arg.c_str(), max_len - 1);
    data[max_len - 1] = '\0';
    g_enhanced_menu.request = 0;
  }
  return kind;
}

// Enhanced: the Enhanced menu's state for the game: 2 x the times it opened, + 1 while it's open
// Enhanced: a lightning strike the renderer asked for (g_enhanced_strike): its spot written to out
// (world, game units; w: the blast's radius) and #t, once. Never when the weather doesn't affect
// play (the menu's switch, Enhanced Light)
u64 pc_enhanced_strike(u32 out) {
  std::lock_guard<std::mutex> lock(g_enhanced_strike.mutex);
  if (!g_enhanced_strike.asked) {
    return bool_to_symbol(false);
  }
  g_enhanced_strike.asked = false;
  if (!g_enhanced_play_weather.enabled || enhanced_light()) {
    return bool_to_symbol(false);
  }
  float* o = Ptr<float>(out).c();
  for (int i = 0; i < 4; i++) {
    o[i] = g_enhanced_strike.at[i];
  }
  return bool_to_symbol(true);
}

// Enhanced: where the strike hit the ground (a vector, game units): the bolt goes down to it
void pc_enhanced_strike_hit(u32 pos) {
  const float* p = Ptr<float>(pos).c();
  std::lock_guard<std::mutex> lock(g_enhanced_strike.mutex);
  for (int i = 0; i < 3; i++) {
    g_enhanced_strike.hit_pos[i] = p[i];
  }
  g_enhanced_strike.hit = true;
}

// Enhanced: whether this is Enhanced Light (the launcher's single-game build, enhanced_light.h)
u64 pc_enhanced_light() {
  return bool_to_symbol(enhanced_light());
}

u64 pc_enhanced_menu_state() {
  return (u64)(g_enhanced_menu.opens.load() * 2 + (g_enhanced_menu.open ? 1 : 0));
}

// Enhanced: whether the menu's Enhanced balance is on (not in Enhanced Light: the game plays as it was)
u64 pc_enhanced_balance() {
  return bool_to_symbol(g_enhanced_balance && !enhanced_light());
}

// Enhanced: whether the HUD shows the minimap (the menu's switch)
u64 pc_enhanced_minimap() {
  // (hidden in photo mode, and in a thick fog or sandstorm when the weather affects play)
  const auto& w = g_enhanced_play_weather;
  const bool blind = w.enabled && !enhanced_light() && std::max(w.sand.load(), w.fog.load()) > 0.7f;
  // (a level from scratch: the map of the game's world, that isn't there, off)
  return bool_to_symbol(g_enhanced_menu.minimap && !g_enhanced_menu.photo_active && !blind &&
                        !g_enhanced_menu.blank_world);
}

// Enhanced: Jak 3's parked Hellcat in the desert, the menu's "Hellcat in the desert"
u64 pc_enhanced_desert_hellcat() {
  return bool_to_symbol(g_enhanced_menu.desert_hellcat);
}

// Enhanced: Jak 3's foot IK on slopes and steps (enhanced-foot-ik, logic-target.gc), the menu's
// "Feet on slopes"; JAK_ENHANCED_FOOT_IK=0|1 wins over it
u64 pc_enhanced_foot_ik() {
  static const char* env = std::getenv("JAK_ENHANCED_FOOT_IK");
  if (env && *env) {
    return bool_to_symbol(std::atoi(env) != 0);
  }
  return bool_to_symbol(g_enhanced_menu.foot_ik);
}

// Enhanced: Jak 3's smooth animation (Catmull-Rom between the keys, process-request! in joint.gc),
// the menu's "Smooth animation"; JAK_ENHANCED_SMOOTH_ANIM=0|1 wins over it
u64 pc_enhanced_smooth_anim() {
  static const char* env = std::getenv("JAK_ENHANCED_SMOOTH_ANIM");
  if (env && *env) {
    return bool_to_symbol(std::atoi(env) != 0);
  }
  return bool_to_symbol(g_enhanced_menu.smooth_anim);
}

// Enhanced: Jak II's and Jak 3's physical ragdolls (engine/physics/enhanced-ragdoll.gc), the menu's
// "Physical ragdolls"; JAK_ENHANCED_RAGDOLL=0|1 wins over it
u64 pc_enhanced_ragdoll() {
  static const char* env = std::getenv("JAK_ENHANCED_RAGDOLL");
  if (env && *env) {
    return bool_to_symbol(std::atoi(env) != 0);
  }
  return bool_to_symbol(g_enhanced_menu.ragdoll);
}

// Enhanced: a marked bed within 3 m of pos (a vector, game units; and 2 m up or down): its place
// written to out, #f when there's none (g_enhanced_beds)
u64 pc_enhanced_bed(u32 pos, u32 out) {
  if (enhanced_light()) {
    return bool_to_symbol(false);
  }
  const float* p = Ptr<float>(pos).c();
  std::lock_guard<std::mutex> lock(g_enhanced_beds.mutex);
  const float* best = nullptr;
  float best_d2 = 3.f * 4096.f * 3.f * 4096.f;
  for (const auto& b : g_enhanced_beds.pos) {
    const float dx = b[0] - p[0], dz = b[2] - p[2];
    const float d2 = dx * dx + dz * dz;
    if (d2 < best_d2 && std::abs(b[1] - p[1]) < 2.f * 4096.f) {
      best_d2 = d2;
      best = b.data();
    }
  }
  if (!best) {
    return bool_to_symbol(false);
  }
  float* o = Ptr<float>(out).c();
  o[0] = best[0];
  o[1] = best[1];
  o[2] = best[2];
  o[3] = 1.f;
  return bool_to_symbol(true);
}

// Enhanced: a hint shown once per install (bit: which; 0 the scattergun's charge): #t the first time,
// then #f for good (saved in enhanced-settings.json)
u64 pc_enhanced_hint_once(u32 bit) {
  const int mask = 1 << (bit & 31);
  const int before = g_enhanced_menu.hints_shown.fetch_or(mask);
  if (before & mask) {
    return bool_to_symbol(false);
  }
  g_enhanced_menu.hints_dirty = true;
  return bool_to_symbol(true);
}

// Enhanced: night, for the play (more marauders in the desert); #f when it doesn't affect play
u64 pc_enhanced_night() {
  const auto& w = g_enhanced_play_weather;
  return bool_to_symbol(w.enabled && !enhanced_light() && w.night.load() > 0.5f);
}

// Enhanced: the post pass has its own weather and rain sound (the ambience loops, following the
// rain it draws): the game's rain-hiss, which follows the game's own cloud and fog, stays quiet
u64 pc_enhanced_own_rain() {
  return bool_to_symbol(g_enhanced_play_weather.own_rain.load());
}

// Enhanced: how much the sand in the air drags on wheels on sand and dirt, percent over the
// ground's own (0: none, up to 75 in a full sandstorm; 0 when the weather doesn't affect play)
u64 pc_enhanced_storm_drag() {
  const auto& w = g_enhanced_play_weather;
  return w.enabled && !enhanced_light() ? (u64)(std::clamp(w.sand.load(), 0.f, 1.f) * 75.f) : 0;
}

// Enhanced: the field of view in play, percent of the game's (the Enhanced menu)
u64 pc_enhanced_fov() {
  return (u64)std::clamp(g_enhanced_menu.fov.load(), 70, 150);
}

// Enhanced: play another game of the trilogy (1..3; for the start menu to come), the
// same process booting it; that game then picks its newest save up (pc-enhanced-switch-restore)

u64 pc_enhanced_switch_game(u32 game) {
  if (game < 1 || game > 3 || game == (u32)g_game_version || MasterExit != RuntimeExitStatus::RUNNING) {
    return 0;
  }
  lg::info("[enhanced] switching to {}", version_to_game_name((GameVersion)game));
  g_enhanced_switch_restore = true;
  g_switch_game_to = (GameVersion)game;
  MasterExit = RuntimeExitStatus::SWITCH_GAME;
  return 1;
}

// Enhanced: Jak 3's pause map draws world map `map` from the image at `image` (EE address)
void pc_enhanced_bigmap_image(u32 map, u32 image) {
  g_enhanced_bigmap.map = (int)map;
  g_enhanced_bigmap.image = image;
}

// Enhanced: once, after a switch: the save file (0..3) last written in this game, -1 for none
// (or no switch)
s64 pc_enhanced_switch_restore() {
  if (!g_enhanced_switch_restore) {
    return -1;
  }
  g_enhanced_switch_restore = false;
  static const char* const kSerial[4] = {"", "BASCUS-97124AYBABTU!", "BASCUS-97265AYBABTU!",
                                         "BASCUS-97330AYBABTU!"};
  const int v = (int)g_game_version;
  if (v < 1 || v > 3) {
    return -1;
  }
  const auto dir = file_util::get_user_memcard_dir(g_game_version) / kSerial[v];
  s64 best = -1;
  fs::file_time_type newest{};
  for (int file = 0; file < 4; file++) {
    for (int bank = 0; bank < 2; bank++) {
      std::error_code ec;
      const auto path = dir / fmt::format("bank{}.bin", file * 2 + bank);
      const auto when = fs::last_write_time(path, ec);
      if (!ec && (best < 0 || when > newest)) {
        newest = when;
        best = file;
      }
    }
  }
  lg::info("[enhanced] after the switch: save file {}", best);
  return best;
}

// Enhanced: the subtitles' size, percent of the default (the Enhanced menu)
u64 pc_enhanced_subtitle_size() {
  return (u64)std::clamp(g_enhanced_menu.subtitle_size.load(), 50, 250);
}

// Enhanced: photo mode. op 0: is it asked for (1/0); 1: the game left it (Start); 2: it's on in the
// game; 3: it's off in the game; 4: ask for it (tests, from the REPL); 5: the editor (the pause menu)
u64 pc_enhanced_photo(u32 op) {
  switch (op) {
    case 4:
      g_enhanced_menu.photo = true;
      break;
    case 5:
      g_enhanced_menu.editor = true;
      g_enhanced_menu.photo = true;
      break;
    case 1:
      // (the editor's Start: it asks whether to save first, photo mode stays on meanwhile)
      if (g_enhanced_menu.editor) {
        g_enhanced_menu.editor_leave = true;
      } else {
        g_enhanced_menu.photo = false;
      }
      break;
    case 2:
      g_enhanced_menu.photo_active = true;
      g_enhanced_menu.photo_entered_at =
          std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
      break;
    case 3:
      g_enhanced_menu.photo_active = false;
      break;
    default:
      // (Jak 1 has no editor to move photo mode's camera (pc-enhanced-editor-cam): its free camera's
      // place and axes set here, so tuning debug.view holds it for test shots there too)
      if (g_game_version == GameVersion::Jak1 && g_enhanced_menu.photo_active) {
        const u32 cam = *Ptr<u32>(g_pc_port_funcs.intern_from_c("*math-camera*").offset);
        const u32 rot = *Ptr<u32>(g_pc_port_funcs.intern_from_c("*save-camera-inv-rot*").offset);
        if (cam && rot) {
          enhanced_editor_camera(Ptr<float>(cam + 848 - 4).c(), Ptr<float>(rot).c());
        }
      }
      break;
  }
  return g_enhanced_menu.photo ? 1 : 0;
}

// Enhanced: the in-game editor moves photo mode's camera with the mouse, as Blender does: its
// position (a vector, game units) and its rotation (inv-camera-rot: rows, the camera's axes in the
// world), changed in place
// Enhanced: whether the in-game editor is on (the levels then load around its camera)
u64 pc_enhanced_editing() {
  return bool_to_symbol(g_enhanced_menu.editing());
}

u64 pc_enhanced_editor_cam(u32 trans, u32 rot) {
  enhanced_editor_camera(Ptr<float>(trans).c(), Ptr<float>(rot).c());
  return 0;
}

// Enhanced: the editor's ground probes (things let fall onto the game's collision): probe i's start
// and length down into a vector (x y z, w the length), its id into hit's y; 0 past the last, 1 to
// probe, 2 answered
u64 pc_enhanced_editor_probe(u32 i, u32 vec, u32 hit) {
  int id = 0;
  int r = enhanced_editor_probe((int)i, Ptr<float>(vec).c(), &id);
  Ptr<float>(hit).c()[1] = (float)id;
  return (u64)r;
}

// and its answer: hit's x, the share of the way down to the first hit (negative: none), y its id
u64 pc_enhanced_editor_probe_hit(u32 hit) {
  enhanced_editor_probe_hit((int)Ptr<float>(hit).c()[1], Ptr<float>(hit).c()[0]);
  return 0;
}

// Enhanced: the placed objects' collision into the collide cache as it fills: tris the next free
// collide-cache-tri, room how many fit, box the query's (min, max), seg 0 or its line (start x y z
// radius, move x y z), pat their surface. How many were added
u64 pc_enhanced_collide_fill(u32 tris, u32 room, u32 box, u32 seg, u32 pat) {
  float* out = Ptr<float>(tris).c();
  // (no line: GOAL's #f, the symbol, not a null pointer)
  const bool line = seg && seg != (u32)bool_to_symbol(false);
  const int n = enhanced_collide_tris(Ptr<float>(box).c(), line ? Ptr<float>(seg).c() : nullptr, out, 16,
                                      (int)room);
  for (int i = 0; i < n; i++) {
    // (as hfrag's: the surface, no shape behind it, the background's prim)
    u32* extra = (u32*)(out + i * 16 + 12);
    extra[0] = pat;
    extra[1] = (u32)bool_to_symbol(false);
    extra[2] = 0;
    extra[3] = 0;
  }
  return (u64)n;
}

// Enhanced: the placed objects' gameplay, once a frame: three vectors (Jak's foot and state in; the
// platform's carry and where to put him out), what happens (enhanced_gameplay)
u64 pc_enhanced_gameplay(u32 io) {
  return (u64)enhanced_gameplay(Ptr<float>(io).c());
}

// Enhanced: the minimap's size on screen, percent of the PS2's (the Enhanced menu)
u64 pc_enhanced_minimap_size() {
  return (u64)std::clamp(g_enhanced_menu.minimap_size.load(), 40, 150);
}

// Enhanced: read an environment variable (test runs pick their start point, run probes... without
// recompiling or a REPL). Copies it into dest (a GOAL string of max_len chars), #f if unset.
u64 pc_enhanced_getenv(u32 var, u32 dest, u32 max_len) {
  // (not real variables: the dev loop's requests from the REPL, done at the next frame; dest is
  // left alone, see EnhancedTune.h)
  //   (pc-enhanced-getenv "JAK_ENHANCED_DO_RELOAD_SHADERS" "" 0)
  //   (pc-enhanced-getenv "JAK_ENHANCED_DO_RELOAD_TUNE" "" 0)
  //   (pc-enhanced-getenv "JAK_ENHANCED_DO_TUNE shadow.far_range_m 1500" "" 0)
  {
    const char* req = Ptr<String>(var).c()->data();
    if (std::strncmp(req, "JAK_ENHANCED_DO_", 16) == 0) {
      if (std::strcmp(req + 16, "RELOAD_SHADERS") == 0) {
        enhanced_request_shader_reload();
      } else if (std::strcmp(req + 16, "RELOAD_TUNE") == 0) {
        enhanced_request_tune_reload();
      } else if (std::strncmp(req + 16, "TUNE ", 5) == 0) {
        enhanced_request_tune_set(req + 21);
      } else {
        return bool_to_symbol(false);
      }
      return bool_to_symbol(true);
    }
  }
  // (not a real variable: whether the Jak 2 plaza is built, see enhanced_has_piazza)
  if (std::strcmp(Ptr<String>(var).c()->data(), "JAK_ENHANCED_HAS_PIAZZA") == 0) {
    return bool_to_symbol(enhanced_has_piazza());
  }
  // (not a real variable either: the menu's "Character" name, live; JAK_ENHANCED_PLAYER=<name>
  // overrides it once at the start, enhanced-player.gc)
  if (std::strcmp(Ptr<String>(var).c()->data(), "JAK_ENHANCED_PLAYER_MENU") == 0) {
    static bool env_applied = false;
    if (!env_applied) {
      env_applied = true;
      int env_player = enhanced_character_index(std::getenv("JAK_ENHANCED_PLAYER"));
      if (env_player >= 0) {
        g_enhanced_menu.player = env_player;
      }
    }
    int player = g_enhanced_menu.player;
    if (player < 0 || player >= kEnhancedCharacterCount) {
      player = 0;
    }
    auto* data = Ptr<String>(dest).c()->data();
    strncpy(data, kEnhancedCharacterTable[player].name, max_len - 1);
    data[max_len - 1] = '\0';
    return bool_to_symbol(true);
  }
  const char* name = std::getenv(Ptr<String>(var).c()->data());
  if (!name || !*name) {
    return bool_to_symbol(false);
  }
  auto* data = Ptr<String>(dest).c()->data();
  strncpy(data, name, max_len - 1);
  data[max_len - 1] = '\0';
  return bool_to_symbol(true);
}

void pc_screen_shot() {
  g_want_screenshot = true;
}

void pc_register_screen_shot_settings(u32 ptr) {
  register_screen_shot_settings(Ptr<ScreenShotSettings>(ptr).c());
}

void pc_encode_utf8_string(u32 src_str_ptr, u32 str_dest_ptr) {
  auto str = std::string(Ptr<String>(src_str_ptr).c()->data());
  std::string version = version_to_game_name(g_game_version);
  const std::string font_bank_name = version == "jak1" ? "jak1-v2" : version;
  std::string converted =
      get_font_bank(get_text_version_from_name(font_bank_name))->convert_utf8_to_game(str);
  strcpy(Ptr<String>(str_dest_ptr).c()->data(), converted.c_str());
}

/// Initializes all functions that are common across all game versions
/// These functions have the same implementation and do not use any game specific functions (other
/// than the one to create a function in the first place)
void init_common_pc_port_functions(
    std::function<Ptr<Function>(const char*, void*)> make_func_symbol_func,
    std::function<InternFromCInfo(const char*)> intern_from_c_func,
    std::function<u64(const char*)> make_string_from_c_func) {
  g_pc_port_funcs.intern_from_c = intern_from_c_func;
  g_pc_port_funcs.make_string_from_c = make_string_from_c_func;
  // Get a 300MHz timer value. Called from EE thread
  make_func_symbol_func("__read-ee-timer", (void*)read_ee_timer);
  // Do a fast memory copy.
  make_func_symbol_func("__mem-move", (void*)pc_memmove);
  // Called from game thread to submit rendering DMA chain.
  make_func_symbol_func("__send-gfx-dma-chain", (void*)send_gfx_dma_chain);
  // Called from game thread to upload a texture outside of the main DMA chain.
  make_func_symbol_func("__pc-texture-upload-now", (void*)pc_texture_upload_now);
  make_func_symbol_func("__pc-texture-relocate", (void*)pc_texture_relocate);
  // Called from the game thread at initialization. The game thread is the only one to touch the
  // mips2c function table (through the linker and ugh this function), so no locking is needed.
  make_func_symbol_func("__pc-get-mips2c", (void*)pc_get_mips2c);
  make_func_symbol_func("__pc-force-reload-all-levels", (void*)pc_force_reload_all);
  make_func_symbol_func("__pc-force-reload-level", (void*)pc_force_reload_level);
  make_func_symbol_func("__pc-force-reload-common-level", (void*)pc_force_reload_common);

  // -- DISPLAY RELATED --
  // Returns the name of the display with the given id or #f if not found / empty
  make_func_symbol_func("pc-get-display-id", (void*)pc_get_display_id);
  make_func_symbol_func("pc-set-display-id!", (void*)pc_set_display_id);
  make_func_symbol_func("pc-get-display-name", (void*)pc_get_display_name);
  make_func_symbol_func("pc-get-display-mode", (void*)pc_get_display_mode);
  make_func_symbol_func("pc-set-display-mode!", (void*)pc_set_display_mode);
  make_func_symbol_func("pc-get-display-count", (void*)pc_get_display_count);
  // Returns resolution of the monitor's current display mode
  make_func_symbol_func("pc-get-active-display-size", (void*)pc_get_active_display_size);
  // Returns the current refresh rate of the currently selected monitor's display mode.
  make_func_symbol_func("pc-get-active-display-refresh-rate",
                        (void*)pc_get_active_display_refresh_rate);
  // Returns size of window. Called from game thread
  make_func_symbol_func("pc-get-window-size", (void*)pc_get_window_size);
  // Returns scale of window. This is for DPI stuff.
  make_func_symbol_func("pc-get-window-scale", (void*)pc_get_window_scale);
  make_func_symbol_func("pc-set-window-size!", (void*)pc_set_window_size);
  make_func_symbol_func("pc-get-num-resolutions", (void*)pc_get_num_resolutions);
  make_func_symbol_func("pc-get-resolution", (void*)pc_get_resolution);
  make_func_symbol_func("pc-is-supported-resolution?", (void*)pc_is_supported_resolution);

  // -- INPUT RELATED --
  // Returns the name of the display with the given id or #f if not found / empty
  make_func_symbol_func("pc-get-controller-name", (void*)pc_get_controller_name);
  make_func_symbol_func("pc-get-current-bind", (void*)pc_get_current_bind);
  make_func_symbol_func("pc-get-controller-count", (void*)pc_get_controller_count);
  make_func_symbol_func("pc-get-controller-index", (void*)pc_get_controller_index);
  make_func_symbol_func("pc-set-controller!", (void*)pc_set_controller);
  make_func_symbol_func("pc-get-keyboard-enabled?", (void*)pc_get_keyboard_enabled);
  make_func_symbol_func("pc-set-keyboard-enabled!", (void*)pc_set_keyboard_enabled);
  make_func_symbol_func("pc-set-mouse-options!", (void*)pc_set_mouse_options);
  make_func_symbol_func("pc-set-mouse-camera-sens!", (void*)pc_set_mouse_camera_sens);
  make_func_symbol_func("pc-ignore-background-controller-events!",
                        (void*)pc_ignore_background_controller_events);
  make_func_symbol_func("pc-current-controller-has-led?", (void*)pc_current_controller_has_led);
  make_func_symbol_func("pc-current-controller-has-rumble?",
                        (void*)pc_current_controller_has_rumble);
  make_func_symbol_func("pc-set-controller-led!", (void*)pc_set_controller_led);
  make_func_symbol_func("pc-waiting-for-bind?", (void*)pc_waiting_for_bind);
  make_func_symbol_func("pc-set-waiting-for-bind!", (void*)pc_set_waiting_for_bind);
  make_func_symbol_func("pc-stop-waiting-for-bind!", (void*)pc_stop_waiting_for_bind);
  make_func_symbol_func("pc-reset-bindings-to-defaults!", (void*)pc_reset_bindings_to_defaults);
  make_func_symbol_func("pc-set-auto-hide-cursor!", (void*)pc_set_auto_hide_cursor);
  make_func_symbol_func("pc-get-pressure-sensitivity-enabled?",
                        (void*)pc_get_pressure_sensitivity_enabled);
  make_func_symbol_func("pc-set-pressure-sensitivity-enabled!",
                        (void*)pc_set_pressure_sensitivity_enabled);
  make_func_symbol_func("pc-set-axis-scale!", (void*)pc_set_axis_scale);
  make_func_symbol_func("pc-get-axis-scale", (void*)pc_get_axis_scale);
  make_func_symbol_func("pc-current-controller-has-pressure-sensitivity?",
                        (void*)pc_current_controller_has_pressure_sensitivity);
  make_func_symbol_func("pc-current-controller-has-trigger-effect-support?",
                        (void*)pc_current_controller_has_trigger_effect_support);
  make_func_symbol_func("pc-get-trigger-effects-enabled?", (void*)pc_get_trigger_effects_enabled);
  make_func_symbol_func("pc-set-trigger-effects-enabled!", (void*)pc_set_trigger_effects_enabled);
  make_func_symbol_func("pc-clear-trigger-effect!", (void*)pc_clear_trigger_effect);
  make_func_symbol_func("pc-send-trigger-effect-feedback!", (void*)pc_send_trigger_effect_feedback);
  make_func_symbol_func("pc-send-trigger-effect-vibrate!", (void*)pc_send_trigger_effect_vibrate);
  make_func_symbol_func("pc-send-trigger-effect-weapon!", (void*)pc_send_trigger_effect_weapon);
  make_func_symbol_func("pc-send-trigger-rumble!", (void*)pc_send_trigger_rumble);

  // graphics things
  make_func_symbol_func("pc-set-vsync", (void*)pc_set_vsync);
  make_func_symbol_func("pc-set-msaa", (void*)pc_set_msaa);
  make_func_symbol_func("pc-set-frame-rate", (void*)pc_set_frame_rate);
  make_func_symbol_func("pc-set-game-resolution", (void*)pc_set_game_resolution);
  make_func_symbol_func("pc-set-brightness-contrast", (void*)pc_set_brightness_contrast);
  make_func_symbol_func("pc-set-letterbox", (void*)pc_set_letterbox);
  make_func_symbol_func("pc-renderer-tree-set-lod", (void*)pc_renderer_tree_set_lod);
  make_func_symbol_func("pc-set-collision-mode", (void*)Gfx::CollisionRendererSetMode);
  make_func_symbol_func("pc-set-collision-mask", (void*)pc_set_collision_mask);
  make_func_symbol_func("pc-get-collision-mask", (void*)pc_get_collision_mask);
  make_func_symbol_func("pc-set-collision-wireframe", (void*)pc_set_collision_wireframe);
  make_func_symbol_func("pc-set-collision", (void*)pc_set_collision);
  make_func_symbol_func("pc-set-gfx-hack", (void*)pc_set_gfx_hack);

  // -- OTHER --
  // Return the current OS as a symbol. Actually returns what it was compiled for!
  make_func_symbol_func("pc-get-os", (void*)pc_get_os);
  make_func_symbol_func("pc-get-unix-timestamp", (void*)pc_get_unix_timestamp);
  make_func_symbol_func("pc-treat-pad0-as-pad1", (void*)pc_treat_pad0_as_pad1);
  make_func_symbol_func("pc-is-imgui-visible?", (void*)pc_is_imgui_visible);

  // file related functions
  make_func_symbol_func("pc-filepath-exists?", (void*)pc_filepath_exists);
  make_func_symbol_func("pc-mkdir-file-path", (void*)pc_mkdir_filepath);

  // discord rich presence
  make_func_symbol_func("pc-discord-rpc-set", (void*)set_discord_rpc);

  // profiler
  make_func_symbol_func("pc-prof", (void*)pc_prof);

  // RNG
  make_func_symbol_func("pc-rand", (void*)pc_rand);
  make_func_symbol_func("pc-enhanced-set-sun", (void*)pc_enhanced_set_sun);
  make_func_symbol_func("pc-enhanced-set-player", (void*)pc_enhanced_set_player);
  make_func_symbol_func("pc-enhanced-set-scene", (void*)pc_enhanced_set_scene);
  make_func_symbol_func("pc-enhanced-set-continue", (void*)pc_enhanced_set_continue);
  make_func_symbol_func("pc-enhanced-blank-world", (void*)pc_enhanced_blank_world);
  make_func_symbol_func("pc-enhanced-set-dust", (void*)pc_enhanced_set_dust);
  make_func_symbol_func("pc-enhanced-thunder", (void*)pc_enhanced_thunder);
  make_func_symbol_func("pc-enhanced-set-pushers", (void*)pc_enhanced_set_pushers);
  make_func_symbol_func("pc-enhanced-explosion", (void*)pc_enhanced_explosion);
  make_func_symbol_func("pc-enhanced-gun-blast", (void*)pc_enhanced_gun_blast);
  make_func_symbol_func("pc-enhanced-shot", (void*)pc_enhanced_shot);
  make_func_symbol_func("pc-enhanced-getenv", (void*)pc_enhanced_getenv);
  make_func_symbol_func("pc-enhanced-set-lights", (void*)pc_enhanced_set_lights);
  make_func_symbol_func("pc-enhanced-headlight", (void*)pc_enhanced_headlight);
  make_func_symbol_func("pc-enhanced-fire", (void*)pc_enhanced_fire);
  make_func_symbol_func("pc-enhanced-poll-request", (void*)pc_enhanced_poll_request);
  make_func_symbol_func("pc-enhanced-minimap?", (void*)pc_enhanced_minimap);
  make_func_symbol_func("pc-enhanced-desert-hellcat?", (void*)pc_enhanced_desert_hellcat);
  make_func_symbol_func("pc-enhanced-foot-ik?", (void*)pc_enhanced_foot_ik);
  make_func_symbol_func("pc-enhanced-smooth-anim?", (void*)pc_enhanced_smooth_anim);
  make_func_symbol_func("pc-enhanced-ragdoll?", (void*)pc_enhanced_ragdoll);
  make_func_symbol_func("pc-enhanced-balance?", (void*)pc_enhanced_balance);
  make_func_symbol_func("pc-enhanced-menu-state", (void*)pc_enhanced_menu_state);
  make_func_symbol_func("pc-enhanced-level-ready", (void*)pc_enhanced_level_ready);
  make_func_symbol_func("pc-enhanced-level-whole", (void*)pc_enhanced_level_whole);
  make_func_symbol_func("pc-enhanced-light?", (void*)pc_enhanced_light);
  make_func_symbol_func("pc-enhanced-strike", (void*)pc_enhanced_strike);
  make_func_symbol_func("pc-enhanced-strike-hit", (void*)pc_enhanced_strike_hit);
  make_func_symbol_func("pc-enhanced-fov", (void*)pc_enhanced_fov);
  make_func_symbol_func("pc-enhanced-subtitle-size", (void*)pc_enhanced_subtitle_size);
  make_func_symbol_func("pc-enhanced-minimap-size", (void*)pc_enhanced_minimap_size);
  make_func_symbol_func("pc-enhanced-storm-drag", (void*)pc_enhanced_storm_drag);
  make_func_symbol_func("pc-enhanced-night?", (void*)pc_enhanced_night);
  make_func_symbol_func("pc-enhanced-own-rain?", (void*)pc_enhanced_own_rain);
  make_func_symbol_func("pc-enhanced-bed", (void*)pc_enhanced_bed);
  make_func_symbol_func("pc-enhanced-hint-once", (void*)pc_enhanced_hint_once);
  make_func_symbol_func("pc-enhanced-photo", (void*)pc_enhanced_photo);
  make_func_symbol_func("pc-enhanced-editor-cam", (void*)pc_enhanced_editor_cam);
  make_func_symbol_func("pc-enhanced-editing?", (void*)pc_enhanced_editing);
  make_func_symbol_func("pc-enhanced-editor-probe", (void*)pc_enhanced_editor_probe);
  make_func_symbol_func("pc-enhanced-editor-probe-hit", (void*)pc_enhanced_editor_probe_hit);
  make_func_symbol_func("pc-enhanced-collide-fill", (void*)pc_enhanced_collide_fill);
  make_func_symbol_func("pc-enhanced-gameplay", (void*)pc_enhanced_gameplay);
  make_func_symbol_func("pc-enhanced-switch-game", (void*)pc_enhanced_switch_game);
  make_func_symbol_func("pc-enhanced-switch-restore", (void*)pc_enhanced_switch_restore);
  make_func_symbol_func("pc-enhanced-bigmap-image", (void*)pc_enhanced_bigmap_image);

  // text
  make_func_symbol_func("pc-encode-utf8-string", (void*)pc_encode_utf8_string);

  // debugging tools
  make_func_symbol_func("pc-filter-debug-string?", (void*)pc_filter_debug_string);
  make_func_symbol_func("pc-screen-shot", (void*)pc_screen_shot);
  make_func_symbol_func("pc-register-screen-shot-settings",
                        (void*)pc_register_screen_shot_settings);
}
