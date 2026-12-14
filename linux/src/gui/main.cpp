#include "llt/config.hpp"
#include "llt/controller.hpp"
#include "llt/types.hpp"

#include <gtk/gtk.h>

#include <array>
#include <format>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

constexpr const char* kLegionCss = R"CSS(
window {
  background-color: #0b0e14;
  color: #e5e7eb;
  font-family: "Inter", "Noto Sans", "DejaVu Sans", sans-serif;
}
headerbar {
  background: linear-gradient(90deg, #111622, #1b121c);
  border-bottom: 1px solid #e11d48;
  color: #f9fafb;
}
notebook > header {
  background-color: #111622;
  border-bottom: 1px solid #262e40;
}
notebook > header > tabs > tab {
  color: #9ca3af;
  padding: 8px 16px;
  font-weight: 600;
}
notebook > header > tabs > tab:checked {
  color: #ffffff;
  border-bottom: 2px solid #e11d48;
  background-color: #181e2c;
}
.llt-card {
  background-color: #141923;
  border: 1px solid #252d3d;
  border-radius: 10px;
  padding: 14px;
}
.llt-title {
  color: #f9fafb;
  font-size: 15px;
  font-weight: 700;
}
.llt-muted {
  color: #9ca3af;
  font-size: 12px;
}
.llt-value {
  color: #f3f4f6;
  font-size: 13px;
  font-weight: 600;
}
.llt-accent {
  color: #fb7185;
  font-weight: 700;
}
.llt-pill-ok {
  background-color: #132a20;
  color: #34d399;
  border: 1px solid #10b981;
  border-radius: 12px;
  padding: 3px 10px;
  font-size: 11px;
  font-weight: 700;
}
.llt-pill-warn {
  background-color: #2c161d;
  color: #fda4af;
  border: 1px solid #e11d48;
  border-radius: 12px;
  padding: 3px 10px;
  font-size: 11px;
  font-weight: 700;
}
button.llt-mode-btn {
  background-color: #1b2230;
  color: #d1d5db;
  border: 1px solid #2f394d;
  border-radius: 8px;
  padding: 8px 14px;
  font-weight: 600;
}
button.llt-mode-btn:hover {
  border-color: #fb7185;
}
button.llt-mode-active {
  background: linear-gradient(135deg, #be123c, #e11d48);
  color: #ffffff;
  border: 1px solid #fb7185;
  border-radius: 8px;
  padding: 8px 14px;
  font-weight: 700;
}
button.llt-primary {
  background-color: #e11d48;
  color: #ffffff;
  border: 1px solid #fb7185;
  border-radius: 6px;
  padding: 6px 12px;
  font-weight: 600;
}
entry, textview, spinbutton, combobox button {
  background-color: #0f131c;
  color: #f3f4f6;
  border: 1px solid #2c3547;
  border-radius: 6px;
}
)CSS";

struct PowerLimitRow {
  std::string attr_name;
  GtkWidget* scale{nullptr};
};

struct AppState {
  llt::LegionController controller;
  llt::AutomationConfig config;
  bool updating_ui{false};

  GtkWidget* window{nullptr};
  GtkWidget* status_pill{nullptr};
  GtkWidget* feedback_label{nullptr};

  // Power mode buttons
  GtkWidget* btn_quiet{nullptr};
  GtkWidget* btn_balanced{nullptr};
  GtkWidget* btn_performance{nullptr};
  GtkWidget* btn_extreme{nullptr};
  GtkWidget* btn_custom{nullptr};
  GtkWidget* power_source_label{nullptr};

  // Custom Power Limits (lenovo-wmi-other firmware-attributes)
  GtkWidget* power_limits_box{nullptr};
  std::vector<PowerLimitRow> power_limit_rows;
  bool power_limits_initialized{false};

  // Battery
  GtkWidget* bat_summary_label{nullptr};
  GtkWidget* bat_detail_label{nullptr};
  GtkWidget* sw_conservation{nullptr};
  GtkWidget* sw_rapid_charge{nullptr};

  // GPU + Live thermal summary
  GtkWidget* gpu_label{nullptr};
  GtkWidget* dash_thermal_label{nullptr};

  // Hardware switches
  GtkWidget* sw_fn_lock{nullptr};
  GtkWidget* sw_touchpad{nullptr};
  GtkWidget* sw_camera{nullptr};
  GtkWidget* sw_usb_charging{nullptr};
  GtkWidget* sw_overdrive{nullptr};

  // Keyboard
  GtkWidget* kbd_info_label{nullptr};
  GtkWidget* kbd_scale{nullptr};
  std::array<GtkWidget*, 4> kbd_zone_btns{};

  // Fans & curves
  GtkWidget* fans_detail_label{nullptr};
  GtkWidget* fan1_curve_entry{nullptr};
  GtkWidget* fan2_curve_entry{nullptr};

  // Automation tab
  GtkWidget* auto_enabled_switch{nullptr};
  GtkWidget* auto_poll_spin{nullptr};
  GtkWidget* auto_ac_mode_combo{nullptr};
  GtkWidget* auto_ac_kbd_spin{nullptr};
  GtkWidget* auto_bat_mode_combo{nullptr};
  GtkWidget* auto_bat_kbd_spin{nullptr};
  GtkWidget* auto_path_label{nullptr};

  guint refresh_timer_id{0};
};

void set_feedback(AppState* app, const std::string& msg, bool is_error) {
  if (!app->feedback_label) {
    return;
  }
  gtk_label_set_text(GTK_LABEL(app->feedback_label), msg.c_str());
  GtkStyleContext* ctx = gtk_widget_get_style_context(app->feedback_label);
  if (is_error) {
    gtk_style_context_add_class(ctx, "llt-accent");
  } else {
    gtk_style_context_remove_class(ctx, "llt-accent");
  }
}

void update_mode_button_style(GtkWidget* btn, bool active) {
  if (!btn) {
    return;
  }
  GtkStyleContext* ctx = gtk_widget_get_style_context(btn);
  if (active) {
    gtk_style_context_remove_class(ctx, "llt-mode-btn");
    gtk_style_context_add_class(ctx, "llt-mode-active");
  } else {
    gtk_style_context_remove_class(ctx, "llt-mode-active");
    gtk_style_context_add_class(ctx, "llt-mode-btn");
  }
}

void set_switch_safe(GtkWidget* sw, const std::optional<bool>& val) {
  if (!sw) {
    return;
  }
  gtk_widget_set_sensitive(sw, val.has_value());
  gtk_switch_set_active(GTK_SWITCH(sw), val.value_or(false));
}

std::string format_curve_csv(const std::vector<llt::FanCurvePoint>& pts) {
  std::string out;
  for (std::size_t i = 0; i < pts.size(); ++i) {
    if (i > 0) {
      out += ",";
    }
    out += std::format("{}:{}", pts[i].temp_c, pts[i].rpm_or_pct);
  }
  return out;
}

std::vector<llt::FanCurvePoint> parse_curve_csv(std::string_view text) {
  std::vector<llt::FanCurvePoint> pts;
  std::istringstream iss{std::string(text)};
  std::string tok;
  while (std::getline(iss, tok, ',')) {
    const auto sep = tok.find(':');
    if (sep == std::string::npos) {
      continue;
    }
    try {
      const int t = std::stoi(tok.substr(0, sep));
      const int v = std::stoi(tok.substr(sep + 1));
      pts.push_back(llt::FanCurvePoint{t, v});
    } catch (...) {
    }
  }
  return pts;
}

void destroy_child_widget(GtkWidget* w, gpointer /*user_data*/) {
  gtk_widget_destroy(w);
}

void on_apply_power_limit_clicked(GtkWidget* btn, gpointer user_data) {
  auto* app = static_cast<AppState*>(user_data);
  const auto idx = static_cast<std::size_t>(
      GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "limit_index")));
  if (idx >= app->power_limit_rows.size()) {
    return;
  }
  const auto& row = app->power_limit_rows[idx];
  const int val = static_cast<int>(gtk_range_get_value(GTK_RANGE(row.scale)));
  if (const auto res = app->controller.set_power_limit(row.attr_name, val); !res) {
    set_feedback(app, std::format("{} failed: {}", row.attr_name, res.error()), true);
  } else {
    set_feedback(app, std::format("Power limit {} applied: {}", row.attr_name, val), false);
  }
}

void sync_power_limits_ui(AppState* app, const std::vector<llt::PowerLimitAttribute>& limits) {
  if (!app->power_limits_box) {
    return;
  }
  bool same_schema = app->power_limits_initialized &&
                     app->power_limit_rows.size() == limits.size();
  if (same_schema) {
    for (std::size_t i = 0; i < limits.size(); ++i) {
      if (app->power_limit_rows[i].attr_name != limits[i].name) {
        same_schema = false;
        break;
      }
    }
  }

  if (same_schema) {
    for (std::size_t i = 0; i < limits.size(); ++i) {
      GtkWidget* scale = app->power_limit_rows[i].scale;
      if (scale && !gtk_widget_has_focus(scale)) {
        gtk_range_set_range(GTK_RANGE(scale),
                            static_cast<double>(limits[i].min_value),
                            static_cast<double>(std::max(limits[i].min_value + 1, limits[i].max_value)));
        gtk_range_set_value(GTK_RANGE(scale), static_cast<double>(limits[i].current_value));
      }
    }
    return;
  }

  gtk_container_foreach(GTK_CONTAINER(app->power_limits_box), destroy_child_widget, nullptr);
  app->power_limit_rows.clear();
  app->power_limits_initialized = true;

  if (limits.empty()) {
    GtkWidget* empty_lbl = gtk_label_new("No firmware-attributes power limits detected");
    gtk_widget_set_halign(empty_lbl, GTK_ALIGN_START);
    gtk_style_context_add_class(gtk_widget_get_style_context(empty_lbl), "llt-muted");
    gtk_box_pack_start(GTK_BOX(app->power_limits_box), empty_lbl, FALSE, FALSE, 0);
    gtk_widget_show_all(app->power_limits_box);
    return;
  }

  for (std::size_t i = 0; i < limits.size(); ++i) {
    const auto& lim = limits[i];
    GtkWidget* item_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    GtkWidget* caption = gtk_label_new(
        std::format("{} ({}..{}, step {}) — {}",
                    lim.name, lim.min_value, lim.max_value, lim.scalar_increment, lim.display_name)
            .c_str());
    gtk_widget_set_halign(caption, GTK_ALIGN_START);
    gtk_style_context_add_class(gtk_widget_get_style_context(caption), "llt-muted");
    gtk_box_pack_start(GTK_BOX(item_box), caption, FALSE, FALSE, 0);

    GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget* scale = gtk_scale_new_with_range(
        GTK_ORIENTATION_HORIZONTAL,
        static_cast<double>(lim.min_value),
        static_cast<double>(std::max(lim.min_value + 1, lim.max_value)),
        static_cast<double>(std::max(1, lim.scalar_increment)));
    gtk_scale_set_digits(GTK_SCALE(scale), 0);
    gtk_scale_set_value_pos(GTK_SCALE(scale), GTK_POS_RIGHT);
    gtk_range_set_value(GTK_RANGE(scale), static_cast<double>(lim.current_value));

    GtkWidget* apply_btn = gtk_button_new_with_label("Apply");
    gtk_style_context_add_class(gtk_widget_get_style_context(apply_btn), "llt-primary");
    g_object_set_data(G_OBJECT(apply_btn), "limit_index", GINT_TO_POINTER(static_cast<int>(i)));
    g_signal_connect(apply_btn, "clicked", G_CALLBACK(on_apply_power_limit_clicked), app);

    gtk_box_pack_start(GTK_BOX(row), scale, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(row), apply_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(item_box), row, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(app->power_limits_box), item_box, FALSE, FALSE, 2);

    app->power_limit_rows.push_back(PowerLimitRow{lim.name, scale});
  }
  gtk_widget_show_all(app->power_limits_box);
}

void refresh_ui(AppState* app) {
  if (!app) {
    return;
  }
  app->updating_ui = true;
  const auto snap = app->controller.get_snapshot();
  const bool daemon_ok = app->controller.using_daemon();

  if (app->status_pill) {
    GtkStyleContext* ctx = gtk_widget_get_style_context(app->status_pill);
    if (daemon_ok) {
      gtk_label_set_text(GTK_LABEL(app->status_pill), "DAEMON CONNECTED");
      gtk_style_context_remove_class(ctx, "llt-pill-warn");
      gtk_style_context_add_class(ctx, "llt-pill-ok");
    } else {
      gtk_label_set_text(GTK_LABEL(app->status_pill), "DIRECT SYSFS");
      gtk_style_context_remove_class(ctx, "llt-pill-ok");
      gtk_style_context_add_class(ctx, "llt-pill-warn");
    }
  }

  update_mode_button_style(app->btn_quiet, snap.power_mode == llt::PowerMode::Quiet);
  update_mode_button_style(app->btn_balanced, snap.power_mode == llt::PowerMode::Balanced);
  update_mode_button_style(app->btn_performance, snap.power_mode == llt::PowerMode::Performance);
  update_mode_button_style(app->btn_extreme, snap.power_mode == llt::PowerMode::Extreme);
  update_mode_button_style(app->btn_custom, snap.power_mode == llt::PowerMode::Custom);
  if (app->power_source_label) {
    gtk_label_set_text(
        GTK_LABEL(app->power_source_label),
        std::format("Active: {} (source: {})", llt::to_string(snap.power_mode), snap.power_mode_source)
            .c_str());
  }

  sync_power_limits_ui(app, snap.power_limits);

  // Battery
  if (app->bat_summary_label && app->bat_detail_label) {
    const auto& b = snap.battery;
    if (!b.present) {
      gtk_label_set_text(GTK_LABEL(app->bat_summary_label), "Battery: Not detected");
      gtk_label_set_text(
          GTK_LABEL(app->bat_detail_label),
          std::format("AC Online: {}",
                      b.ac_online.has_value() ? (*b.ac_online ? "Yes" : "No") : "Unknown")
              .c_str());
    } else {
      gtk_label_set_text(
          GTK_LABEL(app->bat_summary_label),
          std::format("{} — {}% ({}) | AC: {}",
                      b.name, b.capacity_pct, b.status,
                      b.ac_online.has_value() ? (*b.ac_online ? "Plugged" : "Battery") : "Unknown")
              .c_str());
      std::string extra;
      if (b.charge_type.has_value()) {
        extra += std::format(" | Charge Type: {}", *b.charge_type);
      }
      if (b.charge_start_threshold.has_value() || b.charge_end_threshold.has_value()) {
        extra += std::format(" | Thresholds: {}-{}%",
                             b.charge_start_threshold.value_or(0),
                             b.charge_end_threshold.value_or(100));
      }
      gtk_label_set_text(
          GTK_LABEL(app->bat_detail_label),
          std::format("Power: {:.2f} W | Voltage: {:.2f} V | Temp: {} | Cycles: {} | Health: {:.1f}%{}",
                      b.power_watts,
                      b.voltage_volts,
                      b.has_temp ? std::format("{:.1f} C", b.temp_celsius) : "N/A",
                      b.cycle_count >= 0 ? std::to_string(b.cycle_count) : "N/A",
                      b.health_pct >= 0.0 ? b.health_pct : 0.0,
                      extra)
              .c_str());
    }
  }
  set_switch_safe(app->sw_conservation, snap.battery.conservation_mode);
  set_switch_safe(app->sw_rapid_charge, snap.battery.rapid_charge);

  // GPU
  if (app->gpu_label) {
    std::ostringstream gss;
    gss << "Mode: " << snap.gpu.mode_summary;
    for (const auto& d : snap.gpu.devices) {
      gss << std::format("\n• {} {} [{}] ({}) power={} ({})",
                         d.slot,
                         d.vendor_name,
                         d.device_id,
                         d.drm_card.empty() ? "pci" : d.drm_card,
                         d.runtime_status,
                         d.power_state);
    }
    if (!snap.gpu.blockers.empty()) {
      gss << "\nActive dGPU holders:";
      for (const auto& blk : snap.gpu.blockers) {
        gss << std::format("\n  - {} (pid {}) -> {}", blk.name, blk.pid, blk.device);
      }
    }
    gtk_label_set_text(GTK_LABEL(app->gpu_label), gss.str().c_str());
  }

  // Switches
  set_switch_safe(app->sw_fn_lock, snap.switches.fn_lock);
  set_switch_safe(app->sw_touchpad, snap.switches.touchpad);
  set_switch_safe(app->sw_camera, snap.switches.camera_power);
  set_switch_safe(app->sw_usb_charging, snap.switches.usb_charging);
  set_switch_safe(app->sw_overdrive, snap.switches.overdrive);

  // Keyboard
  if (app->kbd_info_label && app->kbd_scale) {
    const auto& k = snap.keyboard;
    if (k.available) {
      gtk_label_set_text(
          GTK_LABEL(app->kbd_info_label),
          std::format("{} — brightness {}/{}", k.device_name, k.brightness, k.max_brightness)
              .c_str());
      gtk_range_set_range(GTK_RANGE(app->kbd_scale), 0.0,
                          static_cast<double>(std::max(1, k.max_brightness)));
      gtk_range_set_value(GTK_RANGE(app->kbd_scale), static_cast<double>(k.brightness));
      gtk_widget_set_sensitive(app->kbd_scale, TRUE);
    } else {
      gtk_label_set_text(GTK_LABEL(app->kbd_info_label), "No keyboard backlight sysfs LED found");
      gtk_widget_set_sensitive(app->kbd_scale, FALSE);
    }
    for (std::size_t i = 0; i < 4; ++i) {
      if (app->kbd_zone_btns[i]) {
        GdkRGBA rgba{
            static_cast<double>(k.zones[i].r) / 255.0,
            static_cast<double>(k.zones[i].g) / 255.0,
            static_cast<double>(k.zones[i].b) / 255.0,
            1.0,
        };
        gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(app->kbd_zone_btns[i]), &rgba);
        gtk_widget_set_sensitive(app->kbd_zone_btns[i], k.supports_rgb_zones ? TRUE : FALSE);
      }
    }
  }

  // Thermals & Fans
  const std::string thermal_txt = llt::format_fans_human(snap.thermals);
  if (app->dash_thermal_label) {
    gtk_label_set_text(GTK_LABEL(app->dash_thermal_label), thermal_txt.c_str());
  }
  if (app->fans_detail_label) {
    gtk_label_set_text(GTK_LABEL(app->fans_detail_label), thermal_txt.c_str());
  }
  if (app->fan1_curve_entry && !gtk_widget_has_focus(app->fan1_curve_entry)) {
    gtk_entry_set_text(GTK_ENTRY(app->fan1_curve_entry),
                       format_curve_csv(snap.thermals.fan1_curve).c_str());
  }
  if (app->fan2_curve_entry && !gtk_widget_has_focus(app->fan2_curve_entry)) {
    gtk_entry_set_text(GTK_ENTRY(app->fan2_curve_entry),
                       format_curve_csv(snap.thermals.fan2_curve).c_str());
  }

  app->updating_ui = false;
}

void on_mode_clicked(GtkWidget* btn, gpointer user_data) {
  auto* app = static_cast<AppState*>(user_data);
  const auto mode_val = static_cast<llt::PowerMode>(
      GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "power_mode")));
  if (const auto res = app->controller.set_power_mode(mode_val); !res) {
    set_feedback(app, "Mode change failed: " + res.error(), true);
  } else {
    set_feedback(app, std::format("Power mode set to {}", llt::to_string(mode_val)), false);
  }
  refresh_ui(app);
}

gboolean on_conservation_toggled(GtkSwitch* /*sw*/, gboolean state, gpointer user_data) {
  auto* app = static_cast<AppState*>(user_data);
  if (app->updating_ui) {
    return FALSE;
  }
  if (const auto res = app->controller.set_conservation_mode(state != FALSE); !res) {
    set_feedback(app, "Conservation failed: " + res.error(), true);
  } else {
    set_feedback(app, std::format("Conservation mode {}", state ? "enabled" : "disabled"), false);
  }
  refresh_ui(app);
  return FALSE;
}

gboolean on_rapid_toggled(GtkSwitch* /*sw*/, gboolean state, gpointer user_data) {
  auto* app = static_cast<AppState*>(user_data);
  if (app->updating_ui) {
    return FALSE;
  }
  if (const auto res = app->controller.set_rapid_charge(state != FALSE); !res) {
    set_feedback(app, "Rapid charge failed: " + res.error(), true);
  } else {
    set_feedback(app, std::format("Rapid charge {}", state ? "enabled" : "disabled"), false);
  }
  refresh_ui(app);
  return FALSE;
}

gboolean on_hw_switch_toggled(GtkSwitch* sw, gboolean state, gpointer user_data) {
  auto* app = static_cast<AppState*>(user_data);
  if (app->updating_ui) {
    return FALSE;
  }
  const auto hw = static_cast<llt::HardwareSwitch>(
      GPOINTER_TO_INT(g_object_get_data(G_OBJECT(sw), "hw_switch")));
  if (const auto res = app->controller.set_hardware_switch(hw, state != FALSE); !res) {
    set_feedback(app, std::format("{} failed: {}", llt::to_cli_name(hw), res.error()), true);
  } else {
    set_feedback(app, std::format("{} -> {}", llt::to_cli_name(hw), state ? "on" : "off"), false);
  }
  refresh_ui(app);
  return FALSE;
}

void on_kbd_preset_clicked(GtkWidget* btn, gpointer user_data) {
  auto* app = static_cast<AppState*>(user_data);
  const auto preset = static_cast<llt::KbdPreset>(
      GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "kbd_preset")));
  if (const auto res = app->controller.set_kbd_preset(preset); !res) {
    set_feedback(app, "Kbd preset failed: " + res.error(), true);
  } else {
    set_feedback(app, "Keyboard backlight updated", false);
  }
  refresh_ui(app);
}

void on_kbd_scale_changed(GtkRange* range, gpointer user_data) {
  auto* app = static_cast<AppState*>(user_data);
  if (app->updating_ui) {
    return;
  }
  const int val = static_cast<int>(gtk_range_get_value(range));
  if (const auto res = app->controller.set_kbd_brightness(val); !res) {
    set_feedback(app, "Kbd brightness failed: " + res.error(), true);
  } else {
    set_feedback(app, std::format("Keyboard brightness set to {}", val), false);
  }
}

void on_apply_rgb_clicked(GtkWidget* /*btn*/, gpointer user_data) {
  auto* app = static_cast<AppState*>(user_data);
  std::array<llt::RgbColor, 4> zones{};
  for (std::size_t i = 0; i < 4; ++i) {
    GdkRGBA rgba{};
    gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(app->kbd_zone_btns[i]), &rgba);
    zones[i] = llt::RgbColor{
        static_cast<std::uint8_t>(rgba.red * 255.0 + 0.5),
        static_cast<std::uint8_t>(rgba.green * 255.0 + 0.5),
        static_cast<std::uint8_t>(rgba.blue * 255.0 + 0.5),
    };
  }
  if (const auto res = app->controller.set_kbd_rgb_zones(zones); !res) {
    set_feedback(app, "RGB update failed: " + res.error(), true);
  } else {
    set_feedback(app, "4-Zone RGB updated", false);
  }
}

void on_apply_curve_clicked(GtkWidget* btn, gpointer user_data) {
  auto* app = static_cast<AppState*>(user_data);
  const int fan_idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "fan_index"));
  GtkWidget* entry = (fan_idx == 1) ? app->fan1_curve_entry : app->fan2_curve_entry;
  const std::string text = gtk_entry_get_text(GTK_ENTRY(entry));
  const auto pts = parse_curve_csv(text);
  if (pts.empty()) {
    set_feedback(app, "Enter points as temp:value,temp:value (e.g. 45:1800,70:3600)", true);
    return;
  }
  if (const auto res = app->controller.set_fan_curve(fan_idx, pts); !res) {
    set_feedback(app, std::format("Fan {} curve failed: {}", fan_idx, res.error()), true);
  } else {
    set_feedback(app, std::format("Fan {} curve applied", fan_idx), false);
  }
}

int mode_to_combo_index(const std::optional<llt::PowerMode>& m) {
  if (!m) return 1;
  switch (*m) {
    case llt::PowerMode::Quiet:
      return 0;
    case llt::PowerMode::Balanced:
      return 1;
    case llt::PowerMode::Performance:
      return 2;
    case llt::PowerMode::Extreme:
      return 3;
    case llt::PowerMode::Custom:
      return 4;
    case llt::PowerMode::Unknown:
      return 1;
  }
  return 1;
}

llt::PowerMode combo_index_to_mode(int idx) {
  switch (idx) {
    case 0:
      return llt::PowerMode::Quiet;
    case 1:
      return llt::PowerMode::Balanced;
    case 2:
      return llt::PowerMode::Performance;
    case 3:
      return llt::PowerMode::Extreme;
    case 4:
      return llt::PowerMode::Custom;
    default:
      return llt::PowerMode::Balanced;
  }
}

void on_save_automation_clicked(GtkWidget* /*btn*/, gpointer user_data) {
  auto* app = static_cast<AppState*>(user_data);
  app->config.enabled = gtk_switch_get_active(GTK_SWITCH(app->auto_enabled_switch)) != FALSE;
  app->config.poll_interval_ms =
      static_cast<int>(gtk_spin_button_get_value(GTK_SPIN_BUTTON(app->auto_poll_spin)));
  app->config.on_ac.power_mode = combo_index_to_mode(
      gtk_combo_box_get_active(GTK_COMBO_BOX(app->auto_ac_mode_combo)));
  app->config.on_ac.kbd_brightness =
      static_cast<int>(gtk_spin_button_get_value(GTK_SPIN_BUTTON(app->auto_ac_kbd_spin)));
  app->config.on_battery.power_mode = combo_index_to_mode(
      gtk_combo_box_get_active(GTK_COMBO_BOX(app->auto_bat_mode_combo)));
  app->config.on_battery.kbd_brightness =
      static_cast<int>(gtk_spin_button_get_value(GTK_SPIN_BUTTON(app->auto_bat_kbd_spin)));

  const auto target = llt::user_config_path();
  if (const auto res = llt::save_automation_config(app->config, target); !res) {
    set_feedback(app, "Save config failed: " + res.error(), true);
    return;
  }
  (void)app->controller.reload_daemon_config();
  gtk_label_set_text(GTK_LABEL(app->auto_path_label),
                     std::format("Saved to {}", target.string()).c_str());
  set_feedback(app, "Automation config saved and daemon reloaded", false);
}

void on_refresh_clicked(GtkWidget* /*btn*/, gpointer user_data) {
  refresh_ui(static_cast<AppState*>(user_data));
}

gboolean on_periodic_refresh(gpointer user_data) {
  refresh_ui(static_cast<AppState*>(user_data));
  return G_SOURCE_CONTINUE;
}

GtkWidget* make_card(const char* title, GtkWidget** out_box) {
  GtkWidget* frame = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  gtk_style_context_add_class(gtk_widget_get_style_context(frame), "llt-card");
  GtkWidget* lbl = gtk_label_new(title);
  gtk_widget_set_halign(lbl, GTK_ALIGN_START);
  gtk_style_context_add_class(gtk_widget_get_style_context(lbl), "llt-title");
  gtk_box_pack_start(GTK_BOX(frame), lbl, FALSE, FALSE, 0);
  *out_box = frame;
  return frame;
}

GtkWidget* add_switch_row(GtkWidget* parent, const char* label_text, GCallback cb, AppState* app,
                          const char* data_key = nullptr, int data_val = 0) {
  GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
  GtkWidget* lbl = gtk_label_new(label_text);
  gtk_widget_set_halign(lbl, GTK_ALIGN_START);
  gtk_box_pack_start(GTK_BOX(row), lbl, TRUE, TRUE, 0);
  GtkWidget* sw = gtk_switch_new();
  if (data_key) {
    g_object_set_data(G_OBJECT(sw), data_key, GINT_TO_POINTER(data_val));
  }
  g_signal_connect(sw, "state-set", cb, app);
  gtk_box_pack_end(GTK_BOX(row), sw, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(parent), row, FALSE, FALSE, 2);
  return sw;
}

GtkWidget* make_mode_combo(int active_idx) {
  GtkWidget* combo = gtk_combo_box_text_new();
  gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(combo), "quiet");
  gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(combo), "balanced");
  gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(combo), "performance");
  gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(combo), "extreme");
  gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(combo), "custom");
  gtk_combo_box_set_active(GTK_COMBO_BOX(combo), active_idx);
  return combo;
}

void build_ui(AppState* app) {
  GtkCssProvider* provider = gtk_css_provider_new();
  gtk_css_provider_load_from_data(provider, kLegionCss, -1, nullptr);
  if (GdkScreen* screen = gdk_screen_get_default()) {
    gtk_style_context_add_provider_for_screen(
        screen, GTK_STYLE_PROVIDER(provider), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
  }
  g_object_unref(provider);

  app->window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  gtk_window_set_title(GTK_WINDOW(app->window), "Lenovo Legion Toolkit");
  gtk_window_set_default_size(GTK_WINDOW(app->window), 920, 680);

  GtkWidget* header = gtk_header_bar_new();
  gtk_header_bar_set_show_close_button(GTK_HEADER_BAR(header), TRUE);
  gtk_header_bar_set_title(GTK_HEADER_BAR(header), "Lenovo Legion Toolkit");
  gtk_header_bar_set_subtitle(GTK_HEADER_BAR(header), "Linux C++26 Hardware Control");

  app->status_pill = gtk_label_new("CHECKING...");
  gtk_style_context_add_class(gtk_widget_get_style_context(app->status_pill), "llt-pill-warn");
  gtk_header_bar_pack_start(GTK_HEADER_BAR(header), app->status_pill);

  GtkWidget* refresh_btn = gtk_button_new_with_label("Refresh");
  gtk_style_context_add_class(gtk_widget_get_style_context(refresh_btn), "llt-mode-btn");
  g_signal_connect(refresh_btn, "clicked", G_CALLBACK(on_refresh_clicked), app);
  gtk_header_bar_pack_end(GTK_HEADER_BAR(header), refresh_btn);

  gtk_window_set_titlebar(GTK_WINDOW(app->window), header);

  GtkWidget* root_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  gtk_container_set_border_width(GTK_CONTAINER(root_box), 10);
  gtk_container_add(GTK_CONTAINER(app->window), root_box);

  GtkWidget* notebook = gtk_notebook_new();
  gtk_box_pack_start(GTK_BOX(root_box), notebook, TRUE, TRUE, 0);

  // --- Tab 1: Dashboard ---
  GtkWidget* dash_scroll = gtk_scrolled_window_new(nullptr, nullptr);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(dash_scroll),
                                 GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  GtkWidget* dash_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
  gtk_container_set_border_width(GTK_CONTAINER(dash_page), 12);
  gtk_container_add(GTK_CONTAINER(dash_scroll), dash_page);

  GtkWidget* mode_card = nullptr;
  make_card("Thermal / Power Mode", &mode_card);
  GtkWidget* mode_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  auto make_mode_btn = [&](const char* label, llt::PowerMode m) {
    GtkWidget* b = gtk_button_new_with_label(label);
    g_object_set_data(G_OBJECT(b), "power_mode", GINT_TO_POINTER(static_cast<int>(m)));
    g_signal_connect(b, "clicked", G_CALLBACK(on_mode_clicked), app);
    gtk_box_pack_start(GTK_BOX(mode_row), b, TRUE, TRUE, 0);
    return b;
  };
  app->btn_quiet = make_mode_btn("Quiet", llt::PowerMode::Quiet);
  app->btn_balanced = make_mode_btn("Balanced", llt::PowerMode::Balanced);
  app->btn_performance = make_mode_btn("Performance", llt::PowerMode::Performance);
  app->btn_extreme = make_mode_btn("Extreme", llt::PowerMode::Extreme);
  app->btn_custom = make_mode_btn("Custom", llt::PowerMode::Custom);
  gtk_box_pack_start(GTK_BOX(mode_card), mode_row, FALSE, FALSE, 0);
  app->power_source_label = gtk_label_new("Active: unknown");
  gtk_widget_set_halign(app->power_source_label, GTK_ALIGN_START);
  gtk_style_context_add_class(gtk_widget_get_style_context(app->power_source_label), "llt-muted");
  gtk_box_pack_start(GTK_BOX(mode_card), app->power_source_label, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(dash_page), mode_card, FALSE, FALSE, 0);

  GtkWidget* limits_card = nullptr;
  make_card("Custom Power Limits (lenovo-wmi-other)", &limits_card);
  app->power_limits_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  gtk_box_pack_start(GTK_BOX(limits_card), app->power_limits_box, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(dash_page), limits_card, FALSE, FALSE, 0);

  GtkWidget* bat_card = nullptr;
  make_card("Battery & Power Delivery", &bat_card);
  app->bat_summary_label = gtk_label_new("Battery: reading...");
  gtk_widget_set_halign(app->bat_summary_label, GTK_ALIGN_START);
  gtk_style_context_add_class(gtk_widget_get_style_context(app->bat_summary_label), "llt-value");
  app->bat_detail_label = gtk_label_new("");
  gtk_widget_set_halign(app->bat_detail_label, GTK_ALIGN_START);
  gtk_style_context_add_class(gtk_widget_get_style_context(app->bat_detail_label), "llt-muted");
  gtk_box_pack_start(GTK_BOX(bat_card), app->bat_summary_label, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(bat_card), app->bat_detail_label, FALSE, FALSE, 0);
  app->sw_conservation = add_switch_row(
      bat_card, "Battery Conservation Mode (Limit ~80%)", G_CALLBACK(on_conservation_toggled), app);
  app->sw_rapid_charge = add_switch_row(
      bat_card, "Rapid Charge", G_CALLBACK(on_rapid_toggled), app);
  gtk_box_pack_start(GTK_BOX(dash_page), bat_card, FALSE, FALSE, 0);

  GtkWidget* bottom_split = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
  GtkWidget* gpu_card = nullptr;
  make_card("GPU Hybrid / dGPU State", &gpu_card);
  app->gpu_label = gtk_label_new("Inspecting DRM/PCI...");
  gtk_widget_set_halign(app->gpu_label, GTK_ALIGN_START);
  gtk_label_set_line_wrap(GTK_LABEL(app->gpu_label), TRUE);
  gtk_box_pack_start(GTK_BOX(gpu_card), app->gpu_label, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(bottom_split), gpu_card, TRUE, TRUE, 0);

  GtkWidget* therm_card = nullptr;
  make_card("Live Temps & Fans", &therm_card);
  app->dash_thermal_label = gtk_label_new("Reading hwmon...");
  gtk_widget_set_halign(app->dash_thermal_label, GTK_ALIGN_START);
  gtk_box_pack_start(GTK_BOX(therm_card), app->dash_thermal_label, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(bottom_split), therm_card, TRUE, TRUE, 0);

  gtk_box_pack_start(GTK_BOX(dash_page), bottom_split, TRUE, TRUE, 0);
  gtk_notebook_append_page(GTK_NOTEBOOK(notebook), dash_scroll, gtk_label_new("Dashboard"));

  // --- Tab 2: Hardware & Keyboard ---
  GtkWidget* hw_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
  gtk_container_set_border_width(GTK_CONTAINER(hw_page), 12);

  GtkWidget* sw_card = nullptr;
  make_card("Hardware Switches", &sw_card);
  app->sw_fn_lock = add_switch_row(sw_card, "Fn Lock", G_CALLBACK(on_hw_switch_toggled), app,
                                   "hw_switch", static_cast<int>(llt::HardwareSwitch::FnLock));
  app->sw_touchpad = add_switch_row(sw_card, "Touchpad Enabled", G_CALLBACK(on_hw_switch_toggled), app,
                                    "hw_switch", static_cast<int>(llt::HardwareSwitch::Touchpad));
  app->sw_camera = add_switch_row(sw_card, "Camera Power", G_CALLBACK(on_hw_switch_toggled), app,
                                  "hw_switch", static_cast<int>(llt::HardwareSwitch::CameraPower));
  app->sw_usb_charging = add_switch_row(
      sw_card, "Always-On USB Charging", G_CALLBACK(on_hw_switch_toggled), app,
      "hw_switch", static_cast<int>(llt::HardwareSwitch::UsbCharging));
  app->sw_overdrive = add_switch_row(sw_card, "Display Overdrive", G_CALLBACK(on_hw_switch_toggled),
                                     app, "hw_switch", static_cast<int>(llt::HardwareSwitch::Overdrive));
  gtk_box_pack_start(GTK_BOX(hw_page), sw_card, FALSE, FALSE, 0);

  GtkWidget* kbd_card = nullptr;
  make_card("Keyboard Backlight & 4-Zone RGB", &kbd_card);
  app->kbd_info_label = gtk_label_new("Keyboard backlight");
  gtk_widget_set_halign(app->kbd_info_label, GTK_ALIGN_START);
  gtk_box_pack_start(GTK_BOX(kbd_card), app->kbd_info_label, FALSE, FALSE, 0);

  GtkWidget* kbd_btn_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  auto make_kbd_btn = [&](const char* lbl, llt::KbdPreset p) {
    GtkWidget* b = gtk_button_new_with_label(lbl);
    gtk_style_context_add_class(gtk_widget_get_style_context(b), "llt-mode-btn");
    g_object_set_data(G_OBJECT(b), "kbd_preset", GINT_TO_POINTER(static_cast<int>(p)));
    g_signal_connect(b, "clicked", G_CALLBACK(on_kbd_preset_clicked), app);
    gtk_box_pack_start(GTK_BOX(kbd_btn_row), b, TRUE, TRUE, 0);
  };
  make_kbd_btn("Off", llt::KbdPreset::Off);
  make_kbd_btn("Low", llt::KbdPreset::Low);
  make_kbd_btn("High", llt::KbdPreset::High);
  gtk_box_pack_start(GTK_BOX(kbd_card), kbd_btn_row, FALSE, FALSE, 0);

  app->kbd_scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 2, 1);
  g_signal_connect(app->kbd_scale, "value-changed", G_CALLBACK(on_kbd_scale_changed), app);
  gtk_box_pack_start(GTK_BOX(kbd_card), app->kbd_scale, FALSE, FALSE, 0);

  GtkWidget* rgb_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  for (std::size_t i = 0; i < 4; ++i) {
    app->kbd_zone_btns[i] = gtk_color_button_new();
    gtk_box_pack_start(GTK_BOX(rgb_row), app->kbd_zone_btns[i], TRUE, TRUE, 0);
  }
  GtkWidget* apply_rgb = gtk_button_new_with_label("Apply 4-Zone RGB");
  gtk_style_context_add_class(gtk_widget_get_style_context(apply_rgb), "llt-primary");
  g_signal_connect(apply_rgb, "clicked", G_CALLBACK(on_apply_rgb_clicked), app);
  gtk_box_pack_start(GTK_BOX(rgb_row), apply_rgb, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(kbd_card), rgb_row, FALSE, FALSE, 0);

  gtk_box_pack_start(GTK_BOX(hw_page), kbd_card, FALSE, FALSE, 0);
  gtk_notebook_append_page(GTK_NOTEBOOK(notebook), hw_page, gtk_label_new("Hardware & RGB"));

  // --- Tab 3: Fans & Curves ---
  GtkWidget* fans_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
  gtk_container_set_border_width(GTK_CONTAINER(fans_page), 12);
  GtkWidget* fans_card = nullptr;
  make_card("hwmon Sensors & Fan RPMs", &fans_card);
  app->fans_detail_label = gtk_label_new("Scanning hwmon...");
  gtk_widget_set_halign(app->fans_detail_label, GTK_ALIGN_START);
  gtk_box_pack_start(GTK_BOX(fans_card), app->fans_detail_label, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(fans_page), fans_card, FALSE, FALSE, 0);

  GtkWidget* curve_card = nullptr;
  make_card("Custom Fan Curves (tempC:rpm_or_pwm, ...)", &curve_card);
  GtkWidget* f1_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  app->fan1_curve_entry = gtk_entry_new();
  gtk_entry_set_placeholder_text(GTK_ENTRY(app->fan1_curve_entry), "45:1800,60:2800,80:4200");
  GtkWidget* f1_btn = gtk_button_new_with_label("Apply Fan 1");
  gtk_style_context_add_class(gtk_widget_get_style_context(f1_btn), "llt-primary");
  g_object_set_data(G_OBJECT(f1_btn), "fan_index", GINT_TO_POINTER(1));
  g_signal_connect(f1_btn, "clicked", G_CALLBACK(on_apply_curve_clicked), app);
  gtk_box_pack_start(GTK_BOX(f1_row), gtk_label_new("Fan 1:"), FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(f1_row), app->fan1_curve_entry, TRUE, TRUE, 0);
  gtk_box_pack_start(GTK_BOX(f1_row), f1_btn, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(curve_card), f1_row, FALSE, FALSE, 0);

  GtkWidget* f2_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  app->fan2_curve_entry = gtk_entry_new();
  gtk_entry_set_placeholder_text(GTK_ENTRY(app->fan2_curve_entry), "45:1800,60:2800,80:4200");
  GtkWidget* f2_btn = gtk_button_new_with_label("Apply Fan 2");
  gtk_style_context_add_class(gtk_widget_get_style_context(f2_btn), "llt-primary");
  g_object_set_data(G_OBJECT(f2_btn), "fan_index", GINT_TO_POINTER(2));
  g_signal_connect(f2_btn, "clicked", G_CALLBACK(on_apply_curve_clicked), app);
  gtk_box_pack_start(GTK_BOX(f2_row), gtk_label_new("Fan 2:"), FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(f2_row), app->fan2_curve_entry, TRUE, TRUE, 0);
  gtk_box_pack_start(GTK_BOX(f2_row), f2_btn, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(curve_card), f2_row, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(fans_page), curve_card, FALSE, FALSE, 0);
  gtk_notebook_append_page(GTK_NOTEBOOK(notebook), fans_page, gtk_label_new("Fans & Curves"));

  // --- Tab 4: Automation ---
  app->config = llt::load_automation_config();
  GtkWidget* auto_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
  gtk_container_set_border_width(GTK_CONTAINER(auto_page), 12);
  GtkWidget* auto_card = nullptr;
  make_card("AC Plug / Unplug Automation Rules", &auto_card);

  GtkWidget* en_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
  gtk_box_pack_start(GTK_BOX(en_row), gtk_label_new("Enable AC Automation"), TRUE, TRUE, 0);
  app->auto_enabled_switch = gtk_switch_new();
  gtk_switch_set_active(GTK_SWITCH(app->auto_enabled_switch), app->config.enabled);
  gtk_box_pack_end(GTK_BOX(en_row), app->auto_enabled_switch, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(auto_card), en_row, FALSE, FALSE, 0);

  GtkWidget* poll_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
  gtk_box_pack_start(GTK_BOX(poll_row), gtk_label_new("Poll Interval (ms)"), TRUE, TRUE, 0);
  app->auto_poll_spin = gtk_spin_button_new_with_range(250, 60000, 250);
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(app->auto_poll_spin), app->config.poll_interval_ms);
  gtk_box_pack_end(GTK_BOX(poll_row), app->auto_poll_spin, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(auto_card), poll_row, FALSE, FALSE, 0);

  GtkWidget* ac_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
  gtk_box_pack_start(GTK_BOX(ac_row), gtk_label_new("On AC Power -> Mode / Kbd:"), TRUE, TRUE, 0);
  app->auto_ac_mode_combo = make_mode_combo(mode_to_combo_index(app->config.on_ac.power_mode));
  app->auto_ac_kbd_spin = gtk_spin_button_new_with_range(0, 255, 1);
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(app->auto_ac_kbd_spin),
                            app->config.on_ac.kbd_brightness.value_or(2));
  gtk_box_pack_end(GTK_BOX(ac_row), app->auto_ac_kbd_spin, FALSE, FALSE, 0);
  gtk_box_pack_end(GTK_BOX(ac_row), app->auto_ac_mode_combo, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(auto_card), ac_row, FALSE, FALSE, 0);

  GtkWidget* bat_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
  gtk_box_pack_start(GTK_BOX(bat_row), gtk_label_new("On Battery -> Mode / Kbd:"), TRUE, TRUE, 0);
  app->auto_bat_mode_combo =
      make_mode_combo(mode_to_combo_index(app->config.on_battery.power_mode));
  app->auto_bat_kbd_spin = gtk_spin_button_new_with_range(0, 255, 1);
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(app->auto_bat_kbd_spin),
                            app->config.on_battery.kbd_brightness.value_or(1));
  gtk_box_pack_end(GTK_BOX(bat_row), app->auto_bat_kbd_spin, FALSE, FALSE, 0);
  gtk_box_pack_end(GTK_BOX(bat_row), app->auto_bat_mode_combo, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(auto_card), bat_row, FALSE, FALSE, 0);

  GtkWidget* save_btn = gtk_button_new_with_label("Save Config & Reload Daemon");
  gtk_style_context_add_class(gtk_widget_get_style_context(save_btn), "llt-primary");
  g_signal_connect(save_btn, "clicked", G_CALLBACK(on_save_automation_clicked), app);
  gtk_box_pack_start(GTK_BOX(auto_card), save_btn, FALSE, FALSE, 4);

  app->auto_path_label = gtk_label_new(
      std::format("Config source: {}",
                  app->config.loaded_from.empty() ? llt::user_config_path().string()
                                                  : app->config.loaded_from)
          .c_str());
  gtk_widget_set_halign(app->auto_path_label, GTK_ALIGN_START);
  gtk_style_context_add_class(gtk_widget_get_style_context(app->auto_path_label), "llt-muted");
  gtk_box_pack_start(GTK_BOX(auto_card), app->auto_path_label, FALSE, FALSE, 0);

  gtk_box_pack_start(GTK_BOX(auto_page), auto_card, FALSE, FALSE, 0);
  gtk_notebook_append_page(GTK_NOTEBOOK(notebook), auto_page, gtk_label_new("Automation"));

  app->feedback_label = gtk_label_new("Ready");
  gtk_widget_set_halign(app->feedback_label, GTK_ALIGN_START);
  gtk_style_context_add_class(gtk_widget_get_style_context(app->feedback_label), "llt-muted");
  gtk_box_pack_end(GTK_BOX(root_box), app->feedback_label, FALSE, FALSE, 0);

  refresh_ui(app);
}

int run_self_test(int argc, char* argv[]) {
  auto app = std::make_unique<AppState>();
  const auto snap = app->controller.get_snapshot();
  if (llt::to_json(snap).empty()) {
    std::cerr << "GUI self-test failed core snapshot\n";
    return 1;
  }
  const auto parsed = llt::parse_automation_ini(llt::serialize_automation_ini(llt::load_automation_config()));
  if (!parsed) {
    std::cerr << "GUI self-test failed config roundtrip\n";
    return 1;
  }

  if (gtk_init_check(&argc, &argv)) {
    build_ui(app.get());
    if (!app->window || !app->btn_quiet || !app->btn_extreme || !app->power_limits_box ||
        !app->sw_conservation || !app->kbd_scale || !app->auto_enabled_switch) {
      std::cerr << "GUI self-test failed widget creation\n";
      return 1;
    }
    while (gtk_events_pending()) {
      gtk_main_iteration();
    }
    gtk_widget_destroy(app->window);
    std::cout << "legion-toolkit GUI self-test passed (GTK3 display active)\n";
  } else {
    std::cout << "legion-toolkit GUI self-test passed (headless mode; no X11/Wayland display)\n";
  }
  return 0;
}

}  // namespace

int main(int argc, char* argv[]) {
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg(argv[i]);
    if (arg == "--version" || arg == "-v") {
      std::cout << "legion-toolkit " << LLT_VERSION << " (C++26 GTK3)\n";
      return 0;
    }
    if (arg == "--self-test") {
      return run_self_test(argc, argv);
    }
  }

  gtk_init(&argc, &argv);
  auto app = std::make_unique<AppState>();
  build_ui(app.get());
  g_signal_connect(app->window, "destroy", G_CALLBACK(gtk_main_quit), nullptr);
  app->refresh_timer_id = g_timeout_add(2000, on_periodic_refresh, app.get());
  gtk_widget_show_all(app->window);
  gtk_main();
  if (app->refresh_timer_id != 0) {
    g_source_remove(app->refresh_timer_id);
  }
  return 0;
}
