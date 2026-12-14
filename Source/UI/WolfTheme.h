#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "WolfFontChoice.h"
#if __has_include("FaceplateData.h")
 #include "FaceplateData.h"
 #define WOLF_HAS_FACEPLATE_DATA 1
#endif

namespace WolfTheme
{

    inline juce::Colour bg         { 0xff04060c };
    inline juce::Colour bgEdge     { 0xff071320 };
    inline juce::Colour red        { 0xffe85c4f };
    inline juce::Colour redDim     { 0xff5e241e };
    inline juce::Colour blue       { 0xff3aa6dd };
    inline juce::Colour blueBright { 0xff62d2ff };
    inline juce::Colour blueDim    { 0xff1b4257 };
    inline juce::Colour teal       { 0xff3f8f8a };
    inline juce::Colour amber      { 0xffff9a3c };
    inline juce::Colour value      { 0xffeafcff };
    inline juce::Colour label      { 0xff6f96a3 };
    inline juce::Colour idle       { 0xff26333d };

    inline juce::Colour cBg     { 0xff26292e };
    inline juce::Colour cPanel  { 0xff2f333a };
    inline juce::Colour cLine   { 0xff3d434c };
    inline juce::Colour cText   { 0xffe9ecf0 };
    inline juce::Colour cLabel  { 0xff9aa3ad };
    inline juce::Colour cAccent { 0xff5b8cff };
    const juce::Colour cGreen  { 0xff57c07d };

    inline juce::Font hudFont (float height, bool bold = false, float kerning = 0.0f, bool mono = false)
    {
        return WolfFont::fontFor (height, bold, kerning, mono);
    }

    inline float capRatio (const juce::Font& f) { return WolfFont::capRatio (f); }

    inline juce::Typeface::Ptr synthFace (bool script)
    {
        static auto* held = new std::pair<juce::Typeface::Ptr, juce::Typeface::Ptr>();
        auto& body = held->first;
        auto& hand = held->second;
        auto& slot = script ? hand : body;

       #if WOLF_HAS_FACEPLATE_DATA
        if (slot == nullptr)
        {
            int sz = 0;
            if (const void* d = FaceplateData::getNamedResource (script ? "airstream_ttf"
                                                                       : "superyouth_ttf", sz))
                slot = juce::Typeface::createSystemTypefaceFor (d, (size_t) sz);
        }
       #endif
        return slot;
    }

    inline juce::Typeface::Ptr stamperFace()
    {
        static auto* held = new juce::Typeface::Ptr();
        auto& face = *held;
       #if WOLF_HAS_FACEPLATE_DATA
        if (face == nullptr)
        {
            int sz = 0;
            if (const void* d = FaceplateData::getNamedResource ("oldstamper_ttf", sz))
                face = juce::Typeface::createSystemTypefaceFor (d, (size_t) sz);
        }
       #endif
        return face;
    }

    inline juce::Font stamperFont (float height)
    {
        auto f = stamperFace();
        return f != nullptr ? juce::Font (juce::FontOptions (f).withHeight (height))
                            : hudFont (height, true, 0.04f);
    }

    inline float readableSize (float requested)
    {
        return juce::jmax (requested * 1.22f, juce::jmin (requested * 1.85f, 15.0f));
    }

    inline juce::Font synthFont (float height, bool bold = false, float kerning = 0.0f,
                                 bool script = false)
    {
        const float want = readableSize (height);

        if (! WolfFont::isDefault())
            return hudFont (height, bold, kerning);

        auto face = synthFace (script);

        if (face == nullptr)
            return hudFont (want, bold, kerning);

        static const float systemCap = capRatio (juce::Font (juce::FontOptions (
                                            juce::Font::getDefaultSansSerifFontName(), 20.0f,
                                            juce::Font::plain)));
        const float faceCap = capRatio (juce::Font (juce::FontOptions (face).withHeight (20.0f)));

        const float h = (faceCap > 0.01f ? want * (systemCap / faceCap) : want)
                          * WolfFont::scale();

        auto f = juce::Font (juce::FontOptions (face).withHeight (h))
                     .withExtraKerningFactor (kerning);

        juce::ignoreUnused (bold);
        return f;
    }

    inline void drawLogo (juce::Graphics& g, juce::Rectangle<float> r)
    {
        const float x = r.getX(), y = r.getY(), w = r.getWidth(), h = r.getHeight();

        juce::Path wp;
        wp.startNewSubPath (x,             y);
        wp.lineTo          (x + w * 0.28f, y + h);
        wp.lineTo          (x + w * 0.50f, y + h * 0.40f);
        wp.lineTo          (x + w * 0.72f, y + h);
        wp.lineTo          (x + w,         y);

        const auto sharp = [] (float width)
        {
            return juce::PathStrokeType (juce::jmax (1.2f, width),
                                         juce::PathStrokeType::mitered,
                                         juce::PathStrokeType::butt);
        };

        g.setColour (red.withAlpha (0.07f)); g.strokePath (wp, sharp (h * 0.44f));
        g.setColour (red.withAlpha (0.16f)); g.strokePath (wp, sharp (h * 0.26f));

        g.setGradientFill (juce::ColourGradient (red.brighter (0.95f), x, y,
                                                 red.withMultipliedBrightness (0.6f), x, y + h, false));
        g.strokePath (wp, sharp (h * 0.13f));

        const float nx = x + w * 0.50f, ny = y + h * 0.40f, nr = h * 0.055f;
        g.setColour (blueBright.withAlpha (0.95f));
        g.fillEllipse (nx - nr, ny - nr, nr * 2.0f, nr * 2.0f);
    }
}
