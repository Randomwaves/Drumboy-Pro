#include "MelodicPerformance.h"

namespace melodic {
namespace {

struct ScaleDef {
    const char* name;
    uint8_t semitones[12];
    uint8_t size;
};

// Order follows Scale. The original seven entries keep their knob positions.
constexpr ScaleDef kScales[] = {
    {"CHROMATIC", {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}, 12},
    {"MAJOR", {0, 2, 4, 5, 7, 9, 11}, 7},
    {"MINOR", {0, 2, 3, 5, 7, 8, 10}, 7},
    {"DORIAN", {0, 2, 3, 5, 7, 9, 10}, 7},
    {"MIXOLYD", {0, 2, 4, 5, 7, 9, 10}, 7},
    {"MAJ PENTA", {0, 2, 4, 7, 9}, 5},
    {"MIN PENTA", {0, 3, 5, 7, 10}, 5},
    {"PHRYGIAN", {0, 1, 3, 5, 7, 8, 10}, 7},
    {"LYDIAN", {0, 2, 4, 6, 7, 9, 11}, 7},
    {"LOCRIAN", {0, 1, 3, 5, 6, 8, 10}, 7},
    {"HARM MIN", {0, 2, 3, 5, 7, 8, 11}, 7},
    {"MELOD MIN", {0, 2, 3, 5, 7, 9, 11}, 7},
    {"BLUES", {0, 3, 5, 6, 7, 10}, 6},
    {"ARABIAN", {0, 2, 4, 5, 6, 8, 10}, 7},
    {"ROMANIAN", {0, 2, 3, 6, 7, 9, 10}, 7},
    {"BALINESE", {0, 1, 3, 7, 8}, 5},
    {"HUNGAR 1", {0, 2, 3, 6, 7, 8, 11}, 7},
    {"HUNGAR 2", {0, 3, 4, 6, 7, 9, 10}, 7},
    {"ORIENTAL", {0, 1, 4, 5, 6, 9, 10}, 7},
    {"RAGA TODI", {0, 1, 3, 6, 7, 8, 11}, 7},
    {"CHINESE", {0, 4, 6, 7, 11}, 5},
    {"JAPAN 1", {0, 1, 5, 7, 8}, 5},
    {"JAPAN 2", {0, 2, 3, 7, 8}, 5},
    {"PERSIAN", {0, 1, 4, 5, 6, 8, 11}, 7},
    {"DIMINISHED", {0, 2, 3, 5, 6, 8, 9, 11}, 8},
    {"PHRYG DOM", {0, 1, 4, 5, 7, 8, 10}, 7},
    {"BYZANTINE", {0, 1, 4, 5, 7, 8, 11}, 7},
    {"SPAN PHRYG", {0, 1, 3, 4, 5, 6, 8, 10}, 8},
    {"NEAP MIN", {0, 1, 3, 5, 7, 8, 11}, 7},
    {"NEAP MAJ", {0, 1, 3, 5, 7, 9, 11}, 7},
    {"UKR DORIAN", {0, 2, 3, 6, 7, 9, 10}, 7},
};
static_assert(sizeof(kScales) / sizeof(kScales[0]) == static_cast<uint8_t>(Scale::Harmony),
              "Each fixed scale must have semitone offsets");

constexpr bool validScales() {
    for (const auto& scale : kScales) {
        if (scale.size == 0 || scale.size > 12 || scale.semitones[0] != 0) return false;
        for (unsigned i = 1; i < scale.size; ++i) {
            if (scale.semitones[i] <= scale.semitones[i - 1] || scale.semitones[i] >= 12) return false;
        }
        unsigned length = 0;
        while (scale.name[length] != '\0') ++length;
        if (length == 0 || length > 10) return false;
    }
    return true;
}
static_assert(validScales(), "Scale intervals must ascend within one octave and labels must fit the screen");
constexpr const char* kRoots[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};

int clampInt(int value, int lo, int hi) { return value < lo ? lo : (value > hi ? hi : value); }

int floorDiv(int value, int divisor) {
    int quotient = value / divisor;
    if ((value < 0) && ((value % divisor) != 0)) --quotient;
    return quotient;
}

Note fromMidi(int midi) {
    midi = clampInt(midi, 0, 127);
    Note out;
    out.midi = static_cast<uint8_t>(midi);
    out.synth = static_cast<uint8_t>(clampInt(midi - 36, 0, 60));
    out.sampleTune = static_cast<int8_t>(clampInt(midi - 60, -12, 12));
    return out;
}

Note mapDegrees(const Config& config, uint8_t pad, uint8_t root, const ScaleDef& scale) {
    const int degree = static_cast<int>(pad % kPadCount) + static_cast<int>(config.page) * kPadCount;
    const int scaleOctave = floorDiv(degree, scale.size);
    const int scaleIndex = degree - scaleOctave * scale.size;
    const int base = (static_cast<int>(config.octave) + 1) * 12 + (root % kRootCount);
    return fromMidi(base + scaleOctave * 12 + scale.semitones[scaleIndex]);
}

// Keep the live keyboard and sequenced follower on the same pitches.
const int8_t* harmonyIntervals(const int8_t* chord, HarmonyTones tones) {
    constexpr static int8_t rootFifth[] = {0, 7, -1, -1};
    constexpr static int8_t root[] = {0, -1, -1, -1};
    if (tones == HarmonyTones::RootFifth) return rootFifth;
    if (tones == HarmonyTones::Root) return root;
    return chord;
}

}  // namespace

Note mapPad(const Config& config, uint8_t pad) {
    const auto index = static_cast<uint8_t>(config.scale);
    return mapDegrees(config, pad, config.root, kScales[index < static_cast<uint8_t>(Scale::Harmony) ? index : 0]);
}

Note mapHarmonyPad(const Config& config, uint8_t pad, uint8_t root, const int8_t* chord,
                   HarmonyTones toneSet) {
    const auto* intervals = harmonyIntervals(chord, toneSet);
    if (!intervals) return mapDegrees(config, pad, root, kScales[static_cast<uint8_t>(Scale::Major)]);
    ScaleDef tones{nullptr, {0}, 1};
    for (uint8_t i = 1; i < 4 && intervals[i] > 0 && intervals[i] < 12; ++i)
        tones.semitones[tones.size++] = intervals[i];
    return mapDegrees(config, pad, root, tones);
}

int8_t stepFollowLayer(int8_t current, uint16_t available, uint8_t layerCount, int8_t direction) {
    if (!available || !layerCount || layerCount > 16) return -1;
    const int step = direction < 0 ? -1 : 1;
    int candidate = current >= 0 && current < layerCount ? current : (step < 0 ? 0 : layerCount - 1);
    for (uint8_t i = 0; i < layerCount; ++i) {
        candidate = (candidate + step + layerCount) % layerCount;
        if (available & (1u << candidate)) return static_cast<int8_t>(candidate);
    }
    return -1;
}

int8_t resolveFollowLayer(int8_t current, uint16_t available, uint16_t populated, uint8_t layerCount) {
    if (current >= 0 && current < 16 && current < layerCount && (available & (1u << current))) return current;
    const int8_t preferred = stepFollowLayer(-1, available & populated, layerCount, 1);
    return preferred >= 0 ? preferred : stepFollowLayer(-1, available, layerCount, 1);
}

namespace {
struct ChordStep {
    uint8_t root;
    ProgressionChord chord;
};

struct ProgressionPreset {
    const char* name;
    uint8_t key;
    bool minor;
    ChordStep steps[kProgressionBars];
};

// Roots are semitones from the tonic. Chord qualities use stock Beat chord IDs.
constexpr ChordStep maj(uint8_t root) { return {root, ProgressionChord::Major}; }
constexpr ChordStep min(uint8_t root) { return {root, ProgressionChord::Minor}; }
constexpr ChordStep fifth(uint8_t root) { return {root, ProgressionChord::Fifth}; }
constexpr ChordStep sus(uint8_t root) { return {root, ProgressionChord::Sus4}; }
constexpr ChordStep min7(uint8_t root) { return {root, ProgressionChord::Minor7}; }

constexpr ProgressionPreset kClassic[2][4] = {
    {{"1-5-6-4", 0, false, {maj(0), maj(7), min(9), maj(5)}},
     {"1-4-5-1", 0, false, {maj(0), maj(5), maj(7), maj(0)}},
     {"2-5-1-1", 0, false, {min(2), maj(7), maj(0), maj(0)}},
     {"6-4-1-5", 0, false, {min(9), maj(5), maj(0), maj(7)}}},
    {{"1-6-3-7", 0, true, {min(0), maj(8), maj(3), maj(10)}},
     {"1-4-5-1", 0, true, {min(0), min(5), min(7), min(0)}},
     {"1-7-6-7", 0, true, {min(0), maj(10), maj(8), maj(10)}},
     {"6-7-1-1", 0, true, {maj(8), maj(10), min(0), min(0)}}},
};

constexpr uint8_t kGenrePresetCount = 5;
constexpr ProgressionPreset kGenres[][kGenrePresetCount] = {
    { // Techno
        {"DRIVE", 2, true, {fifth(0), fifth(0), fifth(3), fifth(5)}},
        {"PRESSURE", 5, true, {min(0), fifth(1), min(0), fifth(10)}},
        {"ACID", 9, true, {min(0), min(0), sus(7), maj(7)}},
        {"DUB", 0, true, {min7(0), min7(5), min7(0), sus(7)}},
        {"BEACON", 4, false, {fifth(0), sus(5), fifth(0), sus(7)}},
    },
    { // House
        {"PIANO", 5, false, {maj(0), min7(9), min7(2), sus(7)}},
        {"LIFT", 9, false, {maj(5), maj(7), min(9), maj(0)}},
        {"DEEP", 2, true, {min7(0), min7(7), maj(8), maj(10)}},
        {"JACK", 7, true, {min7(0), maj(5), min7(0), maj(10)}},
        {"SUNROOM", 0, false, {maj(0), min7(4), maj(5), min7(2)}},
    },
    { // Lo-fi
        {"DUST", 0, false, {maj(5), min7(4), min7(2), sus(7)}},
        {"WORN", 10, false, {maj(0), min7(9), min7(4), min7(2)}},
        {"AFTERNO", 5, false, {min7(2), maj(0), min7(9), maj(5)}},
        {"RAIN", 4, true, {min7(0), min7(5), maj(8), sus(7)}},
        {"LATE BUS", 9, true, {min7(0), maj(3), min7(5), maj(7)}},
    },
    { // Synthwave
        {"NEON", 4, true, {min(0), maj(8), maj(3), sus(10)}},
        {"OUTRUN", 9, true, {min(0), maj(3), maj(10), maj(8)}},
        {"CHASE", 6, true, {fifth(0), fifth(10), fifth(8), maj(7)}},
        {"SKYLINE", 2, false, {maj(0), min(4), min(9), sus(5)}},
        {"LASER", 0, true, {min(0), maj(8), min(5), maj(7)}},
    },
    { // Ambient
        {"HALO", 2, false, {sus(0), maj(0), min7(9), sus(5)}},
        {"DRIFT", 9, true, {min7(0), sus(0), maj(8), min7(5)}},
        {"TIDELINE", 7, false, {fifth(0), sus(2), maj(5), sus(0)}},
        {"CLOUD", 4, true, {min7(0), maj(10), sus(8), sus(10)}},
        {"FIRST LT", 5, false, {maj(0), min7(4), sus(5), sus(0)}},
    },
    { // Hip-hop
        {"CORNER", 5, true, {min7(0), min7(0), maj(8), min7(5)}},
        {"HEADNOD", 0, true, {min(0), maj(10), maj(8), maj(7)}},
        {"SOUL CUT", 3, false, {maj(0), min7(2), min7(4), maj(5)}},
        {"LOW END", 6, true, {fifth(0), fifth(8), min(0), fifth(7)}},
        {"GOLD", 10, false, {min7(9), maj(5), min7(2), maj(0)}},
    },
};

constexpr const char* kBankNames[] = {"CLASSIC", "TECHNO", "HOUSE", "LO-FI", "SYNTHWAVE", "AMBIENT", "HIP-HOP"};
static_assert(sizeof(kGenres) / sizeof(kGenres[0]) + 1 == static_cast<uint8_t>(ProgressionBank::Count),
              "Each genre needs a preset bank");
static_assert(sizeof(kBankNames) / sizeof(kBankNames[0]) == static_cast<uint8_t>(ProgressionBank::Count),
              "Each bank needs a name");

constexpr bool validGenreFilters() {
    for (const auto& bank : kGenres) {
        bool major = false;
        bool minor = false;
        for (const auto& preset : bank) {
            major |= !preset.minor;
            minor |= preset.minor;
        }
        if (!major || !minor) return false;
    }
    return true;
}
static_assert(validGenreFilters(), "Each genre needs both major and minor presets");

bool isClassic(const Progression& progression) {
    return progression.bank == ProgressionBank::Classic;
}

const ProgressionPreset* genrePresets(const Progression& progression) {
    return kGenres[static_cast<uint8_t>(progression.bank) - 1];
}

const ProgressionPreset& selectedPreset(const Progression& progression) {
    if (isClassic(progression)) return kClassic[progression.minor][progression.preset];
    return genrePresets(progression)[progression.preset];
}

struct PresetChoices {
    uint8_t indices[kGenrePresetCount];
    uint8_t count = 0;
};

PresetChoices matchingPresets(const Progression& progression) {
    PresetChoices choices{};
    const auto* presets = genrePresets(progression);
    for (uint8_t i = 0; i < kGenrePresetCount; ++i) {
        if (progression.filter == ProgressionFilter::Any ||
            presets[i].minor == (progression.filter == ProgressionFilter::Minor)) {
            choices.indices[choices.count++] = i;
        }
    }
    return choices;
}

void selectPreset(Progression& progression, uint8_t index) {
    progression.preset = index;
    if (!isClassic(progression) && !progression.keyEdited) progression.key = selectedPreset(progression).key;
}

int stepIndex(int index, int count, int8_t direction) {
    return (index + count + (direction < 0 ? -1 : 1)) % count;
}
}  // namespace

void stepProgressionKey(Progression& progression, int8_t direction) {
    progression.key = stepIndex(progression.key, kRootCount, direction);
    progression.keyEdited = true;
}

void stepProgressionScale(Progression& progression, int8_t direction) {
    if (isClassic(progression)) {
        progression.minor = !progression.minor;
        progression.preset = 0;
        return;
    }
    progression.filter = static_cast<ProgressionFilter>(
        stepIndex(static_cast<int>(progression.filter), 3, direction));
    progression.shuffled = false;
    const auto choices = matchingPresets(progression);
    for (uint8_t i = 0; i < choices.count; ++i) {
        if (choices.indices[i] == progression.preset) return;
    }
    selectPreset(progression, choices.indices[0]);
}

void stepProgressionPreset(Progression& progression, int8_t direction, uint32_t (*random)()) {
    if (isClassic(progression)) {
        progression.preset = stepIndex(progression.preset, 4, direction);
        return;
    }

    const auto choices = matchingPresets(progression);
    uint8_t position = choices.count;  // Shuffle is the final entry.
    if (!progression.shuffled) {
        for (uint8_t i = 0; i < choices.count; ++i) {
            if (choices.indices[i] == progression.preset) position = i;
        }
    }
    position = stepIndex(position, choices.count + 1, direction);
    progression.shuffled = position == choices.count;
    if (!progression.shuffled) {
        selectPreset(progression, choices.indices[position]);
        return;
    }

    PresetChoices shuffle{};
    for (uint8_t i = 0; i < choices.count; ++i) {
        const uint8_t index = choices.indices[i];
        if (index != progression.lastShuffle && index != progression.preset) shuffle.indices[shuffle.count++] = index;
    }
    if (shuffle.count == 0) {
        for (uint8_t i = 0; i < choices.count; ++i) {
            const uint8_t index = choices.indices[i];
            if (index != progression.preset) shuffle.indices[shuffle.count++] = index;
        }
    }
    if (shuffle.count != 0) selectPreset(progression, shuffle.indices[random() % shuffle.count]);
    progression.lastShuffle = progression.preset;
}

void stepProgressionBank(Progression& progression, int8_t direction) {
    progression.bank = static_cast<ProgressionBank>(
        stepIndex(static_cast<int>(progression.bank), static_cast<int>(ProgressionBank::Count), direction));
    progression.filter = ProgressionFilter::Any;
    progression.shuffled = false;
    progression.lastShuffle = 0xff;
    selectPreset(progression, 0);
}

const char* progressionBankName(ProgressionBank bank) {
    return kBankNames[static_cast<uint8_t>(bank)];
}

const char* progressionScaleName(const Progression& progression) {
    const bool minor = selectedPreset(progression).minor;
    if (isClassic(progression) || progression.filter != ProgressionFilter::Any) return minor ? "NAT MINOR" : "MAJOR";
    return minor ? "AUTO MINOR" : "AUTO MAJOR";
}

const char* progressionName(const Progression& progression) {
    return selectedPreset(progression).name;
}

ProgressionStep progressionStep(const Progression& progression, uint8_t bar) {
    const auto& step = selectedPreset(progression).steps[bar % kProgressionBars];
    return {static_cast<uint8_t>(48 + progression.key % kRootCount + step.root), step.chord};
}

void HarmonyPreview::consider(uint16_t tick, uint16_t position, uint16_t candidate) {
    if (candidate && (tick <= position || (allowFuture && step == 0))) step = candidate;
}

void encodeFollowRoute(uint8_t* bytes, const FollowRoute& route) {
    if (route.source < 0 && route.policy == FollowPolicy::AsWritten && route.tones == HarmonyTones::Chord) return;
    bytes[0] = 'M';
    bytes[1] = 'H';
    bytes[2] = 1;
    bytes[3] = route.source + 1;  // 0 = no source
    bytes[4] = static_cast<uint8_t>(route.policy);
    bytes[5] = static_cast<uint8_t>(route.tones);
}

FollowRoute decodeFollowRoute(const uint8_t* bytes, uint8_t layer, uint8_t layerCount) {
    if (bytes[0] != 'M' || bytes[1] != 'H' || bytes[2] != 1 ||
        bytes[3] > layerCount || bytes[3] == layer + 1 ||
        bytes[4] >= static_cast<uint8_t>(FollowPolicy::Count) ||
        bytes[5] >= static_cast<uint8_t>(HarmonyTones::Count)) return {};
    return {static_cast<int8_t>(bytes[3] - 1), static_cast<FollowPolicy>(bytes[4]),
            static_cast<HarmonyTones>(bytes[5])};
}

int followNote(uint8_t note, uint16_t guide, const int8_t* chord, FollowPolicy policy, HarmonyTones toneSet) {
    if (policy == FollowPolicy::AsWritten) return note;
    if (note > 60) return -1;
    if (!(guide & 0x7f)) return note;
    const int root = ((guide & 0x7f) - 1) % 12;
    uint16_t mask = 0;
    const auto* intervals = harmonyIntervals(chord, toneSet);
    if (intervals) {
        for (int i = 0; i < 4 && intervals[i] >= 0; ++i)
            mask |= 1u << ((root + intervals[i]) % 12);
    } else {
        const auto& major = kScales[static_cast<uint8_t>(Scale::Major)];
        for (uint8_t i = 0; i < major.size; ++i)
            mask |= 1u << ((root + major.semitones[i]) % 12);
    }
    const auto matches = [mask](int value) {
        return value >= 0 && value <= 60 && (mask & (1u << (value % 12)));
    };
    if (matches(note)) return note;
    if (policy == FollowPolicy::MatchOnly) return -1;
    const bool allowDown = policy != FollowPolicy::SnapUp;
    const bool allowUp = policy != FollowPolicy::SnapDown;
    for (int distance = 1; distance < 12; ++distance) {
        if (allowDown && matches(note - distance)) return note - distance;
        if (allowUp && matches(note + distance)) return note + distance;
    }
    return -1;
}

const char* harmonyChordLabel(uint8_t chord) {
    constexpr const char* names[] = {" SCL", "MAJ", "MIN", "OCT", "5TH", "SUS4", "MIN7"};
    return names[chord < sizeof(names) / sizeof(names[0]) ? chord : 0];
}

Note mapMidi(uint8_t midiNote) { return fromMidi(midiNote); }

bool inPlayableRange(const Note& note, bool melodicSynth) {
    if (melodicSynth) return note.midi >= 36 && note.midi <= 96;
    return note.midi >= 48 && note.midi <= 72;
}

RecordPosition quantizeRecord(uint16_t tick, uint16_t grid, uint16_t songEnd,
                              uint16_t loopStart, uint16_t loopEnd, bool playing) {
    const uint32_t snapped = grid ? ((uint32_t(tick) + grid / 2) / grid) * grid : tick;
    if (tick < loopEnd && snapped >= loopEnd) return {loopStart, playing};
    if (tick >= loopStart && tick < loopEnd && snapped < loopStart) return {loopStart, false};
    return {snapped < songEnd ? static_cast<uint16_t>(snapped) : uint16_t(0), false};
}

bool MidiHitQueue::push(MidiHit hit) {
    if (count_ == capacity) return false;
    hits_[(head_ + count_) % capacity] = hit;
    ++count_;
    return true;
}

bool MidiHitQueue::pop(MidiHit& hit) {
    if (count_ == 0) return false;
    hit = hits_[head_];
    head_ = (head_ + 1) % capacity;
    --count_;
    return true;
}

void stepRoot(Config& config, int8_t direction) {
    config.root = static_cast<uint8_t>((config.root + kRootCount + (direction >= 0 ? 1 : -1)) % kRootCount);
}

void stepScale(Config& config, int8_t direction) {
    const int count = static_cast<int>(Scale::Count);
    int value = static_cast<int>(config.scale) + (direction >= 0 ? 1 : -1);
    if (value < 0) value = count - 1;
    if (value >= count) value = 0;
    config.scale = static_cast<Scale>(value);
}

void stepOctave(Config& config, int8_t direction) {
    config.octave = static_cast<int8_t>(clampInt(config.octave + (direction >= 0 ? 1 : -1), kMinOctave, kMaxOctave));
}

void stepPage(Config& config, int8_t direction) {
    config.page = static_cast<int8_t>(clampInt(config.page + (direction >= 0 ? 1 : -1), kMinPage, kMaxPage));
}

const char* scaleName(Scale scale) {
    const uint8_t index = static_cast<uint8_t>(scale);
    if (scale == Scale::Harmony) return "HARMONY";
    return kScales[index < static_cast<uint8_t>(Scale::Harmony) ? index : 0].name;
}

const char* rootName(uint8_t root) { return kRoots[root % kRootCount]; }

}  // namespace melodic
