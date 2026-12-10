// SPDX-License-Identifier: Apache-2.0
#include "gain.hpp"

#include <cell/ui_theme.hpp>
#include <cell/widgets/controls.hpp>

#include <limits>

namespace cell::example {
namespace {
using namespace ui::widgets;
using Theme = ui::themes::Theme;
using Role = ui::themes::Role;

constexpr unsigned slotsPerBank = 6;
constexpr std::array trimIds{gainId};

std::array<Theme, 2> themes() {
    using ui::Color;
    using ui::themes::Material;
    Theme hdr;
    hdr.name = "HDR";
    hdr.iconSet = "hdr";
    hdr.material = Material::sculpted;
    hdr.colors = {Color(0xff171717), Color(0xff272522), Color(0xff383530),
                  Color(0xff6c6254), Color(0xffffecd0), Color(0xffc0af97),
                  Color(0xffe4b875), Color(0xff211f1c), Color(0xffe0b577)};
    hdr.texture = .33;
    hdr.relief = .76;
    hdr.radius = 8;
    Theme modern;
    modern.name = "MODERN";
    modern.iconSet = "modern";
    modern.material = Material::modern;
    modern.colors = {Color(0xff161d24), Color(0xff222c35), Color(0xff34434f),
                     Color(0xff586a78), Color(0xffeef6f8), Color(0xffafc2cd),
                     Color(0xff65d4e5), Color(0xff1d2731), Color(0xff65d4e5)};
    modern.radius = 12;
    return {hdr, modern};
}

class BankedAppearance final : public LookAndFeel {
public:
    void drawLinearSlider(Graphics& graphics, int x, int y, int w, int h,
                          float position, float min, float max, SliderStyle style, Slider& slider) override {
        if (style != SliderStyle::linearVertical) {
            LookAndFeel::drawLinearSlider(graphics, x, y, w, h, position, min, max, style, slider);
            return;
        }
        const float center = float(x) + float(w) * .5f;
        const float bottom = float(y + h);
        const float thumbY = bottom - float(slider.valueToProportionOfLength(slider.getValue())) * float(h);
        graphics.setColour(findColour(Slider::backgroundColourId));
        graphics.fillRoundedRectangle(center - 2.f, float(y), 4.f, float(h), 2.f);
        graphics.setColour(findColour(Slider::trackColourId));
        graphics.fillRoundedRectangle(center - 2.f, thumbY, 4.f, bottom - thumbY, 2.f);
        graphics.setColour(findColour(Slider::thumbColourId));
        graphics.fillRoundedRectangle(center - 15.f, thumbY - 6.f, 30.f, 12.f, 3.f);
        graphics.setColour(findColour(Slider::backgroundColourId));
        graphics.drawLine(center - 10.f, thumbY, center + 10.f, thumbY, 1.f);
    }
};

class BankedPanel : public Component {
public:
    explicit BankedPanel(Engine& engine)
        : Component(Text(engine.descriptor().name)), engine_(engine),
          programs_(dynamic_cast<ProgramMemory&>(engine.processor())) {
        setLookAndFeel(&appearance_);
        title_.setText(Text(engine_.descriptor().name), dontSendNotification);
        title_.setFont(Font(21));
        title_.setJustificationType(Justification::centredLeft);
        addAndMakeVisible(title_);
        for (unsigned i = 0; i < themeButtons_.size(); ++i) {
            auto& button = themeButtons_[i];
            button.setButtonText(Text(themes_[i].name));
            button.setTitle(Text(themes_[i].name + " theme"));
            button.setRadioGroupId(1);
            button.onClick = [this, i] { selectTheme(i); };
            addAndMakeVisible(button);
        }

        trim_.setTitle("Trim");
        const auto& field = *engine_.parameters().find(gainId);
        trim_.setRange(field.minimum, field.maximum, field.step);
        trim_.setTextBoxStyle(Slider::TextBoxBelow, false, 82, 28);
        trim_.setTextValueSuffix(" dB");
        trim_.setDoubleClickReturnValue(true, field.defaultValue);
        trim_.onDragStart = [this] { editingTrim_ = engine_.beginEdits(trimIds); };
        trim_.onDragEnd = [this] {
            if (editingTrim_ && engine_.endEdits(trimIds)) notifyHost();
            editingTrim_ = false;
        };
        trim_.onValueChange = [this] {
            const auto value = trim_.getValue();
            const bool edited = editingTrim_
                ? engine_.editValues(std::array{std::pair{gainId, value}})
                : engine_.editGesture(gainId, value);
            if (edited) notifyHost();
            else trim_.setValue(engine_.parameters().getAcquire(gainId), dontSendNotification);
        };
        addAndMakeVisible(trimLabel_);
        addAndMakeVisible(trim_);

        patchLabel_.setFont(Font(15));
        addAndMakeVisible(patchLabel_);
        const auto catalog = programs_.programs(engine_.parameters());
        for (const auto& bank : catalog.banks) {
            for (const auto& program : bank.programs) {
                const ProgramAddress address{bank.number, program.number};
                auto& button = patches_.at(index(address));
                const auto code = std::string(1, char('A' + bank.number)) +
                                  std::to_string(program.number + 1);
                button.setButtonText(Text(code));
                button.setTitle(Text(code + " " + program.name));
                button.setRadioGroupId(2);
                button.onClick = [this, address] {
                    if (programs_.recallProgram(engine_, address)) {
                        sync();
                        notifyHost();
                    }
                };
                addAndMakeVisible(button);
            }
        }
        selectTheme(0);
        sync();
    }

    void sync() {
        const auto next = engine_.parameters().getAcquire(gainId);
        trim_.setValue(next, dontSendNotification);
        if (next == displayedTrim_) return;
        displayedTrim_ = next;
        const auto active = programs_.programs(engine_.parameters()).active;
        for (unsigned i = 0; i < patches_.size(); ++i)
            patches_[i].setToggleState(active && index(*active) == i, dontSendNotification);
        if (active) {
            const auto patch = patches_.at(index(*active)).getProperties()["title"].toString();
            patchLabel_.setText(Text("Patch ") + patch, dontSendNotification);
        } else {
            patchLabel_.setText("Manual trim", dontSendNotification);
        }
    }

    void paintBackplate(ui::Canvas& canvas, ui::Rect bounds, double scale) {
        canvas.fill(bounds, themes_[theme_].color(Role::background));
        panels_[theme_].paint(canvas, bounds.inset(10), scale);
    }

    std::function<void()> notifyHost;

private:
    static unsigned index(ProgramAddress address) { return address.bank * slotsPerBank + address.program; }

    void selectTheme(unsigned selection) {
        theme_ = selection;
        const auto& theme = themes_[theme_];
        const auto color = [&](Role role) { return Colour(theme.color(role).argb); };
        panels_[theme_].theme(theme, 1);
        appearance_.setColour(Button::buttonColourId, color(Role::surface));
        appearance_.setColour(Button::buttonOnColourId, color(Role::accent));
        appearance_.setColour(Button::textColourOffId, color(Role::ink));
        appearance_.setColour(Button::textColourOnId, color(Role::background));
        appearance_.setColour(Slider::backgroundColourId, color(Role::graph));
        appearance_.setColour(Slider::thumbColourId, color(Role::ink));
        appearance_.setColour(Slider::trackColourId, color(Role::accent));
        appearance_.setColour(Slider::textBoxTextColourId, color(Role::ink));
        appearance_.setColour(Slider::textBoxBackgroundColourId, color(Role::graph));
        appearance_.setColour(Slider::textBoxOutlineColourId, color(Role::edge));
        title_.setColour(Label::textColourId, color(Role::ink));
        trimLabel_.setColour(Label::textColourId, color(Role::ink));
        patchLabel_.setColour(Label::textColourId, color(Role::ink));
        for (unsigned i = 0; i < themeButtons_.size(); ++i)
            themeButtons_[i].setToggleState(i == selection, dontSendNotification);
        repaint();
    }

    void resized() override {
        constexpr int margin = 24, keysLeft = 174, keysTop = 102, gap = 6;
        const int width = getWidth(), height = getHeight();
        title_.setBounds(margin, margin, width - 252, 36);
        for (int i = 0; i < 2; ++i)
            themeButtons_[i].setBounds(width - margin - 184 + i * 94, margin, 90, 34);
        trimLabel_.setBounds(margin, 64, 114, 32);
        trim_.setBounds(margin, keysTop, 114, height - keysTop - margin);
        patchLabel_.setBounds(keysLeft, 64, width - keysLeft - margin, 32);
        const int cellWidth = (width - keysLeft - margin + gap) / int(slotsPerBank);
        const int cellHeight = (height - keysTop - margin + gap) / int(slotsPerBank);
        for (unsigned i = 0; i < patches_.size(); ++i)
            patches_[i].setBounds(keysLeft + int(i % slotsPerBank) * cellWidth,
                                  keysTop + int(i / slotsPerBank) * cellHeight,
                                  cellWidth - gap, cellHeight - gap);
    }

    Engine& engine_;
    ProgramMemory& programs_;
    std::array<Theme, 2> themes_ = themes();
    std::array<ui::themes::PanelCache, 2> panels_{ui::themes::PanelCache{}, ui::themes::PanelCache{}};
    BankedAppearance appearance_;
    Label title_, trimLabel_{"Trim label", "Trim"}, patchLabel_;
    Slider trim_{Slider::LinearVertical};
    std::array<TextButton, 2> themeButtons_;
    std::array<TextButton, slotsPerBank * slotsPerBank> patches_;
    double displayedTrim_ = std::numeric_limits<double>::quiet_NaN();
    unsigned theme_{};
    bool editingTrim_{};
};

class BankedEditor final : private BankedPanel, public WidgetHost {
public:
    explicit BankedEditor(Engine& engine)
        : BankedPanel(engine), WidgetHost(static_cast<BankedPanel&>(*this)) {
        notifyHost = [this] { if (editsAvailable) editsAvailable(); };
    }
    ~BankedEditor() override { cancelInput(); }
    ui::Point preferredSize() const noexcept override { return {660, 382}; }
    ui::Point constrainSize(ui::Point size) const noexcept override {
        return {std::clamp(size.x, 560., 1100.), std::clamp(size.y, 350., 760.)};
    }
    void paint(ui::Canvas& canvas, ui::Rect bounds) override {
        paintBackplate(canvas, bounds, nativeWindowScale);
        WidgetHost::paint(canvas, bounds);
    }
    bool tick() override {
        sync();
        return WidgetHost::tick();
    }
};
} // namespace
} // namespace cell::example

namespace cell::plugin {
std::unique_ptr<ui::Editor> createEditor(Engine& engine) {
    return std::make_unique<example::BankedEditor>(engine);
}
}
