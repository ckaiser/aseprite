// Aseprite
// Copyright (C) 2020-2025  Igara Studio S.A.
// Copyright (C) 2001-2017  David Capello
//
// This program is distributed under the terms of
// the End-User License Agreement for Aseprite.

#ifndef APP_UI_SKIN_SKIN_THEME_H_INCLUDED
#define APP_UI_SKIN_SKIN_THEME_H_INCLUDED
#pragma once

#include "app/fonts/font_info.h"
#include "app/fonts/fonts.h"
#include "app/ui/skin/skin_part.h"
#include "gfx/color.h"
#include "gfx/fwd.h"
#include "ui/cursor.h"
#include "ui/cursor_type.h"
#include "ui/manager.h"
#include "ui/scale.h"
#include "ui/theme.h"

#include "theme.xml.h"

#include <array>
#include <map>
#include <string>

namespace ui {
class Entry;
class Graphics;
} // namespace ui

namespace app { namespace skin {

class ThemeFont {
public:
  ThemeFont() : m_mnemonics(false) {}
  ThemeFont(text::FontRef font, bool mnemonics) : m_font(font), m_mnemonics(mnemonics) {}
  text::FontRef font() { return m_font; }
  bool mnemonics() const { return m_mnemonics; }

private:
  text::FontRef m_font;
  bool m_mnemonics;
};

struct PreferredScaling {
  int ui = 0;
  int screen = 0;
  void reset() { ui = screen = 0; }
};

struct SkinThemeData {
  SkinThemeData() : sheet(nullptr) { standardCursors.fill(nullptr); }

  ~SkinThemeData()
  {
    for (auto& [_, part] : parts)
      delete part;

    for (auto& [_, unscaledPart] : unscaledParts)
      delete unscaledPart;

    for (auto& [_, cursor] : cursors)
      delete cursor;

    for (auto& [_, style] : styles)
      delete style;
  }

  std::string id;
  std::string path;
  os::SurfaceRef sheet;
  os::SurfaceRef unscaledSheet;
  std::unordered_map<std::string, SkinPart*> parts;
  std::unordered_map<std::string, SkinPart*> unscaledParts;
  std::unordered_map<std::string, gfx::Color> colors;
  std::unordered_map<std::string, int> dimensions;
  std::unordered_map<std::string, ui::Cursor*> cursors;
  std::array<ui::Cursor*, ui::kCursorTypes> standardCursors;
  std::unordered_map<std::string, ui::Style*> styles;
  std::unordered_map<std::string, ThemeFont> themeFonts;
  std::unordered_map<text::Font*, text::FontRef> unscaledFonts;
  FontInfo defaultFontInfo;
  FontInfo miniFontInfo;
  text::FontRef defaultFont;
  text::FontRef miniFont;
  PreferredScaling preferredScaling;

  DISABLE_COPYING(SkinThemeData)
};

// This is the GUI theme used by Aseprite (which use images from
// data/skins directory).
class SkinTheme final : public ui::Theme,
                        public app::gen::ThemeFile<SkinTheme> {
public:
  static const char* kThemesFolderName;

  static SkinTheme* instance();
  static SkinTheme* get(const ui::Widget* widget);

  SkinTheme();
  ~SkinTheme() override;

  const std::string& path() const { return m_currentSkinData->path; }
  const PreferredScaling& preferredScaling() const { return m_currentSkinData->preferredScaling; }

  const FontInfo& getDefaultFontInfo() const { return m_currentSkinData->defaultFontInfo; }
  const FontInfo& getMiniFontInfo() const { return m_currentSkinData->miniFontInfo; }
  text::FontRef getDefaultFont() const override { return m_currentSkinData->defaultFont; }
  text::FontRef getWidgetFont(const ui::Widget* widget) const override;
  text::FontRef getMiniFont() const { return m_currentSkinData->miniFont; }
  text::FontRef getUnscaledFont(const text::FontRef& font) const;

  ui::Cursor* getStandardCursor(ui::CursorType type) override;
  void initWidget(ui::Widget* widget) override;
  void getWindowMask(ui::Widget* widget, gfx::Region& region) override;
  int getScrollbarSize() override;
  gfx::Size getCaretSize(ui::Widget* widget) override;
  TextColors getTextColors(ui::Widget* widget) override;
  ui::Style* viewBaseStyle() override { return styles.viewBase(); }

  void paintEntry(ui::PaintEvent& ev) override;
  void paintListBox(ui::PaintEvent& ev) override;
  void paintMenu(ui::PaintEvent& ev) override;
  void paintMenuItem(ui::PaintEvent& ev) override;
  void paintSlider(ui::PaintEvent& ev) override;
  void paintComboBoxEntry(ui::PaintEvent& ev) override;
  void paintTextBox(ui::PaintEvent& ev) override;
  void paintViewViewport(ui::PaintEvent& ev) override;

  SkinPartPtr getToolPart(const char* toolId) const;
  os::Surface* getToolIcon(const char* toolId) const;

  // Helper functions to draw bounds/hlines with sheet parts
  void drawRect(ui::Graphics* g,
                const gfx::Rect& rc,
                os::Surface* nw,
                os::Surface* n,
                os::Surface* ne,
                os::Surface* e,
                os::Surface* se,
                os::Surface* s,
                os::Surface* sw,
                os::Surface* w);
  void drawRect(ui::Graphics* g,
                const gfx::Rect& rc,
                const SkinPartPtr& skinPart,
                bool drawCenter = true);
  void drawRectUsingUnscaledSheet(ui::Graphics* g,
                                  const gfx::Rect& rc,
                                  const SkinPartPtr& skinPart,
                                  bool drawCenter = true);
  void drawRect2(ui::Graphics* g,
                 const gfx::Rect& rc,
                 int x_mid,
                 const SkinPartPtr& nw1,
                 const SkinPartPtr& nw2);
  void drawHline(ui::Graphics* g, const gfx::Rect& rc, SkinPart* skinPart);
  void drawVline(ui::Graphics* g, const gfx::Rect& rc, SkinPart* skinPart);
  void paintProgressBar(ui::Graphics* g, const gfx::Rect& rc, double progress);

  ui::Style* getStyleById(const std::string& id) const;
  SkinPart* getPartById(const std::string& id) const;
  SkinPart* getUnscaledPartById(const std::string& id) const;
  os::SurfaceRef getPartSheetById(const std::string& id) const;
  os::SurfaceRef getPartUnscaledSheetById(const std::string& id) const;
  ui::Cursor* getCursorById(const std::string& id) const;
  int getDimensionById(const std::string& id) const;
  gfx::Color getColorById(const std::string& id) const;
  void drawEntryCaret(ui::Graphics* g, ui::Entry* widget, int x, int y);

  PreferredScaling readPreferredScaling(const std::string& themeId) const;

protected:
  void onRegenerateTheme() override;

private:
  void loadFontData();
  void loadAll(const std::string& themeId, SkinThemeData* d);
  void loadSheet(SkinThemeData* d);
  void loadXml(SkinThemeData* d);

  gfx::Color getWidgetBgColor(ui::Widget* widget);
  void drawText(ui::Graphics* g,
                const char* t,
                gfx::Color fgColor,
                gfx::Color bgColor,
                const ui::Widget* widget,
                const gfx::Rect& rc,
                int textAlign,
                int mnemonic);
  void drawEntryText(ui::Graphics* g, ui::Entry* widget);

  std::string findThemePath(const std::string& themeId) const;

  template<typename Map, typename Key>
  const typename Map::mapped_type* findDataEntry(const Map SkinThemeData::* dataMap,
                                                 const Key& key) const
  {
    const auto& map = m_currentSkinData->*dataMap;
    if (const auto it = map.find(key); it != map.end())
      return &it->second;

    if (m_currentSkinData != m_defaultSkinData) {
      const auto& defaultMap = m_defaultSkinData->*dataMap;
      if (const auto it2 = defaultMap.find(key); it2 != defaultMap.end())
        return &it2->second;
    }

    ASSERT(false);
    return nullptr;
  }
  void clearData();

  Fonts m_fonts;

  SkinThemeData* m_defaultSkinData;
  SkinThemeData* m_currentSkinData;
};

}} // namespace app::skin

#endif
