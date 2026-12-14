#pragma once
#include <cmath>
#include "WolfTheme.h"
#include <juce_gui_basics/juce_gui_basics.h>

namespace WolfKnob
{
    struct Style
    {
        juce::Colour accent   { 0xff4da6ff };
        float startDeg        = 225.0f;
        float sweepDeg        = 270.0f;
        bool  bipolar         = false;
        bool  ticks           = true;
        float capScale        = 1.0f;
        float dim             = 1.0f;
        int   facets          = 12;
        float hover           = 0.0f;
        float mod             = -1.0f;
        bool  hero            = false;
        juce::String centreText;
        juce::String bubbleText;
    };

    inline juce::Point<float> dirOf (float a) noexcept
    {
        return { std::sin (a), -std::cos (a) };
    }

    inline void softShadow (juce::Graphics& g, juce::Point<float> c, float r,
                            float dropY, float strength)
    {
        for (int i = 4; i >= 1; --i)
        {
            const float k = 1.0f + (float) i * 0.085f;
            g.setColour (juce::Colours::black.withAlpha (strength * 0.16f));
            g.fillEllipse (c.x - r * k, c.y - r * k + dropY, r * 2.0f * k, r * 2.0f * k);
        }
    }

    inline void arc (juce::Graphics& g, juce::Point<float> c, float r,
                     float fromDeg, float toDeg, float thickness)
    {
        juce::Path p;
        p.addCentredArc (c.x, c.y, r, r, 0.0f,
                         juce::degreesToRadians (fromDeg),
                         juce::degreesToRadians (toDeg), true);
        g.strokePath (p, juce::PathStrokeType (thickness, juce::PathStrokeType::curved,
                                               juce::PathStrokeType::rounded));
    }

    inline juce::Path facetPath (juce::Point<float> c, float r, int sides, float rot)
    {
        juce::Path p;
        const float step = juce::MathConstants<float>::twoPi / (float) juce::jmax (3, sides);
        for (int i = 0; i < sides; ++i)
        {
            const auto d = dirOf (rot + step * ((float) i + 0.5f));
            const juce::Point<float> v { c.x + d.x * r, c.y + d.y * r };
            if (i == 0) p.startNewSubPath (v); else p.lineTo (v);
        }
        p.closeSubPath();
        return p;
    }

    inline void draw (juce::Graphics& g, juce::Rectangle<float> area, float v,
                      const Style& st = {})
    {
        const auto  c = area.getCentre();
        const float R = juce::jmin (area.getWidth(), area.getHeight()) * 0.5f;
        if (R < 4.0f) return;

        const float A     = juce::jlimit (0.0f, 1.0f, st.dim);
        const float capR  = R * 0.60f * st.capScale;
        const float ringR = R * 0.875f;
        const float ringT = R * (st.hero ? 0.132f : 0.104f);
        const float modR  = ringR - ringT * 0.5f - R * 0.062f;
        const float val   = juce::jlimit (0.0f, 1.0f, v);
        const float hov   = juce::jlimit (0.0f, 1.0f, st.hover);
        const auto  accent = st.accent;

        const auto ang = [&] (float u) { return juce::degreesToRadians (st.startDeg + st.sweepDeg * u); };
        const auto at  = [&] (float u, float rr)
        {
            const auto d = dirOf (ang (u));
            return juce::Point<float> (c.x + d.x * rr, c.y + d.y * rr);
        };

        if (hov > 0.01f)
        {
            const float hr = R * 1.02f;
            juce::ColourGradient halo (accent.withAlpha (0.30f * hov * A), c.x, c.y,
                                       accent.withAlpha (0.0f), c.x + hr, c.y, true);
            halo.addColour (0.55, accent.withAlpha (0.13f * hov * A));
            g.setGradientFill (halo);
            g.fillEllipse (c.x - hr, c.y - hr, hr * 2.0f, hr * 2.0f);
        }

        if (st.ticks)
        {
            const float t0 = R * 1.00f, t1 = R * 0.86f;
            const int   n  = R > 26.0f ? 41 : 21;

            for (int i = 0; i < n; ++i)
            {
                const float u    = (float) i / (float) (n - 1);
                const bool  lng  = (i % ((n - 1) / 8) == 0);
                const auto  a    = at (u, lng ? t0 : t0 * 0.965f);
                const auto  b    = at (u, t1);

                g.setColour (juce::Colours::black.withAlpha ((lng ? 0.80f : 0.46f) * A));
                g.drawLine (a.x, a.y, b.x, b.y, lng ? juce::jmax (1.4f, R * 0.045f)
                                                    : juce::jmax (1.0f, R * 0.028f));
            }
        }

        {
            const float vr   = R * 0.79f;
            const float from = st.bipolar ? 0.5f : 0.0f;
            const float lo   = juce::jmin (from, val), hi = juce::jmax (from, val);

            g.setColour (juce::Colours::black.withAlpha (0.35f * A));
            arc (g, c, vr, st.startDeg, st.startDeg + st.sweepDeg, R * 0.075f);

            if (hi - lo > 0.004f)
            {
                const float d0 = st.startDeg + st.sweepDeg * lo;
                const float d1 = st.startDeg + st.sweepDeg * hi;

                if (hov > 0.01f)
                {
                    g.setColour (accent.withAlpha (0.22f * hov * A));
                    arc (g, c, vr, d0, d1, R * 0.17f);
                }
                g.setColour (accent.withAlpha (0.92f * A));
                arc (g, c, vr, d0, d1, R * 0.075f);
            }
        }

        if (st.mod >= 0.0f)
        {
            const float m = juce::jlimit (0.0f, 1.0f, st.mod);
            const float mr = R * 0.90f;
            const float f0 = juce::jmin (val, m), f1 = juce::jmax (val, m);

            if (f1 - f0 > 0.004f)
            {
                g.setColour (accent.withAlpha (0.45f * A));
                arc (g, c, mr, st.startDeg + st.sweepDeg * f0,
                     st.startDeg + st.sweepDeg * f1, R * 0.035f);
            }
        }

        const float bodyR = R * 0.74f * st.capScale;
        {
            g.setColour (juce::Colours::black.withAlpha (0.42f * A));
            g.fillEllipse (c.x - bodyR * 1.03f, c.y - bodyR * 0.97f + R * 0.05f,
                           bodyR * 2.06f, bodyR * 2.06f);
        }

        {
            const int steps = 14;
            for (int i = 0; i < steps; ++i)
            {
                const float t  = (float) i / (float) (steps - 1);
                const float rr = bodyR * (1.0f - 0.045f * t);
                const auto  sh = juce::Colour::fromFloatRGBA (0.80f - 0.50f * t,
                                                              0.81f - 0.50f * t,
                                                              0.84f - 0.50f * t, A);
                g.setColour (sh);
                g.fillEllipse (c.x - rr, c.y - rr - R * 0.012f * t, rr * 2.0f, rr * 2.0f);
            }
        }

        const float capR2 = bodyR * 0.855f;
        {
            const int steps = 22;
            for (int i = 0; i < steps; ++i)
            {
                const float t  = (float) i / (float) (steps - 1);
                const float rr = capR2 * (1.0f - 0.028f * t);
                const float v  = 0.235f - 0.185f * t;
                g.setColour (juce::Colour::fromFloatRGBA (v, v * 1.02f, v * 1.10f, A));
                g.fillEllipse (c.x - rr, c.y - rr - R * 0.020f * t, rr * 2.0f, rr * 2.0f);
            }

            juce::ColourGradient sheen (juce::Colours::white.withAlpha (0.16f * A),
                                        c.x, c.y - capR2,
                                        juce::Colours::white.withAlpha (0.0f),
                                        c.x, c.y + capR2 * 0.15f, false);
            g.setGradientFill (sheen);
            g.fillEllipse (c.x - capR2 * 0.80f, c.y - capR2 * 0.92f,
                           capR2 * 1.60f, capR2 * 1.05f);

            g.setColour (juce::Colours::black.withAlpha (0.55f * A));
            g.drawEllipse (c.x - capR2, c.y - capR2, capR2 * 2.0f, capR2 * 2.0f, 1.0f);
        }

        {
            const auto p0 = at (val, capR2 * 0.18f);
            const auto p1 = at (val, capR2 * 0.92f);
            const float w = juce::jmax (1.6f, capR2 * 0.13f);

            g.setColour (juce::Colours::black.withAlpha (0.45f * A));
            g.drawLine (p0.x, p0.y + 1.0f, p1.x, p1.y + 1.0f, w);
            g.setColour (juce::Colour (0xfff6f8fb).withAlpha (A));
            g.drawLine (p0.x, p0.y, p1.x, p1.y, w);
        }

        const bool bubble = hov > 0.5f && st.bubbleText.isNotEmpty() && capR > 11.0f;
        const juce::String readout = bubble ? st.bubbleText : st.centreText;

        if (readout.isNotEmpty() && capR > 9.0f)
        {
            auto win = juce::Rectangle<float> (capR * 1.32f, capR * 0.60f).withCentre (c);
            g.setColour (juce::Colour (0xff05070b).withAlpha ((bubble ? 0.96f : 0.86f) * A));
            g.fillRoundedRectangle (win, win.getHeight() * 0.34f);
            g.setColour (accent.withAlpha ((bubble ? 0.90f : 0.42f) * A));
            g.drawRoundedRectangle (win.reduced (0.5f), win.getHeight() * 0.34f, 1.0f);
            g.setColour (juce::Colours::white.withAlpha ((bubble ? 1.0f : 0.92f) * A));
            g.setFont (WolfTheme::hudFont (juce::jmax (7.0f, win.getHeight() * 0.68f), true));
            g.drawText (readout, win.reduced (2.0f, 0.0f), juce::Justification::centred, false);
        }
        else
        {
            const float hr = juce::jmax (1.4f, capR * 0.135f);
            juce::ColourGradient hub (juce::Colour (0xffd6dee8), c.x - hr * 0.4f, c.y - hr * 0.5f,
                                      juce::Colour (0xff2a3038), c.x + hr * 0.5f, c.y + hr * 0.6f, true);
            g.setGradientFill (hub);
            g.fillEllipse (c.x - hr, c.y - hr, hr * 2.0f, hr * 2.0f);
            g.setColour (juce::Colours::black.withAlpha (0.45f * A));
            g.drawEllipse (c.x - hr, c.y - hr, hr * 2.0f, hr * 2.0f, 0.8f);
        }

        if (st.hero)
        {
            g.setColour (accent.withAlpha (0.22f * A));
            arc (g, c, R * 0.985f, st.startDeg - 12.0f, st.startDeg + st.sweepDeg + 12.0f, R * 0.022f);
            for (int i = 0; i < 2; ++i)
            {
                const float u = i == 0 ? 0.0f : 1.0f;
                const auto p0 = at (u, R * 0.940f), p1 = at (u, R * 1.030f);
                g.setColour (accent.withAlpha (0.55f * A));
                g.drawLine (p0.x, p0.y, p1.x, p1.y, juce::jmax (1.0f, R * 0.026f));
            }
        }
    }

    struct HoverRepaint final : public juce::MouseListener
    {
        void mouseEnter (const juce::MouseEvent& e) override { if (e.eventComponent != nullptr) e.eventComponent->repaint(); }
        void mouseExit  (const juce::MouseEvent& e) override { if (e.eventComponent != nullptr) e.eventComponent->repaint(); }
    };

    inline HoverRepaint& hoverRepainter()
    {
        static HoverRepaint instance;
        return instance;
    }

    inline void prepare (juce::Slider& s)
    {
        s.addMouseListener (&hoverRepainter(), false);
        s.setVelocityBasedMode (false);
        s.setVelocityModeParameters (1.0, 1, 0.0, true, juce::ModifierKeys::shiftModifier);
    }
}
