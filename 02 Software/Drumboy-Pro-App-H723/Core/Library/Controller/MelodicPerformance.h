#pragma once

#include <stdint.h>

namespace melodic {

enum class Scale : uint8_t {
    Chromatic = 0,
    Major,
    NaturalMinor,
    Dorian,
    Mixolydian,
    MajorPentatonic,
    MinorPentatonic,
    Phrygian,
    Lydian,
    Locrian,
    HarmonicMinor,
    MelodicMinor,
    Blues,
    Arabian,
    Romanian,
    Balinese,
    HungarianMinor,
    HungarianMajor,
    Oriental,
    RagaTodi,
    Chinese,
    JapaneseIn,
    Hirajoshi,
    Persian,
    Diminished,
    PhrygianDominant,
    Byzantine,
    SpanishPhrygian,
    NeapolitanMinor,
    NeapolitanMajor,
    UkrainianDorian,
    Harmony,
    Count
};

struct Config {
    bool active = false;
    uint8_t root = 0;       // C = 0 .. B = 11
    Scale scale = Scale::Chromatic;
    int8_t octave = 4;      // scientific pitch notation; C4 = MIDI 60
    int8_t page = 0;        // ten keys per page
    int8_t followLayer = -1;
};

struct Note {
    uint8_t midi;           // 0 .. 127
    uint8_t synth;          // Drumboy's C2 .. C7 representation (0 .. 60)
    int8_t sampleTune;      // stock per-beat sample/drum range (-12 .. +12)
};

struct RecordPosition {
    uint16_t tick;
    bool wrapped;
};

RecordPosition quantizeRecord(uint16_t tick, uint16_t grid, uint16_t songEnd,
                              uint16_t loopStart, uint16_t loopEnd, bool playing);

struct MidiHit {
    uint8_t layer;
    uint8_t pitch;
    RecordPosition position = {};
    uint32_t bankEpoch = 0;
    uint32_t sequenceTick = 0;
    bool record = false;
    uint8_t bank = 0;
};

// UART and main-loop callers serialize push/pop by masking interrupts in main.
class MidiHitQueue {
public:
    static constexpr uint8_t capacity = 16;
    bool push(MidiHit hit);
    bool pop(MidiHit& hit);
    void clear() { head_ = 0; count_ = 0; }

private:
    MidiHit hits_[capacity] = {};
    uint8_t head_ = 0;
    uint8_t count_ = 0;
};

constexpr uint8_t kPadCount = 10;
constexpr uint8_t kRootCount = 12;
constexpr int8_t kMinOctave = 2;
constexpr int8_t kMaxOctave = 6;
constexpr int8_t kMinPage = -4;
constexpr int8_t kMaxPage = 4;

enum class HarmonyTones : uint8_t { Chord, RootFifth, Root, Count };

Note mapPad(const Config& config, uint8_t pad);
Note mapHarmonyPad(const Config& config, uint8_t pad, uint8_t root, const int8_t* chord,
                   HarmonyTones tones = HarmonyTones::Chord);
int8_t stepFollowLayer(int8_t current, uint16_t available, uint8_t layerCount, int8_t direction);
int8_t resolveFollowLayer(int8_t current, uint16_t available, uint16_t populated, uint8_t layerCount);

constexpr uint8_t kProgressionBars = 4;
enum class ProgressionBank : uint8_t { Classic, Techno, House, LoFi, Synthwave, Ambient, HipHop, Count };
enum class ProgressionFilter : uint8_t { Any, Major, Minor };
enum class ProgressionChord : uint8_t { Major = 0, Minor = 1, Fifth = 3, Sus4 = 4, Minor7 = 5 };
struct Progression {
    uint8_t key = 0;
    bool minor = false;
    uint8_t preset = 0;
    uint8_t arp = 1;
    ProgressionBank bank = ProgressionBank::Classic;
    ProgressionFilter filter = ProgressionFilter::Any;
    bool keyEdited = false;
    bool shuffled = false;
    uint8_t lastShuffle = 0xff;
};
enum class FollowPolicy : uint8_t { AsWritten, Nearest, MatchOnly, SnapUp, SnapDown, Count };

struct FollowRoute {
    int8_t source = -1;
    FollowPolicy policy = FollowPolicy::AsWritten;
    HarmonyTones tones = HarmonyTones::Chord;
};

// Optional route data in the unused tail of a V1.10 project's layer extension.
constexpr unsigned kStoredFollowRouteSize = 6;
void encodeFollowRoute(uint8_t* bytes, const FollowRoute& route);
FollowRoute decodeFollowRoute(const uint8_t* bytes, uint8_t layer, uint8_t layerCount);

// Returns a synth note index or -1 for a rest.
int followNote(uint8_t note, uint16_t guide, const int8_t* chord, FollowPolicy policy,
               HarmonyTones tones = HarmonyTones::Chord);

struct ProgressionStep {
    uint8_t midi;
    ProgressionChord chord;
};
void stepProgressionKey(Progression& progression, int8_t direction);
void stepProgressionScale(Progression& progression, int8_t direction);
void stepProgressionPreset(Progression& progression, int8_t direction, uint32_t (*random)());
void stepProgressionBank(Progression& progression, int8_t direction);
const char* progressionBankName(ProgressionBank bank);
const char* progressionScaleName(const Progression& progression);
const char* progressionName(const Progression& progression);
ProgressionStep progressionStep(const Progression& progression, uint8_t bar);

struct HarmonyPreview {
    // Candidates arrive in ascending swung time. Only stopped audition may use a future step.
    bool allowFuture = true;
    void consider(uint16_t tick, uint16_t position, uint16_t step);
    uint16_t step = 0;
};

const char* harmonyChordLabel(uint8_t chord);
Note mapMidi(uint8_t midiNote);
bool inPlayableRange(const Note& note, bool melodicSynth);
void stepRoot(Config& config, int8_t direction);
void stepScale(Config& config, int8_t direction);
void stepOctave(Config& config, int8_t direction);
void stepPage(Config& config, int8_t direction);
const char* scaleName(Scale scale);
const char* rootName(uint8_t root);

}  // namespace melodic
