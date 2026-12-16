#ifndef __MENU_PAGES_H
#define __MENU_PAGES_H

// Drumboy menus on the shared tab structure (common/ui, docs/shared/common-code.md "Menus on ui/").
// Each class is the ParamSource + Menu of one menu: a ParamDef table (header, unit, range, flags), get / set through
// the existing Controller setters, the value text from the Global.h tables. TabStrip draws the tabs from it; the main
// loop calls tabStrip.refresh() so values changed anywhere (encoder, GLOBAL, MIDI, sync, file load) are redrawn.
// Methods are defined at the end of Controller.cpp (it already holds the Global.h value tables: a separate .cpp would
// duplicate them in Flash).

#include "ui/Menu.h"
#include "ui/Param.h"

class Controller;

// Base: page with the tab order; not copyable (page.src points to this object).
class PageMenu : public ui::ParamSource, public ui::Menu {
   public:
    PageMenu(Controller& controller, const uint8_t (&layout)[8]);
    PageMenu(const PageMenu&) = delete;
    PageMenu& operator=(const PageMenu&) = delete;
    const ui::Page& page() const override { return page_; }

   protected:
    Controller& c_;
    mutable ui::Page page_;                 // mutable: EFFECT orders A-D per type in page()
};

/* FILTER 1 / 2: ACTIVE · TYPE · FREQUENCY · RESONANCE / SLOPE · ENV · DRIVE · MIX (LFO: encoders 3, 4, 7, 8) ------- */

enum FilterParamId : uint8_t { FP_ACTIVE = 0, FP_TYPE, FP_SLOPE, FP_DRIVE, FP_FREQUENCY, FP_RESONANCE, FP_ENV, FP_MIX, FP_COUNT };

class FilterMenu : public PageMenu {
   public:
    FilterMenu(Controller& controller, uint8_t filterNum);
    const ui::ParamDef& def(uint8_t id) const override;
    int16_t get(uint8_t id) const override;
    void set(uint8_t id, int16_t value) override;
    uint8_t format(uint8_t id, int16_t value, char text[11]) const override;
    const char* unit(uint8_t id, int16_t value) const override;
    bool alt(uint8_t id, char label[11], uint16_t& color) const override;   // FREQ / RES / DRIVE / MIX: LFO ("LFO" / "01")

   private:
    uint8_t n_;
};

/* MIXER: MASTER · HEADPHONE · LINE OUT · LINE IN / LINE ROUTE · PAN · LIMITER · NORMALIZE --------------------- */

enum MixerParamId : uint8_t { MX_MASTER = 0, MX_HP, MX_LO, MX_LI, MX_ROUTE, MX_PAN, MX_LIMITER, MX_NORMALIZE, MX_COUNT };

class MixerMenu : public PageMenu {
   public:
    explicit MixerMenu(Controller& controller);
    const ui::ParamDef& def(uint8_t id) const override;
    int16_t get(uint8_t id) const override;
    void set(uint8_t id, int16_t value) override;
    uint8_t format(uint8_t id, int16_t value, char text[11]) const override;
    bool alt(uint8_t id, char label[11], uint16_t& color) const override;  // MUTE (ADD / CLEAR)
};

/* RHYTHM: TEMPO · MEASURE · BAR · QUANTIZE / SWING · SWING GRID · LOOP START · LOOP END ----------------------- */

enum RhythmParamId : uint8_t { RH_TEMPO = 0, RH_MEASURE, RH_BAR, RH_QUANTIZE, RH_SWING, RH_SWINGGRID, RH_LOOPSTART, RH_LOOPEND, RH_COUNT };

class RhythmMenu : public PageMenu {
   public:
    explicit RhythmMenu(Controller& controller);
    const ui::ParamDef& def(uint8_t id) const override;
    int16_t get(uint8_t id) const override;
    void set(uint8_t id, int16_t value) override;
    uint8_t format(uint8_t id, int16_t value, char text[11]) const override;
    bool badge(uint8_t id, char text[9], uint8_t& len, uint16_t& color) const override;  // TEMPO: SLAVE / MASTER
    bool alt(uint8_t id, char label[11], uint16_t& color) const override;                   // MEASURE / BAR / QUANTIZE: LOCK
};

/* METRONOME: MODE · PRECOUNT · SAMPLE · VOLUME / ACCENT · RATE · PITCH · REVERB ------------------------------- */

enum MetroParamId : uint8_t { MT_MODE = 0, MT_PRECOUNT, MT_SAMPLE, MT_VOLUME, MT_ACCENT, MT_RATE, MT_PITCH, MT_REVERB, MT_COUNT };

class MetroMenu : public PageMenu {
   public:
    explicit MetroMenu(Controller& controller);
    const ui::ParamDef& def(uint8_t id) const override;
    int16_t get(uint8_t id) const override;
    void set(uint8_t id, int16_t value) override;
    uint8_t format(uint8_t id, int16_t value, char text[11]) const override;
};

/* IO (SYNC): SYNC IN · IN PPQN · SYNC OUT · OUT PPQN / MIDI IN · IN CHAN · MIDI OUT · OUT CHAN ---------------- */

enum IoParamId : uint8_t { IO_SYNCIN = 0, IO_INPPQN, IO_SYNCOUT, IO_OUTPPQN, IO_MIDIIN, IO_INCHAN, IO_MIDIOUT, IO_OUTCHAN, IO_COUNT };

class IoMenu : public PageMenu {
   public:
    explicit IoMenu(Controller& controller);
    const ui::ParamDef& def(uint8_t id) const override;
    int16_t get(uint8_t id) const override;
    void set(uint8_t id, int16_t value) override;
    uint8_t format(uint8_t id, int16_t value, char text[11]) const override;
    uint16_t valueColor(uint8_t id, int16_t value) const override;
};

/* REVERB: ACTIVE · SIZE · DECAY · DAMPING / PREDELAY · SURROUND · LOW CUT · MIX (LFO: encoders 3, 4, 7, 8) ------ */

enum ReverbParamId : uint8_t { RV_ACTIVE = 0, RV_SIZE, RV_DECAY, RV_DAMPING, RV_PREDELAY, RV_SURROUND, RV_LOWCUT, RV_MIX, RV_COUNT };

class ReverbMenu : public PageMenu {
   public:
    explicit ReverbMenu(Controller& controller);
    const ui::ParamDef& def(uint8_t id) const override;
    int16_t get(uint8_t id) const override;
    void set(uint8_t id, int16_t value) override;
    uint8_t format(uint8_t id, int16_t value, char text[11]) const override;
    const char* unit(uint8_t id, int16_t value) const override;
    bool alt(uint8_t id, char label[11], uint16_t& color) const override;   // ACTIVE: engine; DECAY / DAMPING / LOW CUT / MIX: LFO assignment
};

/* EQ (master): ACTIVE · Q-FACTOR · LO-SHELF · HI-SHELF / PEAK-1 … PEAK-4; ADD = band frequency ---------------- */

enum EqParamId : uint8_t { EQP_ACTIVE = 0, EQP_Q, EQP_LOWSHELF, EQP_HIGHSHELF, EQP_PEAK1, EQP_PEAK2, EQP_PEAK3, EQP_PEAK4, EQP_COUNT };

class EqMenu : public PageMenu {
   public:
    explicit EqMenu(Controller& controller);
    const ui::ParamDef& def(uint8_t id) const override;
    int16_t get(uint8_t id) const override;
    void set(uint8_t id, int16_t value) override;
    uint8_t format(uint8_t id, int16_t value, char text[11]) const override;
    bool alt(uint8_t id, char label[11], uint16_t& color) const override;   // band frequency, left under the header
    void stepAlt(uint8_t id, int8_t dir) override;

   private:
    uint8_t freqOf(uint8_t id) const;
};

/* EFFECT 1 / 2: ACTIVE · TYPE · A-D (per type order, 3 / 4 = main values) · REVERB · MIX (LFO: 3, 4, 7, 8) ---- */

enum EffectParamId : uint8_t { EF_P_ACTIVE = 0, EF_P_TYPE, EF_P_A, EF_P_B, EF_P_C, EF_P_D, EF_P_E, EF_P_F, EF_P_COUNT };

class EffectMenu : public PageMenu {
   public:
    EffectMenu(Controller& controller, uint8_t effectNum);
    const ui::ParamDef& def(uint8_t id) const override;
    int16_t get(uint8_t id) const override;
    void set(uint8_t id, int16_t value) override;
    uint8_t format(uint8_t id, int16_t value, char text[11]) const override;
    const char* unit(uint8_t id, int16_t value) const override;
    const char* header(uint8_t id) const override;
    bool alt(uint8_t id, char label[11], uint16_t& color) const override;   // A-F: LFO assignment (any type)

   private:
    uint8_t n_;
    mutable ui::ParamDef def_;              // A-F: range of the current type (filled by def())
};

// LFO slot of EFFECT value A-F (EffectParamId) for the effect's current type: A-D by role (lfoA-lfoD), E lfoRev,
// F lfoMix; nullptr for ACTIVE / TYPE and for the values without an LFO (DELAY TIME, COMP / EXP ATTACK / RELEASE,
// COMP RATIO, BITCRUSHER RESOLUTION / SAMPLERATE)
uint8_t* effectLfoSlot(Effect& e_, uint8_t id_);
void effectSwapTypeLfo(Effect& e_, uint8_t before_);  // TYPE change: keeps the old type's lfoA-D, takes the new type's
// the role slot of A-D (lfoA-lfoD) whether or not the value takes an LFO for this type
uint8_t* effectRoleSlot(Effect& e_, uint8_t id_);

/* LFO (selected LFO 1-10): ACTIVE · TYPE · RATE · PHASE / SHAPE · JITTER · INVERT · DEPTH --------------------- */

enum LfoParamId : uint8_t { LF_ACTIVE = 0, LF_TYPE, LF_RATE, LF_PHASE, LF_SHAPE, LF_JITTER, LF_INVERT, LF_DEPTH, LF_COUNT };

class LfoMenu : public PageMenu {
   public:
    explicit LfoMenu(Controller& controller);
    const ui::ParamDef& def(uint8_t id) const override;
    int16_t get(uint8_t id) const override;
    void set(uint8_t id, int16_t value) override;
    uint8_t format(uint8_t id, int16_t value, char text[11]) const override;

   private:
    uint8_t lfo() const;                    // selected LFO (Controller::selectedLfoNum)
};

/* INST-1 / INST-2 (selected layer): sample layers INST · SAMPLE · LEVEL · PITCH / START · END · ATTACK · DECAY and
   DIRECTION · PROB · HUMANIZE · REVERB / FILTER 1 · FILTER 2 · EFFECT 1 · EFFECT 2; synth layers (SYNTH A / B) their own
   two pages. Parameter ids are the Controller.cpp IP_* ids (kInstParam); ADD = LFO assignment ("LFO" / "01"). */

class InstMenu : public PageMenu {
   public:
    explicit InstMenu(Controller& controller);
    const ui::Page& page() const override;                                   // page of the selected layer and INST-1 / 2
    const ui::ParamDef& def(uint8_t id) const override;
    int16_t get(uint8_t id) const override;
    void set(uint8_t id, int16_t value) override;
    uint8_t format(uint8_t id, int16_t value, char text[11]) const override;
    const char* header(uint8_t id) const override;
    const char* unit(uint8_t id, int16_t value) const override;              // unit, or the sample format / error on SAMPLE
    uint16_t unitColor(uint8_t id, int16_t value) const override;
    uint16_t valueColor(uint8_t id, int16_t value) const override;           // GRAY_60: selected INST / SAMPLE not loaded yet
    bool alt(uint8_t id, char label[11], uint16_t& color) const override;    // LFO assignment; blank where there is none
    void stepAlt(uint8_t id, int8_t dir) override;

   private:
    ui::Page pages_[2][2];                  // [sample / synth layer][INST-1 / INST-2]
    mutable ui::ParamDef def_;
    mutable char unit_[12];
    uint8_t layer() const;                  // selected layer (Controller::selectedLayerNum)
};

/* SONG (selected layer, 2026-11-27): LEVEL · TUNE · beat graph (tabs 3-4, drawn by the Controller; encoders 3 / 4
   move between the beats) / S-GRID · F-TYPE · F-STYLE · F-CURVE (ADD: F-TIME) of the selected beat; melodic synth layers
   LEVEL · NOTE (ADD: GATE) / S-GRID (ADD: SLIDE / ACCENT) · A-TYPE · A-RATE · A-CHORD (ADD: RANGE)
   (S = SONG, F = FILL, A = ARPEGGIO). */

enum SongParamId : uint8_t {
    SG_VALUE = 0, SG_TYPE, SG_A, SG_B, SG_C, SG_D, SG_COUNT,
    SG_ROOT = SG_COUNT, SG_SCALE, SG_OCTAVE, SG_PAGE, SG_PROG_KEY, SG_PROG_SCALE, SG_PROG_PRESET, SG_PROG_ORDER,
    SG_PROG_NOTES, SG_PROG_GATE, SG_PROG_WRITE, SG_PROG_BANK, SG_FOLLOW_POLICY, SG_HARMONY_TONES
};

class SongMenu : public PageMenu {
   public:
    explicit SongMenu(Controller& controller);
    const ui::Page& page() const override;
    const ui::ParamDef& def(uint8_t id) const override;
    int16_t get(uint8_t id) const override;
    void set(uint8_t id, int16_t value) override;                           // values change through the SONG encoder code
    uint8_t format(uint8_t id, int16_t value, char text[11]) const override;
    const char* header(uint8_t id) const override;
    const char* unit(uint8_t id, int16_t value) const override;
    uint16_t unitColor(uint8_t id, int16_t value) const override;
    bool alt(uint8_t id, char label[11], uint16_t& color) const override;

   private:
    ui::Page notePage_;
    ui::Page harmonyPage_;
    ui::Page progressionPage_;
    mutable ui::ParamDef def_;
    uint8_t layer() const;
    bool melodic() const;
    const Beat* beat() const;               // selected beat of the active song bank (nullptr: none)
    bool offBeat() const;                   // a fill layer's selected beat with fill type OFF
    bool levelTab(uint8_t id) const;        // LEVEL tab of a fill layer with a selected beat
};

/* GLOBAL (CENTER) and the start screen: 8 assignable encoders. Header = function name (GRAY_50 when OFF), left of the
   sign row = menu name (GRAY_50), unit from the encoder function table; value text and bar from the menu that owns the
   function (its MenuPages class), so GLOBAL always shows exactly what that menu shows. Ids are encoder slots 0-7. */

class GlobalMenu : public PageMenu {
   public:
    explicit GlobalMenu(Controller& controller);
    const ui::ParamDef& def(uint8_t id) const override;
    int16_t get(uint8_t id) const override;
    void set(uint8_t id, int16_t value) override;
    uint8_t format(uint8_t id, int16_t value, char text[11]) const override;   // always 10 characters
    const char* header(uint8_t id) const override;
    uint16_t headerColor(uint8_t id) const override;
    const char* unit(uint8_t id, int16_t value) const override;
    uint16_t valueColor(uint8_t id, int16_t value) const override;
    bool alt(uint8_t id, char label[11], uint16_t& color) const override;

   private:
    mutable ui::ParamDef def_;
    uint8_t function(uint8_t id) const;                                        // encoder function of slot id
    const ui::Page* target(uint8_t id, uint8_t& param) const;                  // page and parameter showing it (nullptr: none)
};

/* FILE / DRUMKIT: NEW · LOAD · SAVE · CLEAR (tabs 5-8 unused). The selected tab (LEFT / RIGHT, select arrow) shows
   SELECT or the slot (FILE_001 / DRUM_001, UP / DOWN), the others "----------". The select arrow and the slot status
   box stay in the Controller. */

enum FileParamId : uint8_t { FL_NEW = 0, FL_LOAD, FL_SAVE, FL_CLEAR, FL_COUNT };

class FileMenu : public PageMenu {
   public:
    FileMenu(Controller& controller, bool drumkit);
    const ui::ParamDef& def(uint8_t id) const override;
    int16_t get(uint8_t id) const override;
    void set(uint8_t id, int16_t value) override;                           // slots change through the FILE / DRUMKIT keys
    uint8_t format(uint8_t id, int16_t value, char text[11]) const override;

   private:
    bool drumkit_;
};

#endif
