#pragma once
#include <juce_gui_basics/juce_gui_basics.h>

namespace WolfFont
{
    constexpr float minScale = 0.90f;
    constexpr float maxScale = 1.10f;

    inline const char* defaultLabel() noexcept { return "Wolf (built in)"; }

    inline const char* shippedFamily() noexcept { return "Pro Racing"; }

    inline juce::String& nameRef()
    {
        static juce::String n { shippedFamily() };
        return n;
    }
    inline float&        scaleRef() { static float s = 1.0f; return s; }

    inline juce::String chosen()  { return nameRef(); }
    inline bool         isDefault() { return nameRef().isEmpty(); }
    inline float        scale()   { return scaleRef(); }

    inline float capRatio (const juce::Font& f)
    {
        const float h = f.getHeight();
        const float a = f.getAscent();
        return (h > 0.0f && a > 0.0f) ? a / h : 0.7f;
    }

    struct FitBox
    {
        const char* text;
        float points;
        float width;
        float kerning;
    };

    inline const std::vector<FitBox>& fitBoxes()
    {
        static const std::vector<FitBox> boxes {
            { "KEY / BPM", 11.5f, 110.0f, 0.20f },
            { "CHORDS",    11.5f,  96.0f, 0.20f },
            { "VOCALS",    11.5f,  96.0f, 0.20f },
            { "LYRICS",    11.5f,  92.0f, 0.20f },
            { "SYNTH",     11.5f,  86.0f, 0.20f },
            { "FX",        11.5f,  66.0f, 0.20f },

            { "A# MIN?",    9.0f,  46.0f, 0.0f },
            { "1000s",      9.0f,  34.0f, 0.0f },
            { "999d",       9.0f,  26.0f, 0.0f },
            { "180",        9.0f,  26.0f, 0.0f },
        };
        return boxes;
    }

    inline float systemCapRatio()
    {
        static const float r = capRatio (juce::Font (juce::FontOptions (
                                   juce::Font::getDefaultSansSerifFontName(),
                                   20.0f, juce::Font::plain)));
        return r;
    }

    inline const juce::StringArray& allFamilies()
    {
        static juce::StringArray* names = []
        {
            auto* n = new juce::StringArray (juce::Font::findAllTypefaceNames());
            n->removeEmptyStrings();
            n->sortNatural();
            return n;
        }();

        return *names;
    }

    inline void primeCache()
    {
        static const bool once = []
        {
            juce::Typeface::setTypefaceCacheSize (128);
            return true;
        }();
        juce::ignoreUnused (once);
    }

    inline float correctedHeight (float wanted, const juce::String& family)
    {
        const float scaled = wanted * scaleRef();

        if (family.isEmpty())
            return scaled;

        static std::map<juce::String, float>* ratios = new std::map<juce::String, float>();

        auto it = ratios->find (family);

        if (it == ratios->end())
        {
            const juce::Font probe (juce::FontOptions (family, 20.0f, juce::Font::plain));
            const float ascentRatio = capRatio (probe);
            const float byAscent = ascentRatio > 0.01f ? systemCapRatio() / ascentRatio : 1.0f;

            it = ratios->emplace (family, byAscent).first;
        }

        return scaled * it->second;
    }

    inline juce::Font fontFor (float height, bool bold, float kerning, bool mono)
    {
        primeCache();

        const auto& chosenName = nameRef();

        if (mono || chosenName.isEmpty())
        {
            const auto name = mono ? juce::Font::getDefaultMonospacedFontName()
                                   : juce::Font::getDefaultSansSerifFontName();
            return juce::Font (juce::FontOptions (name, height * scaleRef(),
                                                  bold ? juce::Font::bold : juce::Font::plain))
                       .withExtraKerningFactor (kerning);
        }

        return juce::Font (juce::FontOptions (chosenName,
                                              correctedHeight (height, chosenName),
                                              bold ? juce::Font::bold : juce::Font::plain))
                   .withExtraKerningFactor (kerning);
    }

    inline juce::File& settingsFileRef()
    {
        static juce::File f = juce::File::getSpecialLocation (
                                  juce::File::userApplicationDataDirectory)
                                      .getChildFile ("WolfChords")
                                      .getChildFile ("wolf-font.json");
        return f;
    }

    inline juce::File settingsFile() { return settingsFileRef(); }

    inline void useSettingsFile (const juce::File& f) { settingsFileRef() = f; }

    inline void save()
    {
        auto f = settingsFile();
        f.getParentDirectory().createDirectory();

        juce::DynamicObject::Ptr o (new juce::DynamicObject());
        o->setProperty ("family", nameRef());
        o->setProperty ("scale", (double) scaleRef());

        f.replaceWithText (juce::JSON::toString (juce::var (o.get())));
    }

    inline void load()
    {
        if (nameRef().isNotEmpty() && ! allFamilies().contains (nameRef()))
            nameRef().clear();

        const auto v = juce::JSON::parse (settingsFile());

        if (auto* o = v.getDynamicObject())
        {
            nameRef() = o->getProperty ("family").toString();
            scaleRef() = juce::jlimit (minScale, maxScale,
                                       (float) (double) o->getProperty ("scale"));

            if (scaleRef() <= 0.01f)
                scaleRef() = 1.0f;

            if (nameRef().isNotEmpty() && ! allFamilies().contains (nameRef()))
                nameRef().clear();
        }
    }

    inline void set (const juce::String& family, float newScale)
    {
        nameRef() = family;
        scaleRef() = juce::jlimit (minScale, maxScale, newScale);
        save();
    }
}
