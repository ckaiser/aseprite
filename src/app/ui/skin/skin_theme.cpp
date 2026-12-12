// Aseprite
// Copyright (C) 2019-present  Igara Studio S.A.
// Copyright (C) 2001-2018  David Capello
//
// This program is distributed under the terms of
// the End-User License Agreement for Aseprite.

#ifdef HAVE_CONFIG_H
  #include "config.h"
#endif

#include "app/ui/skin/skin_theme.h"

#include "app/app.h"
#include "app/console.h"
#include "app/extensions.h"
#include "app/fonts/font_data.h"
#include "app/fonts/font_info.h"
#include "app/fonts/font_path.h"
#include "app/modules/gui.h"
#include "app/pref/preferences.h"
#include "app/resource_finder.h"
#include "app/ui/app_menuitem.h"
#include "app/ui/keyboard_shortcuts.h"
#include "app/ui/skin/skin_property.h"
#include "app/ui/skin/skin_slider_property.h"
#include "app/xml_document.h"
#include "base/fs.h"
#include "base/log.h"
#include "base/utf8_decode.h"
#include "fmt/format.h"
#include "gfx/border.h"
#include "gfx/point.h"
#include "gfx/rect.h"
#include "gfx/size.h"
#include "os/surface.h"
#include "os/system.h"
#include "text/draw_text.h"
#include "text/font.h"
#include "text/font_metrics.h"
#include "text/font_style_set.h"
#include "text/text_blob.h"
#include "ui/ui.h"

#include "tinyxml2.h"

#include <algorithm>
#include <memory>
#include <unordered_set>

#define BGCOLOR (getWidgetBgColor(widget))

namespace app { namespace skin {

using namespace gfx;
using namespace tinyxml2;
using namespace ui;

// TODO For backward compatibility, in future versions we should remove this (extensions are
// preferred)
const char* SkinTheme::kThemesFolderName = "themes";
static const char* g_cursor_names[kCursorTypes] = {
  "null",       // kNoCursor
  "normal",     // kArrowCursor
  "normal_add", // kArrowPlusCursor
  "crosshair",  // kCrosshairCursor
  "forbidden",  // kForbiddenCursor
  "hand",       // kHandCursor
  "scroll",     // kScrollCursor
  "move",       // kMoveCursor
  "size_ns",    // kSizeNSCursor
  "size_we",    // kSizeWECursor
  "size_n",     // kSizeNCursor
  "size_ne",    // kSizeNECursor
  "size_e",     // kSizeECursor
  "size_se",    // kSizeSECursor
  "size_s",     // kSizeSCursor
  "size_sw",    // kSizeSWCursor
  "size_w",     // kSizeWCursor
  "size_nw",    // kSizeNWCursor
};

static std::unique_ptr<FontData> try_to_load_system_font(const XMLElement* xmlFont)
{
  const char* systemStr = xmlFont->Attribute("system");
  if (!systemStr)
    return nullptr;

  Fonts* fonts = Fonts::instance();
  text::FontMgrRef fontMgr = fonts->fontMgr();
  const text::FontStyleSetRef set = fontMgr->matchFamily(systemStr);
  if (!set)
    return nullptr;

  text::FontStyle style;
  text::TypefaceRef typeface = set->matchStyle(style);
  if (!typeface)
    return nullptr;

  float size = 0.0f;
  if (const char* sizeStr = xmlFont->Attribute("size"))
    size = std::strtof(sizeStr, nullptr);

  text::FontRef nativeFont;
  if (size == 0.0f)
    nativeFont = fontMgr->makeFont(typeface);
  else
    nativeFont = fontMgr->makeFont(typeface, size);
  if (!nativeFont)
    return nullptr;

  nativeFont->setAntialias(bool_attr(xmlFont, "antialias", false));
  nativeFont->setHinting(bool_attr(xmlFont, "hinting", true) ? text::FontHinting::Normal :
                                                               text::FontHinting::None);

  auto font = std::make_unique<FontData>(nativeFont);
  font->setName(systemStr);
  if (size != 0.0f)
    font->setDefaultSize(size);

  return font;
}

static FontData* load_font(const XMLElement* xmlFont, const std::string& xmlFilename)
{
  Fonts* fonts = Fonts::instance();
  ASSERT(fonts);

  if (const char* fontId = xmlFont->Attribute("font")) {
    if (FontData* fontData = fonts->fontDataByName(fontId))
      return fontData;
    else {
      throw base::Exception(
        fmt::format("{}:{}: Font named '{}' not found", xmlFilename, xmlFont->GetLineNum(), fontId));
    }
  }

  const char* nameStr = xmlFont->Attribute("name"); // Optional name
  const char* typeStr = xmlFont->Attribute("type");
  const char* systemStr = xmlFont->Attribute("system");

  LOG(VERBOSE,
      "THEME: Loading font name='%s' type='%s' system='%s'\n",
      nameStr ? nameStr : "",
      typeStr ? systemStr : "",
      systemStr ? systemStr : "");

  std::string type(typeStr ? typeStr : "");
  std::string xmlDir(base::get_file_path(xmlFilename));
  std::unique_ptr<FontData> font(nullptr);

  if (type == "spritesheet") {
    const char* fileStr = xmlFont->Attribute("file");
    if (fileStr) {
      font = std::make_unique<FontData>(text::FontType::SpriteSheet);
      font->setName(nameStr ? nameStr : fileStr);
      font->setFilename(base::join_path(xmlDir, fileStr));
      if (const char* descent = xmlFont->Attribute("descent"))
        font->setDescent(std::strtof(descent, nullptr));
    }
  }
  // Loads: <font type="truetype" file="..." />
  // Or:    <font type="truetype" file_win="..." file_mac="..." file_linux="..." />
  else if (type == "truetype") {
    const char* platformFileAttrName =
#if LAF_WINDOWS
      "file_win"
#elif LAF_MACOS
      "file_mac"
#else
      "file_linux"
#endif
      ;

    const char* platformFileStr = xmlFont->Attribute(platformFileAttrName);
    const char* fileStr = xmlFont->Attribute("file");
    bool antialias = true;
    if (xmlFont->Attribute("antialias"))
      antialias = bool_attr(xmlFont, "antialias", false);

    text::FontHinting hinting = (bool_attr(xmlFont, "hinting", true) ? text::FontHinting::Normal :
                                                                       text::FontHinting::None);

    std::string fontFilename;
    if (platformFileStr)
      fontFilename = app::find_font(xmlDir, platformFileStr);
    if (fileStr && fontFilename.empty())
      fontFilename = app::find_font(xmlDir, fileStr);

    // The filename can be empty if the font was not found, anyway we
    // want to keep the font information (e.g. to use the fallback
    // information of this font).
    font = std::make_unique<FontData>(text::FontType::FreeType);
    font->setName(nameStr ? nameStr : (platformFileStr ? platformFileStr : fileStr));
    font->setFilename(fontFilename);
    font->setAntialias(antialias);
    font->setHinting(hinting);

    if (!fontFilename.empty())
      LOG(VERBOSE, "THEME: Font file '%s' found\n", fontFilename.c_str());
  }
  // Loads: <font system="..." />
  // Or:    <font>
  //          <windows system="..." />
  //          <macos system="..." />
  //          <linux system="..." />
  //        </font>
  else if (!typeStr || type == "system") {
    // Try to get the platform-specific font first
    const char* platformName =
#if LAF_WINDOWS
      "windows"
#elif LAF_MACOS
      "macos"
#else
      "linux"
#endif
      ;

    // Load platform specific font from sub elements like
    // <font>
    //   <windows system="..." />
    //   ...
    // </font>
    XMLElement* xmlPlatformFont = (XMLElement*)xmlFont->FirstChildElement(platformName);
    while (xmlPlatformFont) {
      if (auto platformFont = try_to_load_system_font(xmlPlatformFont)) {
        font = std::move(platformFont);
        break;
      }
      xmlPlatformFont = xmlPlatformFont->NextSiblingElement();
    }

    // Load the system font from
    // <font system="..." />
    if (!font && systemStr) {
      font = try_to_load_system_font(xmlFont);
    }

    if (font && nameStr)
      font->setName(nameStr);
  }
  else {
    throw base::Exception(
      fmt::format("{}:{}: Invalid font type (\"{}\")' attribute in <font /> element",
                  xmlFilename,
                  xmlFont->GetLineNum(),
                  type));
  }

  if (!font) {
    if (!typeStr && !systemStr) {
      throw base::Exception(
        fmt::format("{}:{}: Missing 'font', 'type', or 'system' attributes in <font /> element",
                    xmlFilename,
                    xmlFont->GetLineNum()));
    }

    return nullptr;
  }

  FontData* result = font.get();
  fonts->addFontData(std::move(font)); // "font" variable is invalid from now on

  // Fallback font
  const XMLElement* xmlFallback = (const XMLElement*)xmlFont->FirstChildElement("fallback");
  if (xmlFallback) {
    FontData* fallback = load_font(xmlFallback, xmlFilename);
    if (fallback) {
      int size = 10;
      const char* sizeStr = xmlFallback->Attribute("size");
      if (sizeStr)
        size = std::strtol(sizeStr, nullptr, 10);

      result->setFallback(fallback, size);
    }
  }
  return result;
}

static os::SurfaceRef slice(const os::SurfaceRef& sheet, const gfx::Rect& bounds)
{
  if (bounds.isEmpty())
    return nullptr;

  os::SurfaceRef sur = os::System::instance()->makeSubsetSurface(sheet, bounds);
  sur->setImmutable();
  return sur;
}

// static
SkinTheme* SkinTheme::instance()
{
  if (const auto* mgr = ui::Manager::getDefault())
    return SkinTheme::get(mgr);

  return nullptr;
}

// static
SkinTheme* SkinTheme::get(const ui::Widget* widget)
{
  ASSERT(widget);
  ASSERT(widget->theme());
  ASSERT(dynamic_cast<SkinTheme*>(widget->theme()));
  return static_cast<SkinTheme*>(widget->theme());
}

SkinTheme::SkinTheme() : m_fonts(m_fontMgr), m_defaultSkinData(nullptr), m_currentSkinData(nullptr)
{
}

SkinTheme::~SkinTheme()
{
  clearData();
}

void SkinTheme::onRegenerateTheme()
{
  Preferences& pref = Preferences::instance();

  clearData();

  m_defaultSkinData = new SkinThemeData();
  m_currentSkinData = m_defaultSkinData;
  loadAll(pref.theme.selected.defaultValue(), m_defaultSkinData);
  updateInternals();

  // Then we load the selected theme to redefine default theme parts.
  if (pref.theme.selected.defaultValue() != pref.theme.selected()) {
    try {
      m_currentSkinData = new SkinThemeData();
      loadAll(pref.theme.selected(), m_currentSkinData);
      updateInternals();
    }
    catch (const std::exception& e) {
      LOG("THEME: Error loading user-theme: %s\n", e.what());

      delete m_currentSkinData;
      m_currentSkinData = m_defaultSkinData;

      Console::showException(e);

      pref.theme.selected(pref.theme.selected.defaultValue());
    }
  }
}

void SkinTheme::loadFontData()
{
  LOG("THEME: Loading fonts\n");

  std::string fontsFilename("fonts/fonts.xml");

  ResourceFinder rf;
  rf.includeDataDir(fontsFilename.c_str());
  if (!rf.findFirst())
    throw base::Exception("File %s not found", fontsFilename.c_str());

  XMLDocumentRef doc = open_xml(rf.filename());
  XMLHandle handle(doc.get());

  XMLElement* xmlFont = handle.FirstChildElement("fonts").FirstChildElement("font").ToElement();
  while (xmlFont) {
    load_font(xmlFont, rf.filename());
    xmlFont = xmlFont->NextSiblingElement();
  }
}

void SkinTheme::loadAll(const std::string& themeId, SkinThemeData* d)
{
  LOG("THEME: Loading theme %s\n", themeId.c_str());

  d->id = themeId;

  if (Fonts::instance()->isEmpty())
    loadFontData();

  d->path = findThemePath(themeId);
  if (d->path.empty())
    throw base::Exception("Theme %s not found", themeId.c_str());

  loadSheet(d);
  loadXml(d);
}

void SkinTheme::loadSheet(SkinThemeData* d)
{
  os::SystemRef system = os::System::instance();

  // Load the skin sheet
  std::string sheet_filename(base::join_path(d->path, "sheet.png"));
  os::SurfaceRef newSheet;
  try {
    newSheet = os::System::instance()->loadRgbaSurface(sheet_filename.c_str());
  }
  catch (...) {
    // Ignore the error, newSheet is nullptr and we will throw our own
    // exception.
  }
  if (!newSheet)
    throw base::Exception("Error loading %s file", sheet_filename.c_str());

  // Set the unscaled and scaled version of the sprite sheet.
  d->unscaledSheet = newSheet;
  d->unscaledSheet->setImmutable();
  d->sheet = newSheet->applyScale(guiscale());
  d->sheet->setImmutable();

  // Reset sprite sheet and font of all layer styles (to avoid
  // dangling pointers to os::Surface or text::Font).
  for (auto& it : d->styles) {
    for (auto& layer : it.second->layers()) {
      layer.setIcon(nullptr);
      layer.setSpriteSheet(nullptr);
    }
    it.second->setFont(nullptr);
  }
}

void SkinTheme::loadXml(SkinThemeData* d)
{
  Fonts* fonts = Fonts::instance();
  const int scale = guiscale();

  const bool isDefaultTheme = m_defaultSkinData == d;
  std::string extendsTheme = (isDefaultTheme) ?
                               std::string() :
                               Preferences::instance().theme.selected.defaultValue();

  // Load the skin XML
  std::string xml_filename(base::join_path(d->path, "theme.xml"));

  XMLDocumentRef doc = open_xml(xml_filename);
  XMLHandle handle(doc.get());

  // Load Preferred scaling
  d->preferredScaling.reset();
  {
    XMLElement* xmlTheme = handle.FirstChildElement("theme").ToElement();
    if (xmlTheme) {
      const char* extends = xmlTheme->Attribute("extends");
      if (extends && !isDefaultTheme) {
        const std::string prevPath = d->path;
        extendsTheme = extends;
        d->path = findThemePath(extends);
        if (d->path.empty())
          throw base::Exception("Cannot extend from theme %s: not found", extends);
        loadXml(d);
        d->path = prevPath;
      }

      const char* screenScaling = xmlTheme->Attribute("screenscaling");
      const char* uiScaling = xmlTheme->Attribute("uiscaling");
      if (screenScaling)
        d->preferredScaling.screen = std::strtol(screenScaling, nullptr, 10);
      if (uiScaling)
        d->preferredScaling.ui = std::strtol(uiScaling, nullptr, 10);
    }
  }

  // Load fonts
  {
    XMLElement* xmlFont = handle.FirstChildElement("theme")
                            .FirstChildElement("fonts")
                            .FirstChildElement("font")
                            .ToElement();
    while (xmlFont) {
      const char* idStr = xmlFont->Attribute("id");
      FontData* fontData = load_font(xmlFont, xml_filename);
      if (idStr && fontData) {
        std::string id(idStr);
        LOG(VERBOSE, "THEME: Loading theme font %s\n", idStr);

        float size = 0.0f;
        if (const char* sizeStr = xmlFont->Attribute("size"))
          size = std::strtof(sizeStr, nullptr);
        if (size == 0.0f && fontData->defaultSize() != 0.0f)
          size = fontData->defaultSize();

        const char* mnemonicsStr = xmlFont->Attribute("mnemonics");
        bool mnemonics = mnemonicsStr ? (std::string(mnemonicsStr) != "off") : true;

        text::FontRef font = fontData->getFont(m_fontMgr, size * ui::guiscale());

        // No font?
        if (font == nullptr) {
          LOG(ERROR, "THEME: Error loading font for theme %s\n", idStr);
          xmlFont = xmlFont->NextSiblingElement();
          continue;
        }

        if (size == 0.0f) {
          // SpriteSheetFonts have a default preferred size.
          if (font->defaultSize() > 0.0f) {
            size = font->defaultSize();
          }
          // For some user extensions, we need to specify at least a
          // default size of 10 for TTF theme fonts.
          else {
            size = 10.0f;
          }
          font = fontData->getFont(m_fontMgr, size * ui::guiscale());
        }

        d->themeFonts[idStr] = ThemeFont(font, mnemonics);

        // Store a unscaled version for using when ui scaling is not desired (i.e. in a Canvas
        // widget with autoScaling enabled).
        d->unscaledFonts[font.get()] = fontData->getFont(m_fontMgr, size);

        if (id == "default") {
          d->defaultFont = font;
          d->defaultFontInfo = FontInfo(fontData, size);
        }
        else if (id == "mini") {
          d->miniFont = font;
          d->miniFontInfo = FontInfo(fontData, size);
        }
      }

      xmlFont = xmlFont->NextSiblingElement();
    }
  }

  // No available font to run the program
  if (!d->defaultFont) {
    if (isDefaultTheme) {
      throw base::Exception(
        fmt::format("{}: No valid default font element found (<font id=\"default\" ... />)",
                    xml_filename));
    }

    d->defaultFont = m_defaultSkinData->defaultFont;
    d->defaultFontInfo = m_defaultSkinData->defaultFontInfo;
  }
  if (!d->miniFont) {
    d->miniFont = d->defaultFont;
    d->miniFontInfo = d->defaultFontInfo;
  }

  // Overwrite theme fonts by user defined fonts.
  Preferences& pref = Preferences::instance();
  if (!pref.theme.font().empty()) {
    auto fi = base::convert_to<FontInfo>(pref.theme.font());
    if (auto f = fonts->fontFromInfo(fi)) {
      d->defaultFont = f;
      d->defaultFontInfo = fi;
    }
  }
  if (!pref.theme.miniFont().empty()) {
    auto fi = base::convert_to<FontInfo>(pref.theme.miniFont());
    if (auto f = fonts->fontFromInfo(fi)) {
      d->miniFont = f;
      d->miniFontInfo = fi;
    }
  }

  // Load dimension
  {
    XMLElement* xmlDim = handle.FirstChildElement("theme")
                           .FirstChildElement("dimensions")
                           .FirstChildElement("dim")
                           .ToElement();
    while (xmlDim) {
      std::string id = xmlDim->Attribute("id");
      uint32_t value = strtol(xmlDim->Attribute("value"), NULL, 10);

      LOG(VERBOSE, "THEME: Loading dimension %s\n", id.c_str());

      d->dimensions[id] = value;
      xmlDim = xmlDim->NextSiblingElement();
    }
  }

  // Load colors
  {
    XMLElement* xmlColor = handle.FirstChildElement("theme")
                             .FirstChildElement("colors")
                             .FirstChildElement("color")
                             .ToElement();
    while (xmlColor) {
      std::string id = xmlColor->Attribute("id");
      uint32_t value = strtol(xmlColor->Attribute("value") + 1, NULL, 16);
      gfx::Color color = gfx::rgba((value & 0xff0000) >> 16, (value & 0xff00) >> 8, (value & 0xff));

      LOG(VERBOSE, "THEME: Loading color %s\n", id.c_str());

      d->colors[id] = color;
      xmlColor = xmlColor->NextSiblingElement();
    }
  }

  // Load parts
  {
    XMLElement* xmlPart = handle.FirstChildElement("theme")
                            .FirstChildElement("parts")
                            .FirstChildElement("part")
                            .ToElement();
    while (xmlPart) {
      // Get the tool-icon rectangle
      const char* part_id = xmlPart->Attribute("id");
      int x = scale * strtol(xmlPart->Attribute("x"), nullptr, 10);
      int y = scale * strtol(xmlPart->Attribute("y"), nullptr, 10);
      int w = (xmlPart->Attribute("w") ? scale * strtol(xmlPart->Attribute("w"), nullptr, 10) : 0);
      int h = (xmlPart->Attribute("h") ? scale * strtol(xmlPart->Attribute("h"), nullptr, 10) : 0);

      LOG(VERBOSE, "THEME: Loading part %s\n", part_id);

      SkinPart* part = d->parts[part_id];
      if (!part)
        part = d->parts[part_id] = new SkinPart;

      SkinPart* unscaledPart = d->unscaledParts[part_id];
      if (!unscaledPart)
        unscaledPart = d->unscaledParts[part_id] = new SkinPart;

      if (w > 0 && h > 0) {
        part->clear();
        part->setSpriteBounds(gfx::Rect(x, y, w, h));
        part->setBitmap(0, slice(d->sheet, gfx::Rect(x, y, w, h)));
        unscaledPart->clear();
        unscaledPart->setSpriteBounds(part->spriteBounds() / scale);
        unscaledPart->setBitmap(0, slice(d->unscaledSheet, unscaledPart->spriteBounds()));
      }
      else if (xmlPart->Attribute("w1")) { // 3x3-1 part (NW, N, NE, E, SE, S, SW, W)
        int w1 = scale * strtol(xmlPart->Attribute("w1"), nullptr, 10);
        int w2 = scale * strtol(xmlPart->Attribute("w2"), nullptr, 10);
        int w3 = scale * strtol(xmlPart->Attribute("w3"), nullptr, 10);
        int h1 = scale * strtol(xmlPart->Attribute("h1"), nullptr, 10);
        int h2 = scale * strtol(xmlPart->Attribute("h2"), nullptr, 10);
        int h3 = scale * strtol(xmlPart->Attribute("h3"), nullptr, 10);

        part->setSpriteBounds(gfx::Rect(x, y, w1 + w2 + w3, h1 + h2 + h3));
        part->setSlicesBounds(gfx::Rect(w1, h1, w2, h2));

        part->setBitmap(0, slice(d->sheet, gfx::Rect(x, y, w1, h1)));                     // NW
        part->setBitmap(1, slice(d->sheet, gfx::Rect(x + w1, y, w2, h1)));                // N
        part->setBitmap(2, slice(d->sheet, gfx::Rect(x + w1 + w2, y, w3, h1)));           // N
        part->setBitmap(3, slice(d->sheet, gfx::Rect(x + w1 + w2, y + h1, w3, h2)));      // E
        part->setBitmap(4, slice(d->sheet, gfx::Rect(x + w1 + w2, y + h1 + h2, w3, h3))); // SE
        part->setBitmap(5, slice(d->sheet, gfx::Rect(x + w1, y + h1 + h2, w2, h3)));      // S
        part->setBitmap(6, slice(d->sheet, gfx::Rect(x, y + h1 + h2, w1, h3)));           // SW
        part->setBitmap(7, slice(d->sheet, gfx::Rect(x, y + h1, w1, h2)));                // W

        unscaledPart->setSpriteBounds(part->spriteBounds() / scale);
        unscaledPart->setSlicesBounds(part->slicesBounds() / scale);

        unscaledPart->setBitmap(0, slice(d->unscaledSheet, gfx::Rect(x, y, w1, h1) / scale));
        unscaledPart->setBitmap(1, slice(d->unscaledSheet, gfx::Rect(x + w1, y, w2, h1) / scale));
        unscaledPart->setBitmap(2,
                                slice(d->unscaledSheet, gfx::Rect(x + w1 + w2, y, w3, h1) / scale));
        unscaledPart->setBitmap(
          3,
          slice(d->unscaledSheet, gfx::Rect(x + w1 + w2, y + h1, w3, h2) / scale));
        unscaledPart->setBitmap(
          4,
          slice(d->unscaledSheet, gfx::Rect(x + w1 + w2, y + h1 + h2, w3, h3) / scale));
        unscaledPart->setBitmap(
          5,
          slice(d->unscaledSheet, gfx::Rect(x + w1, y + h1 + h2, w2, h3) / scale));
        unscaledPart->setBitmap(6,
                                slice(d->unscaledSheet, gfx::Rect(x, y + h1 + h2, w1, h3) / scale));
        unscaledPart->setBitmap(7, slice(d->unscaledSheet, gfx::Rect(x, y + h1, w1, h2) / scale));
      }

      // Is it a mouse cursor?
      if (std::strncmp(part_id, "cursor_", 7) == 0) {
        std::string cursorName = std::string(part_id).substr(7);
        int focusx = scale * std::strtol(xmlPart->Attribute("focusx"), NULL, 10);
        int focusy = scale * std::strtol(xmlPart->Attribute("focusy"), NULL, 10);

        LOG(VERBOSE, "THEME: Loading cursor '%s'\n", cursorName.c_str());

        auto it = d->cursors.find(cursorName);
        if (it != d->cursors.end() && it->second != nullptr) {
          delete it->second;
          it->second = nullptr;
        }

        os::SurfaceRef cursorSurface = slice(d->sheet, gfx::Rect(x, y, w, h));
        Cursor* cursor = new Cursor(cursorSurface, gfx::Point(focusx, focusy));
        d->cursors[cursorName] = cursor;

        for (int c = 0; c < kCursorTypes; ++c) {
          if (cursorName == g_cursor_names[c]) {
            d->standardCursors[c] = cursor;
            break;
          }
        }
      }

      xmlPart = xmlPart->NextSiblingElement();
    }
  }

  // Load styles
  {
    XMLElement* xmlStyle = handle.FirstChildElement("theme")
                             .FirstChildElement("styles")
                             .FirstChildElement("style")
                             .ToElement();

    // Ensures that when we don't have a style or we're extending a theme, we do a pass through
    // all the styles so their colors and other properties that change in an inherited one are set
    // properly. Ideally we'd have a preset object map of this that's been pregenerated and we can
    // just go through and pull all the relevant data.
    // TODO: Theme inheritance is not implemented yet.
    XMLDocumentRef doc2;
    if (!xmlStyle || !extendsTheme.empty()) {
      std::string defaultStyles(base::join_path(findThemePath(extendsTheme), "theme.xml"));
      doc2 = open_xml(defaultStyles);
      XMLHandle handle2 = XMLHandle(doc2.get());
      XMLElement* parentStyle = handle2.FirstChildElement("theme")
                                  .FirstChildElement("styles")
                                  .FirstChildElement("style")
                                  .ToElement();
      if (!xmlStyle || xmlStyle->GetDocument() == nullptr) {
        xmlStyle = parentStyle;
      }
      else {
        std::unordered_set<std::string> existing;
        while (xmlStyle) {
          if (const char* id = xmlStyle->Attribute("id"))
            existing.insert(id);
          xmlStyle = xmlStyle->NextSiblingElement();
        }
        XMLElement* xmlStyles =
          handle.FirstChildElement("theme").FirstChildElement("styles").ToElement();
        XMLNode* lastInserted = nullptr;
        while (parentStyle) {
          const char* id = parentStyle->Attribute("id");
          if (!id || existing.find(id) == existing.end()) {
            XMLNode* cloned = parentStyle->DeepClone(xmlStyles->GetDocument());
            lastInserted = (lastInserted ? xmlStyles->InsertAfterChild(lastInserted, cloned) :
                                           xmlStyles->InsertFirstChild(cloned));
          }

          parentStyle = parentStyle->NextSiblingElement();
        }
        xmlStyle = handle.FirstChildElement("theme")
                     .FirstChildElement("styles")
                     .FirstChildElement("style")
                     .ToElement();
      }
    }

    while (xmlStyle) {
      const char* style_id = xmlStyle->Attribute("id");
      if (!style_id) {
        throw base::Exception("<style> without 'id' attribute in '%s'\n", xml_filename.c_str());
      }

      const char* extends_id = xmlStyle->Attribute("extends");
      const ui::Style* base = nullptr;
      if (extends_id) {
        if (d->styles.find(extends_id) == d->styles.end())
          base = m_defaultSkinData->styles[extends_id];
        else
          base = d->styles[extends_id];
        ASSERT(base);
      }

      ui::Style* style = d->styles[style_id];
      if (!style) {
        d->styles[style_id] = style = new ui::Style(base);
      }
      else {
        *style = ui::Style(base);
      }
      style->setId(style_id);

      // Margin
      {
        const char* m = xmlStyle->Attribute("margin");
        const char* l = xmlStyle->Attribute("margin-left");
        const char* t = xmlStyle->Attribute("margin-top");
        const char* r = xmlStyle->Attribute("margin-right");
        const char* b = xmlStyle->Attribute("margin-bottom");
        gfx::Border margin = style->rawMargin();
        if (m || l)
          margin.left(scale * std::strtol(l ? l : m, nullptr, 10));
        if (m || t)
          margin.top(scale * std::strtol(t ? t : m, nullptr, 10));
        if (m || r)
          margin.right(scale * std::strtol(r ? r : m, nullptr, 10));
        if (m || b)
          margin.bottom(scale * std::strtol(b ? b : m, nullptr, 10));
        style->setMargin(margin);
      }

      // Border
      {
        const char* m = xmlStyle->Attribute("border");
        const char* l = xmlStyle->Attribute("border-left");
        const char* t = xmlStyle->Attribute("border-top");
        const char* r = xmlStyle->Attribute("border-right");
        const char* b = xmlStyle->Attribute("border-bottom");
        gfx::Border border = style->rawBorder();
        if (m || l)
          border.left(scale * std::strtol(l ? l : m, nullptr, 10));
        if (m || t)
          border.top(scale * std::strtol(t ? t : m, nullptr, 10));
        if (m || r)
          border.right(scale * std::strtol(r ? r : m, nullptr, 10));
        if (m || b)
          border.bottom(scale * std::strtol(b ? b : m, nullptr, 10));
        style->setBorder(border);
      }

      // Padding
      {
        const char* m = xmlStyle->Attribute("padding");
        const char* l = xmlStyle->Attribute("padding-left");
        const char* t = xmlStyle->Attribute("padding-top");
        const char* r = xmlStyle->Attribute("padding-right");
        const char* b = xmlStyle->Attribute("padding-bottom");
        gfx::Border padding = style->rawPadding();
        if (m || l)
          padding.left(scale * std::strtol(l ? l : m, nullptr, 10));
        if (m || t)
          padding.top(scale * std::strtol(t ? t : m, nullptr, 10));
        if (m || r)
          padding.right(scale * std::strtol(r ? r : m, nullptr, 10));
        if (m || b)
          padding.bottom(scale * std::strtol(b ? b : m, nullptr, 10));
        style->setPadding(padding);
      }

      // Size
      {
        const char* width = xmlStyle->Attribute("width");
        const char* height = xmlStyle->Attribute("height");
        const char* minwidth = xmlStyle->Attribute("minwidth");
        const char* minheight = xmlStyle->Attribute("minheight");
        const char* maxwidth = xmlStyle->Attribute("maxwidth");
        const char* maxheight = xmlStyle->Attribute("maxheight");
        gfx::Size minSize = style->minSize();
        gfx::Size maxSize = style->maxSize();
        if (width) {
          if (!minwidth)
            minwidth = width;
          if (!maxwidth)
            maxwidth = width;
        }
        if (height) {
          if (!minheight)
            minheight = height;
          if (!maxheight)
            maxheight = height;
        }
        if (minwidth)
          minSize.w = scale * std::strtol(minwidth, nullptr, 10);
        if (minheight)
          minSize.h = scale * std::strtol(minheight, nullptr, 10);
        if (maxwidth)
          maxSize.w = scale * std::strtol(maxwidth, nullptr, 10);
        if (maxheight)
          maxSize.h = scale * std::strtol(maxheight, nullptr, 10);
        style->setMinSize(minSize);
        style->setMaxSize(maxSize);
      }

      // Gap
      {
        const char* m = xmlStyle->Attribute("gap");
        const char* r = xmlStyle->Attribute("gap-rows");
        const char* c = xmlStyle->Attribute("gap-columns");
        gfx::Size gap = style->gap();
        if (m || c)
          gap.w = scale * std::strtol(c ? c : m, nullptr, 10);
        if (m || r)
          gap.h = scale * std::strtol(r ? r : m, nullptr, 10);
        style->setGap(gap);
      }

      // Font
      {
        const char* fontId = xmlStyle->Attribute("font");
        if (fontId) {
          // Use m_defaultFont/m_miniFont just in case the user
          // customized these fonts.
          if (std::strcmp(fontId, "default") == 0) {
            style->setFont(d->defaultFont);
            style->setMnemonics(true);
          }
          else if (std::strcmp(fontId, "mini") == 0) {
            style->setFont(d->miniFont);
            style->setMnemonics(false);
          }
          else {
            auto themeFont = d->themeFonts[fontId];
            style->setFont(themeFont.font());
            style->setMnemonics(themeFont.mnemonics());
          }
        }

        // Override mnemonics value if it is defined for this style.
        const char* mnemonicsStr = xmlStyle->Attribute("mnemonics");
        if (mnemonicsStr) {
          bool mnemonics = mnemonicsStr ? (std::string(mnemonicsStr) != "off") : true;
          style->setMnemonics(mnemonics);
        }
      }

      XMLElement* xmlLayer = xmlStyle->FirstChildElement();
      while (xmlLayer) {
        const std::string layerName = xmlLayer->Value();

        LOG(VERBOSE, "THEME: Layer %s for %s\n", layerName.c_str(), style_id);

        ui::Style::Layer layer;

        // Layer type
        if (layerName == "background") {
          layer.setType(ui::Style::Layer::Type::kBackground);
        }
        else if (layerName == "background-border") {
          layer.setType(ui::Style::Layer::Type::kBackgroundBorder);
        }
        else if (layerName == "border") {
          layer.setType(ui::Style::Layer::Type::kBorder);
        }
        else if (layerName == "icon") {
          layer.setType(ui::Style::Layer::Type::kIcon);
        }
        else if (layerName == "text") {
          layer.setType(ui::Style::Layer::Type::kText);
        }
        else if (layerName == "newlayer") {
          layer.setType(ui::Style::Layer::Type::kNewLayer);
        }

        // Parse state condition
        const char* stateValue = xmlLayer->Attribute("state");
        if (stateValue) {
          std::string state(stateValue);
          ui::Style::Layer::StyleFlags flags = ui::Style::Layer::kNoFlag;
          if (state.find("disabled") != std::string::npos)
            flags |= ui::Style::Layer::kDisabled;
          if (state.find("selected") != std::string::npos)
            flags |= ui::Style::Layer::kSelected;
          if (state.find("focus") != std::string::npos)
            flags |= ui::Style::Layer::kFocus;
          if (state.find("mouse") != std::string::npos)
            flags |= ui::Style::Layer::kMouse;
          if (state.find("capture") != std::string::npos)
            flags |= ui::Style::Layer::kCapture;
          layer.setFlags(flags);
        }

        if (xmlLayer->BoolAttribute("decorative"))
          layer.setDecorative(true);

        // Align
        const char* alignValue = xmlLayer->Attribute("align");
        if (alignValue) {
          std::string alignString(alignValue);
          WidgetAlign align = NOALIGN;
          if (alignString.find("left") != std::string::npos)
            align |= LEFT;
          if (alignString.find("center") != std::string::npos)
            align |= CENTER;
          if (alignString.find("right") != std::string::npos)
            align |= RIGHT;
          if (alignString.find("top") != std::string::npos)
            align |= TOP;
          if (alignString.find("middle") != std::string::npos)
            align |= MIDDLE;
          if (alignString.find("bottom") != std::string::npos)
            align |= BOTTOM;
          if (alignString.find("wordwrap") != std::string::npos)
            align |= WORDWRAP;
          layer.setAlign(align);
        }

        // Color
        const char* colorId = xmlLayer->Attribute("color");
        if (colorId) {
          auto it = d->colors.find(colorId);
          if (it != d->colors.end()) {
            layer.setColor(it->second);
          }
          else if (std::strcmp(colorId, "none") == 0) {
            layer.setColor(gfx::ColorNone);
          }
          else if (!isDefaultTheme) {
            auto it2 = m_defaultSkinData->colors.find(colorId);
            if (it2 != m_defaultSkinData->colors.end()) {
              layer.setColor(it2->second);
            }
            else {
              throw base::Exception("Color <%s color='%s' ...> could not be found in any theme",
                                    layerName.c_str(),
                                    colorId);
            }
          }
          else {
            throw base::Exception("Color <%s color='%s' ...> was not found in '%s'\n",
                                  layerName.c_str(),
                                  colorId,
                                  xml_filename.c_str());
          }
        }

        // Offset
        const char* x = xmlLayer->Attribute("x");
        const char* y = xmlLayer->Attribute("y");
        if (x || y) {
          gfx::Point offset(0, 0);
          if (x)
            offset.x = std::strtol(x, nullptr, 10);
          if (y)
            offset.y = std::strtol(y, nullptr, 10);
          layer.setOffset(offset * scale);
        }

        // Sprite sheet
        const char* partId = xmlLayer->Attribute("part");
        if (partId) {
          SkinPart* part = nullptr;
          os::SurfaceRef sheet = d->sheet;

          const auto& it = d->parts.find(partId);
          if (it != d->parts.end())
            part = it->second;

          if (!part && !isDefaultTheme) {
            const auto& it2 = m_defaultSkinData->parts.find(partId);
            if (it2 != m_defaultSkinData->parts.end()) {
              part = it2->second;

              // By default, we can use the new sheet so that old themes can still work as expect,
              // otherwise if the part is out of bounds (the sheet was expanded a few versions ago)
              // we use the default to avoid corrupted visuals.
              if (!part->spriteBounds().isEmpty() &&
                  !d->sheet->bounds().contains(part->spriteBounds()))
                sheet = m_defaultSkinData->sheet;
            }
          }

          if (part) {
            if (layer.type() == ui::Style::Layer::Type::kIcon)
              layer.setIcon(AddRef(part->bitmap(0)));
            else {
              layer.setSpriteSheet(sheet);
              layer.setSpriteBounds(part->spriteBounds());
              layer.setSlicesBounds(part->slicesBounds());
            }
          }
          else if (std::strcmp(partId, "none") == 0) {
            layer.setIcon(nullptr);
            layer.setSpriteSheet(nullptr);
            layer.setSpriteBounds(gfx::Rect(0, 0, 0, 0));
            layer.setSlicesBounds(gfx::Rect(0, 0, 0, 0));
          }
          else {
            throw base::Exception("Part <%s part='%s' ...> was not found in '%s'\n",
                                  layerName.c_str(),
                                  partId,
                                  xml_filename.c_str());
          }
        }

        if (layer.type() != ui::Style::Layer::Type::kNone)
          style->addLayer(layer);

        xmlLayer = xmlLayer->NextSiblingElement();
      }

      xmlStyle = xmlStyle->NextSiblingElement();
    }
  }
}

text::FontRef SkinTheme::getWidgetFont(const Widget* widget) const
{
  auto skinProperty = std::static_pointer_cast<SkinProperty>(
    widget->getProperty(SkinProperty::Name));
  if (skinProperty && skinProperty->hasMiniFont())
    return getMiniFont();
  else
    return getDefaultFont();
}

text::FontRef SkinTheme::getUnscaledFont(const text::FontRef& font) const
{
  if (const auto* fontRef = findDataEntry(&SkinThemeData::unscaledFonts, font.get()))
    return *fontRef;

  return font;
}

Cursor* SkinTheme::getStandardCursor(CursorType type)
{
  // getStandardCursor can be called before initialization
  if (!m_currentSkinData)
    return nullptr;

  if (type >= kFirstCursorType && type <= kLastCursorType) {
    Cursor* cursor = m_currentSkinData->standardCursors[type];
    if (!cursor)
      return m_defaultSkinData->standardCursors[type];
    return cursor;
  }

  return nullptr;
}

void SkinTheme::initWidget(Widget* widget)
{
#define BORDER(n)           widget->setBorder(gfx::Border(n))

#define BORDER4(L, T, R, B) widget->setBorder(gfx::Border((L), (T), (R), (B)))

  const int scale = guiscale();

  switch (widget->type()) {
    case kBoxWidget:
      widget->setStyle(styles.box());
      BORDER(0);
      widget->setChildSpacing(4 * scale);
      break;

    case kButtonWidget: widget->setStyle(styles.button()); break;

    case kCheckWidget:  widget->setStyle(styles.checkBox()); break;

    case kRadioWidget:  widget->setStyle(styles.radioButton()); break;

    case kEntryWidget:
      BORDER4(parts.sunkenNormal()->bitmapW()->width(),
              parts.sunkenNormal()->bitmapN()->height(),
              parts.sunkenNormal()->bitmapE()->width(),
              parts.sunkenNormal()->bitmapS()->height());
      widget->setChildSpacing(3 * scale);
      break;

    case kGridWidget:
      widget->setStyle(styles.grid());
      BORDER(0);
      widget->setChildSpacing(4 * scale);
      static_cast<ui::Grid*>(widget)->setGap(styles.grid()->gap());
      break;

    case kLabelWidget:     widget->setStyle(styles.label()); break;

    case kLinkLabelWidget: widget->setStyle(styles.link()); break;

    case kListBoxWidget:
      BORDER(0);
      widget->setChildSpacing(0);
      break;

    case kListItemWidget: widget->setStyle(styles.listItem()); break;

    case kComboBoxWidget: {
      ComboBox* combobox = static_cast<ComboBox*>(widget);
      Button* button = combobox->getButtonWidget();
      combobox->setChildSpacing(0);
      button->setStyle(styles.comboboxButton());
      break;
    }

    case kMenuWidget:    widget->setStyle(styles.menu()); break;

    case kMenuBarWidget: widget->setStyle(styles.menubar()); break;

    case kMenuBoxWidget: widget->setStyle(styles.menubox()); break;

    case kMenuItemWidget:
      BORDER(2 * scale);
      widget->setChildSpacing(18 * scale);
      break;

    case kSplitterWidget:
      widget->setChildSpacing(3 * scale);
      widget->setStyle(styles.splitter());
      break;

    case kSeparatorWidget:
      // Horizontal bar
      if (widget->align() & HORIZONTAL) {
        if (dynamic_cast<MenuSeparator*>(widget)) {
          widget->setStyle(styles.menuSeparator());
          BORDER(2 * scale);
        }
        else
          widget->setStyle(styles.horizontalSeparator());
      }
      // Vertical bar
      else {
        widget->setStyle(styles.verticalSeparator());
      }
      break;

    case kSliderWidget: widget->setStyle(styles.slider()); break;

    case kTextBoxWidget:
      widget->setChildSpacing(0);
      widget->setStyle(styles.textboxText());
      break;

    case kTextEditWidget: widget->setStyle(styles.textedit()); break;

    case kTreeWidget:     widget->setStyle(styles.tree()); break;

    case kViewWidget:
      widget->setChildSpacing(0);
      widget->setBgColor(colors.windowFace());
      widget->setStyle(styles.view());
      break;

    case kViewScrollbarWidget:
      widget->setStyle(styles.scrollbar());
      static_cast<ScrollBar*>(widget)->setThumbStyle(styles.scrollbarThumb());
      break;

    case kViewViewportWidget:
      BORDER(0);
      widget->setChildSpacing(0);
      break;

    case kManagerWidget: widget->setStyle(styles.desktop()); break;

    case kWindowWidget:
      if (TipWindow* window = dynamic_cast<TipWindow*>(widget)) {
        window->setStyle(styles.tooltipWindow());
        window->setArrowStyle(styles.tooltipWindowArrow());
        window->textBox()->setStyle(styles.tooltipText());
      }
      else if (dynamic_cast<TransparentPopupWindow*>(widget)) {
        widget->setStyle(styles.transparentPopupWindow());
      }
      else if (dynamic_cast<PopupWindow*>(widget)) {
        widget->setStyle(styles.popupWindow());
      }
      else if (static_cast<Window*>(widget)->isDesktop()) {
        widget->setStyle(styles.desktop());
      }
      else {
        if (widget->hasText()) {
          widget->setStyle(styles.windowWithTitle());
        }
        else {
          widget->setStyle(styles.windowWithoutTitle());
        }
      }
      break;

    case kWindowTitleLabelWidget:  widget->setStyle(styles.windowTitleLabel()); break;

    case kWindowCloseButtonWidget: widget->setStyle(styles.windowCloseButton()); break;

    default:                       break;
  }
}

void SkinTheme::getWindowMask(Widget* widget, Region& region)
{
  region = widget->bounds();
}

int SkinTheme::getScrollbarSize()
{
  return dimensions.scrollbarSize();
}

gfx::Size SkinTheme::getCaretSize(Widget* widget)
{
  int caretHeight;
  if (widget->type() == kTextEditWidget) {
    // We cannot use the height of the widget text, because it
    // includes the line height of every single line in the widget.
    caretHeight = widget->font()->lineHeight();
  }
  else {
    caretHeight = widget->textHeight();
  }

  if (widget->font()->type() == text::FontType::FreeType)
    return gfx::Size(2 * guiscale(), caretHeight);
  else
    return gfx::Size(2 * guiscale(), caretHeight + 2 * guiscale());
}

Theme::TextColors SkinTheme::getTextColors(Widget* widget)
{
  Theme::TextColors c;

  // Default colors
  c.text = Paint(colors.textboxText());
  c.background = Paint(colors.textboxFace());
  c.selectedText = Paint(colors.selectedText());
  c.selectedBackground = Paint(colors.selected());
  c.disabledBackground = Paint(colors.face());
  c.disabledText = Paint(colors.disabled());
  c.placeholderText = Paint(colors.entrySuffix());

  // Try to get colors from the widget style
  if (ui::Style* style = widget->style()) {
    for (auto& layer : style->layers()) {
      switch (layer.type()) {
        case ui::Style::Layer::Type::kBackground:
          if (layer.flags() & ui::Style::Layer::kDisabled)
            c.disabledBackground.color(layer.color());
          else if (layer.flags() & ui::Style::Layer::kSelected)
            c.selectedBackground.color(layer.color());
          else
            c.background.color(layer.color());
          break;
        case ui::Style::Layer::Type::kText:
          if (layer.flags() & ui::Style::Layer::kDisabled)
            c.disabledText.color(layer.color());
          else if (layer.flags() & ui::Style::Layer::kSelected)
            c.selectedText.color(layer.color());
          else
            c.text.color(layer.color());
          break;
      }
    }
  }

  return c;
}

void SkinTheme::paintEntry(PaintEvent& ev)
{
  Graphics* g = ev.graphics();
  Entry* widget = static_cast<Entry*>(ev.getSource());
  gfx::Rect bounds = widget->clientBounds();

  // Outside borders
  const gfx::Color borders = BGCOLOR;
  if (!is_transparent(borders))
    g->fillRect(borders, bounds);

  bool isMiniLook = false;
  auto skinPropery = std::static_pointer_cast<SkinProperty>(
    widget->getProperty(SkinProperty::Name));
  if (skinPropery)
    isMiniLook = (skinPropery->getLook() == MiniLook);

  // Inside background
  gfx::Color bg;
  if (widget->isReadOnly())
    bg = colors.windowFace();
  else
    bg = gfx::ColorNone;

  drawRect(g,
           bounds,
           (widget->hasFocus() ? (isMiniLook ? parts.sunkenMiniFocused() : parts.sunkenFocused()) :
                                 (isMiniLook ? parts.sunkenMiniNormal() : parts.sunkenNormal())),
           is_transparent(bg)); // Paint center if there is no special background color

  drawEntryText(g, widget);
}

namespace {

class DrawEntryTextDelegate : public text::DrawTextDelegate {
public:
  DrawEntryTextDelegate(Entry* widget, Graphics* graphics, const gfx::Point& pos, const int h)
    : m_widget(widget)
    , m_graphics(graphics)
    , m_caretDrawn(false)
    , m_lastX(pos.x)
    , m_y(pos.y)
    , m_h(h)
  {
    m_widget->getEntryThemeInfo(&m_index, &m_caret, &m_state, &m_range);
    m_suffixIndex = m_widget->text().size();
  }

  int index() const { return m_index; }
  bool caretDrawn() const { return m_caretDrawn; }
  const gfx::Rect& textBounds() const { return m_textBounds; }

  void preProcessChar(const int index,
                      const base::codepoint_t codepoint,
                      gfx::Color& fg,
                      gfx::Color& bg,
                      const gfx::Rect& charBounds) override
  {
    auto theme = SkinTheme::get(m_widget);

    // Normal text
    auto& colors = theme->colors;
    bg = ColorNone;
    fg = colors.text();

    // Suffix text
    if (m_index >= m_suffixIndex) {
      fg = colors.entrySuffix();
    }

    // Selected
    if ((m_index >= m_range.from) && (m_index < m_range.to)) {
      if (m_widget->hasFocus())
        bg = colors.selected();
      else
        bg = colors.disabled();
      fg = colors.selectedText();
    }

    // Disabled
    if (!m_widget->isEnabled() && fg != colors.selectedText()) {
      fg = colors.disabled();
    }

    m_bg = bg;
  }

  bool preDrawChar(const gfx::Rect& charBounds) override
  {
    m_textBounds |= charBounds;
    m_charStartX = charBounds.x;

    if (charBounds.x2() < m_widget->clientBounds().x2()) {
      if (m_bg != ColorNone) {
        // Fill the background here, accounts for regions with TTF fonts where the char is smaller
        // than the text bounds [m_y,m_y+m_h)
        m_graphics->fillRect(m_bg, gfx::Rect(m_lastX, m_y, charBounds.x2() - m_lastX, m_h));
      }
      m_lastX = charBounds.x2();
      return true;
    }
    return false;
  }

  void postDrawChar(const gfx::Rect& charBounds) override
  {
    // Caret
    if (m_state && m_index == m_caret && m_widget->hasFocus()) {
      auto theme = SkinTheme::get(m_widget);
      theme->drawEntryCaret(m_graphics, m_widget, m_charStartX, m_y);
      m_caretDrawn = true;
    }

    ++m_index;
  }

private:
  Entry* m_widget;
  Graphics* m_graphics;
  int m_index;
  int m_caret;
  int m_state;
  Entry::Range m_range;
  gfx::Rect m_textBounds;
  bool m_caretDrawn;
  gfx::Color m_bg;
  int m_lastX; // Last position used to fill the background
  int m_y, m_h;
  int m_charStartX = 0;
  int m_suffixIndex;
};

} // anonymous namespace

void SkinTheme::drawEntryText(ui::Graphics* g, ui::Entry* widget)
{
  gfx::Rect bounds = widget->getEntryTextBounds();
  DrawEntryTextDelegate delegate(widget, g, bounds.origin(), widget->textHeight());
  int scroll = delegate.index();

  const std::string& fullText = widget->text() + widget->getSuffix();

  // Full text to paint: widget text + suffix or placeholder
  const std::string& paintText = (fullText.empty() && !widget->isReadOnly()) ?
                                   widget->placeholder() :
                                   fullText;
  if (!paintText.empty()) {
    base::utf8_decode dec(paintText);
    auto pos = dec.pos();
    for (int i = 0; i < scroll && dec.next(); ++i)
      pos = dec.pos();

    IntersectClip clip(g, bounds);
    if (clip) {
      int baselineAdjustment = widget->textBaseline();
      if (auto blob = widget->textBlob()) {
        baselineAdjustment -= blob->baseline();
      }
      else {
        text::FontMetrics metrics;
        widget->font()->metrics(&metrics);
        baselineAdjustment += metrics.ascent;
      }

      g->drawTextWithDelegate(std::string(pos, paintText.end()), // TODO use a string_view()
                              fullText.empty() ? colors.entrySuffix() : colors.text(),
                              ColorNone,
                              gfx::Point(bounds.x, baselineAdjustment),
                              &delegate);
    }
  }

  // Draw caret at the end of the text
  if (!delegate.caretDrawn()) {
    bounds.x += delegate.textBounds().w;

    gfx::Rect charBounds(bounds.x, bounds.y, 0, widget->textHeight());
    delegate.preDrawChar(charBounds);
    delegate.postDrawChar(charBounds);
  }
}

void SkinTheme::paintListBox(PaintEvent& ev)
{
  Graphics* g = ev.graphics();

  g->fillRect(colors.background(), g->localClipBounds());
}

void SkinTheme::paintMenu(PaintEvent& ev)
{
  Widget* widget = static_cast<Widget*>(ev.getSource());
  Graphics* g = ev.graphics();

  g->fillRect(BGCOLOR, g->localClipBounds());
}

void SkinTheme::paintMenuItem(ui::PaintEvent& ev)
{
  int scale = guiscale();
  Graphics* g = ev.graphics();
  MenuItem* widget = static_cast<MenuItem*>(ev.getSource());
  gfx::Rect bounds = widget->clientBounds();
  gfx::Color fg, bg;
  int c, bar;

  // TODO ASSERT?
  if (!widget->parent()->parent())
    return;

  bar = (widget->parent()->parent()->type() == kMenuBarWidget);

  // Colors
  if (!widget->isEnabled()) {
    fg = ColorNone;
    bg = colors.menuitemNormalFace();
  }
  else {
    if (widget->isHighlighted()) {
      fg = colors.menuitemHighlightText();
      bg = colors.menuitemHighlightFace();
    }
    else if (widget->hasMouse()) {
      fg = colors.menuitemHotText();
      bg = colors.menuitemHotFace();
    }
    else {
      fg = colors.menuitemNormalText();
      bg = colors.menuitemNormalFace();
    }
  }

  // Background
  g->fillRect(bg, bounds);

  // Draw an indicator for selected items
  if (widget->isSelected()) {
    os::Surface* icon = (widget->isEnabled() ? parts.checkSelected()->bitmap(0) :
                                               parts.checkDisabled()->bitmap(0));

    int x = bounds.x + 4 * scale - icon->width() / 2;
    int y = bounds.y + bounds.h / 2 - icon->height() / 2;
    g->drawRgbaSurface(icon, x, y);
  }

  // Text
  if (bar)
    widget->setAlign(CENTER | MIDDLE);
  else
    widget->setAlign(LEFT | MIDDLE);

  Rect pos = bounds;
  if (!bar)
    pos.offset(widget->childSpacing() / 2, 0);
  drawText(g, nullptr, fg, ColorNone, widget, pos, widget->align(), widget->mnemonic());

  // For menu-box
  if (!bar) {
    // Draw the arrown (to indicate which this menu has a sub-menu)
    if (widget->getSubmenu()) {
      // Enabled
      if (widget->isEnabled()) {
        for (c = 0; c < 3 * scale; c++)
          g->drawVLine(fg, bounds.x2() - 3 * scale - c, bounds.y + bounds.h / 2 - c, 2 * c + 1);
      }
      // Disabled
      else {
        for (c = 0; c < 3 * scale; c++)
          g->drawVLine(colors.background(),
                       bounds.x2() - 3 * scale - c + 1,
                       bounds.y + bounds.h / 2 - c + 1,
                       2 * c + 1);

        for (c = 0; c < 3 * scale; c++)
          g->drawVLine(colors.disabled(),
                       bounds.x2() - 3 * scale - c,
                       bounds.y + bounds.h / 2 - c,
                       2 * c + 1);
      }
    }
    // Draw the keyboard shortcut
    else if (AppMenuItem* appMenuItem = dynamic_cast<AppMenuItem*>(widget)) {
      if (appMenuItem->key() && !appMenuItem->key()->shortcuts().empty()) {
        WidgetAlign old_align = appMenuItem->align();

        pos = bounds;
        pos.w -= widget->childSpacing() / 4;

        std::string buf = appMenuItem->key()->shortcuts().front().toString();

        widget->setAlign(RIGHT | MIDDLE);
        drawText(g, buf.c_str(), fg, ColorNone, widget, pos, widget->align(), 0);
        widget->setAlign(old_align);
      }
    }
  }
}

void SkinTheme::paintSlider(PaintEvent& ev)
{
  Graphics* g = ev.graphics();
  Slider* widget = static_cast<Slider*>(ev.getSource());
  const Rect bounds = widget->clientBounds();
  int min, max, value;

  // Outside borders
  gfx::Color bgcolor = widget->bgColor();
  if (!is_transparent(bgcolor))
    g->fillRect(bgcolor, bounds);

  widget->getSliderThemeInfo(&min, &max, &value);

  Rect rc = bounds;
  rc.shrink(widget->border());
  int x;
  if (min != max)
    x = rc.x + rc.w * (value - min) / (max - min);
  else
    x = rc.x;

  rc = bounds;

  // The mini-look is used for sliders with tiny borders.
  bool isMiniLook = false;

  // The BG painter is used for sliders without a number-indicator and
  // customized background (e.g. RGB sliders)
  ISliderBgPainter* bgPainter = NULL;

  const auto skinPropery = std::static_pointer_cast<SkinProperty>(
    widget->getProperty(SkinProperty::Name));
  if (skinPropery)
    isMiniLook = (skinPropery->getLook() == MiniLook);

  const auto skinSliderPropery = std::static_pointer_cast<SkinSliderProperty>(
    widget->getProperty(SkinSliderProperty::Name));
  if (skinSliderPropery)
    bgPainter = skinSliderPropery->getBgPainter();

  // Draw customized background
  if (bgPainter) {
    SkinPartPtr nw = parts.miniSliderEmpty();
    os::Surface* thumb = (widget->hasFocus() ? parts.miniSliderThumbFocused()->bitmap(0) :
                                               parts.miniSliderThumb()->bitmap(0));

    // Draw background
    g->fillRect(BGCOLOR, rc);

    // Draw thumb
    int thumb_y = rc.y;
    if (rc.h > thumb->height() * 3)
      rc.shrink(Border(0, thumb->height(), 0, 0));

    // Draw borders
    if (rc.h > 4 * guiscale()) {
      rc.shrink(Border(3, 0, 3, 1) * guiscale());
      drawRect(g, rc, nw);
    }

    // Draw background (using the customized ISliderBgPainter implementation)
    rc.shrink(Border(1, 1, 1, 2) * guiscale());
    if (!rc.isEmpty())
      bgPainter->paint(widget, g, rc);

    g->drawRgbaSurface(thumb, x - thumb->width() / 2, thumb_y);
  }
  else {
    // Draw borders
    SkinPartPtr full_part;
    SkinPartPtr empty_part;

    if (isMiniLook) {
      full_part = (widget->hasMouse() ? parts.miniSliderFullFocused() : parts.miniSliderFull());
      empty_part = (widget->hasMouse() ? parts.miniSliderEmptyFocused() : parts.miniSliderEmpty());
    }
    else {
      full_part = (widget->hasFocus() ? parts.sliderFullFocused() : parts.sliderFull());
      empty_part = (widget->hasFocus() ? parts.sliderEmptyFocused() : parts.sliderEmpty());
    }

    if (value == min)
      drawRect(g, rc, empty_part);
    else if (value == max)
      drawRect(g, rc, full_part);
    else
      drawRect2(g, rc, x, full_part, empty_part);

    // Draw text
    std::string old_text = widget->text();
    widget->setTextQuiet(widget->convertValueToText(value));

    gfx::Rect textrc;
    int textAlign;
    calcTextInfo(widget, widget->style(), bounds, textrc, textAlign);

    {
      IntersectClip clip(g, Rect(rc.x, rc.y, x - rc.x + 1, rc.h));
      if (clip) {
        drawText(g,
                 nullptr,
                 colors.sliderFullText(),
                 ColorNone,
                 widget,
                 textrc,
                 textAlign,
                 widget->mnemonic());
      }
    }

    {
      IntersectClip clip(g, Rect(x + 1, rc.y, rc.w - (x - rc.x + 1), rc.h));
      if (clip) {
        drawText(g,
                 nullptr,
                 colors.sliderEmptyText(),
                 ColorNone,
                 widget,
                 textrc,
                 textAlign,
                 widget->mnemonic());
      }
    }

    widget->setTextQuiet(old_text.c_str());
  }
}

void SkinTheme::paintComboBoxEntry(ui::PaintEvent& ev)
{
  Graphics* g = ev.graphics();
  Entry* widget = static_cast<Entry*>(ev.getSource());
  gfx::Rect bounds = widget->clientBounds();
  ui::Style* style = styles.combobox();

  paintWidget(g, widget, style, bounds);
  drawEntryText(g, widget);
}

void SkinTheme::paintTextBox(ui::PaintEvent& ev)
{
  Graphics* g = ev.graphics();
  Widget* widget = static_cast<Widget*>(ev.getSource());

  Theme::paintTextBoxWithStyle(g, widget);
}

void SkinTheme::paintViewViewport(PaintEvent& ev)
{
  Viewport* widget = static_cast<Viewport*>(ev.getSource());
  Graphics* g = ev.graphics();
  gfx::Color bg = BGCOLOR;

  if (!is_transparent(bg))
    g->fillRect(bg, widget->clientBounds());
}

gfx::Color SkinTheme::getWidgetBgColor(Widget* widget)
{
  gfx::Color c = widget->bgColor();
  bool decorative = widget->isDecorative();

  if (!is_transparent(c) || widget->type() == kWindowWidget)
    return (widget->isTransparent() ? gfx::ColorNone : c);
  else if (decorative)
    return colors.selected();
  else
    return colors.face();
}

void SkinTheme::drawText(Graphics* g,
                         const char* t,
                         const gfx::Color fgColor,
                         const gfx::Color bgColor,
                         const Widget* widget,
                         const Rect& rc,
                         const int textAlign,
                         const int mnemonic)
{
  if (t || widget->hasText()) {
    Rect textrc;

    g->setFont(widget->font());

    if (!t) {
      t = widget->text().c_str();
      textrc.setSize(widget->textSize());
    }
    else {
      textrc.setSize(g->measureText(t));
    }

    // Horizontally text alignment

    if (textAlign & RIGHT)
      textrc.x = rc.x + rc.w - textrc.w - 1;
    else if (textAlign & CENTER)
      textrc.x = rc.center().x - textrc.w / 2;
    else
      textrc.x = rc.x;

    // Vertically text alignment

    if (textAlign & BOTTOM)
      textrc.y = rc.y + rc.h - textrc.h - 1;
    else if (textAlign & MIDDLE)
      textrc.y = rc.center().y - textrc.h / 2;
    else
      textrc.y = rc.y;

    // Background
    if (!is_transparent(bgColor)) {
      if (!widget->isEnabled())
        g->fillRect(bgColor, Rect(textrc).inflate(guiscale(), guiscale()));
      else
        g->fillRect(bgColor, textrc);
    }

    // Text
    Rect textWrap = textrc
                      .createIntersection(
                        // TODO add ui::Widget::getPadding() property
                        // Rect(widget->clientBounds()).shrink(widget->border()));
                        widget->clientBounds())
                      .inflate(0, 1 * guiscale());

    IntersectClip clip(g, textWrap);
    if (clip) {
      if (!widget->isEnabled()) {
        // Draw white part
        g->drawUIText(t,
                      colors.background(),
                      gfx::ColorNone,
                      textrc.origin() + Point(guiscale(), guiscale()),
                      mnemonic);
      }

      g->drawUIText(t,
                    (!widget->isEnabled() ? colors.disabled() :
                                            (gfx::geta(fgColor) > 0 ? fgColor : colors.text())),
                    bgColor,
                    textrc.origin(),
                    mnemonic);
    }
  }
}

void SkinTheme::drawEntryCaret(ui::Graphics* g, Entry* widget, int x, int y)
{
  gfx::Color color = widget->isEnabled() ? colors.text() : colors.disabled();
  int textHeight = widget->textHeight();
  gfx::Size caretSize = getCaretSize(widget);

  for (int u = x; u < x + caretSize.w; ++u)
    g->drawVLine(color, u, y + textHeight / 2 - caretSize.h / 2, caretSize.h);
}

PreferredScaling SkinTheme::readPreferredScaling(const std::string& themeId) const
{
  std::string xml_filename(base::join_path(findThemePath(themeId), "theme.xml"));

  XMLDocumentRef doc = open_xml(xml_filename);
  XMLHandle handle(doc.get());

  PreferredScaling result;
  {
    XMLElement* xmlTheme = handle.FirstChildElement("theme").ToElement();
    if (xmlTheme) {
      const char* screenScaling = xmlTheme->Attribute("screenscaling");
      const char* uiScaling = xmlTheme->Attribute("uiscaling");
      if (screenScaling)
        result.screen = std::strtol(screenScaling, nullptr, 10);
      if (uiScaling)
        result.ui = std::strtol(uiScaling, nullptr, 10);
    }
  }

  return result;
}

SkinPartPtr SkinTheme::getToolPart(const char* toolId) const
{
  return SkinPartPtr(std::string("tool_") + toolId);
}

os::Surface* SkinTheme::getToolIcon(const char* toolId) const
{
  SkinPartPtr part = getToolPart(toolId);
  if (part)
    return part->bitmap(0);
  else
    return nullptr;
}

void SkinTheme::drawRect(Graphics* g,
                         const Rect& rc,
                         os::Surface* nw,
                         os::Surface* n,
                         os::Surface* ne,
                         os::Surface* e,
                         os::Surface* se,
                         os::Surface* s,
                         os::Surface* sw,
                         os::Surface* w)
{
  int x, y;

  // Top

  g->drawRgbaSurface(nw, rc.x, rc.y);
  {
    IntersectClip clip(g, Rect(rc.x + nw->width(), rc.y, rc.w - nw->width() - ne->width(), rc.h));
    if (clip) {
      for (x = rc.x + nw->width(); x < rc.x + rc.w - ne->width(); x += n->width()) {
        g->drawRgbaSurface(n, x, rc.y);
      }
    }
  }

  g->drawRgbaSurface(ne, rc.x + rc.w - ne->width(), rc.y);

  // Bottom

  g->drawRgbaSurface(sw, rc.x, rc.y + rc.h - sw->height());
  {
    IntersectClip clip(g, Rect(rc.x + sw->width(), rc.y, rc.w - sw->width() - se->width(), rc.h));
    if (clip) {
      for (x = rc.x + sw->width(); x < rc.x + rc.w - se->width(); x += s->width()) {
        g->drawRgbaSurface(s, x, rc.y + rc.h - s->height());
      }
    }
  }

  g->drawRgbaSurface(se, rc.x + rc.w - se->width(), rc.y + rc.h - se->height());
  {
    IntersectClip clip(g,
                       Rect(rc.x, rc.y + nw->height(), rc.w, rc.h - nw->height() - sw->height()));
    if (clip) {
      // Left
      for (y = rc.y + nw->height(); y < rc.y + rc.h - sw->height(); y += w->height()) {
        g->drawRgbaSurface(w, rc.x, y);
      }

      // Right
      for (y = rc.y + ne->height(); y < rc.y + rc.h - se->height(); y += e->height()) {
        g->drawRgbaSurface(e, rc.x + rc.w - e->width(), y);
      }
    }
  }
}

void SkinTheme::drawRect(ui::Graphics* g,
                         const gfx::Rect& rc,
                         const SkinPartPtr& skinPart,
                         const bool drawCenter)
{
  Theme::drawSlices(g,
                    skinPart.sheet().get(),
                    rc,
                    skinPart->spriteBounds(),
                    skinPart->slicesBounds(),
                    gfx::ColorNone,
                    drawCenter);
}

void SkinTheme::drawRectUsingUnscaledSheet(ui::Graphics* g,
                                           const gfx::Rect& rc,
                                           const SkinPartPtr& skinPart,
                                           const bool drawCenter)
{
  SkinPart* unscaled = skinPart.getUnscaled();
  Theme::drawSlices(g,
                    skinPart.unscaledSheet().get(),
                    rc,
                    unscaled->spriteBounds(),
                    unscaled->slicesBounds(),
                    gfx::ColorNone,
                    drawCenter);
}

void SkinTheme::drawRect2(Graphics* g,
                          const Rect& rc,
                          int x_mid,
                          const SkinPartPtr& nw1,
                          const SkinPartPtr& nw2)
{
  Rect rc2(rc.x, rc.y, x_mid - rc.x + 1, rc.h);
  {
    IntersectClip clip(g, rc2);
    if (clip)
      drawRect(g, rc, nw1);
  }

  rc2.x += rc2.w;
  rc2.w = rc.w - rc2.w;

  IntersectClip clip(g, rc2);
  if (clip)
    drawRect(g, rc, nw2);
}

void SkinTheme::drawHline(ui::Graphics* g, const gfx::Rect& rc, SkinPart* part)
{
  int x;

  for (x = rc.x; x < rc.x2() - part->size().w; x += part->size().w) {
    g->drawRgbaSurface(part->bitmap(0), x, rc.y);
  }

  if (x < rc.x2()) {
    Rect rc2(x, rc.y, rc.w - (x - rc.x), part->size().h);
    IntersectClip clip(g, rc2);
    if (clip)
      g->drawRgbaSurface(part->bitmap(0), x, rc.y);
  }
}

void SkinTheme::drawVline(ui::Graphics* g, const gfx::Rect& rc, SkinPart* part)
{
  int y;

  for (y = rc.y; y < rc.y2() - part->size().h; y += part->size().h) {
    g->drawRgbaSurface(part->bitmap(0), rc.x, y);
  }

  if (y < rc.y2()) {
    Rect rc2(rc.x, y, part->size().w, rc.h - (y - rc.y));
    IntersectClip clip(g, rc2);
    if (clip)
      g->drawRgbaSurface(part->bitmap(0), rc.x, y);
  }
}

void SkinTheme::paintProgressBar(ui::Graphics* g, const gfx::Rect& rc0, double progress)
{
  gfx::Color border = colors.text();
  border = gfx::rgba(gfx::getr(border), gfx::getg(border), gfx::getb(border), 64);
  g->drawRect(border, rc0);

  gfx::Rect rc = rc0;
  rc.shrink(1);

  int u = (int)((double)rc.w * progress);
  u = std::clamp(u, 0, rc.w);

  if (u > 0)
    g->fillRect(colors.selected(), gfx::Rect(rc.x, rc.y, u, rc.h));

  if (1 + u < rc.w)
    g->fillRect(colors.background(), gfx::Rect(rc.x + u, rc.y, rc.w - u, rc.h));
}

// TODO: Having direct access to Style could be bug-prone because they're ephemeral, since now we're
// destroying them instead of keeping them in-place like before. This can work ok with proper usage
// but we could have a version of SkinPartPtr for Styles as well.
ui::Style* SkinTheme::getStyleById(const std::string& id) const
{
  if (const auto* style = findDataEntry(&SkinThemeData::styles, id))
    return *style;

  return EmptyStyle();
}

SkinPart* SkinTheme::getPartById(const std::string& id) const
{
  if (const auto* part = findDataEntry(&SkinThemeData::parts, id))
    return *part;

  return nullptr;
}

SkinPart* SkinTheme::getUnscaledPartById(const std::string& id) const
{
  if (const auto* unscaledPart = findDataEntry(&SkinThemeData::unscaledParts, id))
    return *unscaledPart;

  return nullptr;
}

os::SurfaceRef SkinTheme::getPartSheetById(const std::string& id) const
{
  if (const auto& it = m_currentSkinData->parts.find(id); it != m_currentSkinData->parts.end())
    return m_currentSkinData->sheet;

  if (m_currentSkinData != m_defaultSkinData) {
    if (const auto& it2 = m_defaultSkinData->parts.find(id); it2 != m_defaultSkinData->parts.end())
      return m_defaultSkinData->sheet;
  }

  return os::SurfaceRef();
}

os::SurfaceRef SkinTheme::getPartUnscaledSheetById(const std::string& id) const
{
  if (const auto& it = m_currentSkinData->unscaledParts.find(id);
      it != m_currentSkinData->unscaledParts.end())
    return m_currentSkinData->unscaledSheet;

  if (m_currentSkinData != m_defaultSkinData) {
    if (const auto& it2 = m_defaultSkinData->unscaledParts.find(id);
        it2 != m_defaultSkinData->unscaledParts.end())
      return m_defaultSkinData->unscaledSheet;
  }

  return os::SurfaceRef();
}

ui::Cursor* SkinTheme::getCursorById(const std::string& id) const
{
  if (const auto* cursor = findDataEntry(&SkinThemeData::cursors, id))
    return *cursor;

  return nullptr;
}

int SkinTheme::getDimensionById(const std::string& id) const
{
  if (const auto* dimension = findDataEntry(&SkinThemeData::dimensions, id))
    return *dimension * ui::guiscale();

  return 0;
}

gfx::Color SkinTheme::getColorById(const std::string& id) const
{
  if (const auto* color = findDataEntry(&SkinThemeData::colors, id))
    return *color;

  return gfx::ColorNone;
}

std::string SkinTheme::findThemePath(const std::string& themeId) const
{
  // First we try to find the theme on an extensions
  std::string path = App::instance()->extensions().themePath(themeId);
  if (path.empty()) {
    // Then we try a theme in the old themes/ folder
    path = base::join_path(SkinTheme::kThemesFolderName, themeId);
    path = base::join_path(path, "theme.xml");

    ResourceFinder rf;
    rf.includeDataDir(path);
    if (!rf.findFirst())
      return std::string();

    path = base::get_file_path(rf.filename());
  }
  return base::normalize_path(path);
}

void SkinTheme::clearData()
{
  if (m_currentSkinData == m_defaultSkinData)
    m_currentSkinData = nullptr;

  delete m_defaultSkinData;
  delete m_currentSkinData;

  m_defaultSkinData = nullptr;
  m_currentSkinData = nullptr;
}

}} // namespace app::skin
