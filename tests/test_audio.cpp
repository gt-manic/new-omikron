#include <doctest/doctest.h>

#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "audio/adp_stream.h"
#include "audio/adpcm.h"
#include "audio/sound_device.h"
#include "core/game_files.h"
#include "formats/scx.h"
#include "formats/wav.h"
#include "game/game_audio.h"
#include "game/ui_objects.h"

using namespace omikron;

namespace {

uint64_t fnv(const void* p, size_t n) {
  uint64_t h = 0xCBF29CE484222325ULL;
  const auto* b = static_cast<const uint8_t*>(p);
  for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 0x100000001B3ULL;
  return h;
}

std::vector<std::string> split(const std::string& s, char sep) {
  std::vector<std::string> out;
  std::string cur;
  std::istringstream in(s);
  while (std::getline(in, cur, sep)) out.push_back(cur);
  if (!s.empty() && s.back() == sep) out.emplace_back();
  return out;
}

std::vector<long long> ints(const std::string& s) {
  std::vector<long long> v;
  if (s.empty()) return v;
  for (const auto& x : split(s, ',')) v.push_back(std::stoll(x));
  return v;
}

std::vector<uint8_t> hex(const std::string& s) {
  std::vector<uint8_t> v(s.size() / 2);
  for (size_t i = 0; i < v.size(); ++i) v[i] = static_cast<uint8_t>(std::stoul(s.substr(2 * i, 2), nullptr, 16));
  return v;
}

template <class T>
std::string why(const Result<T>& r) {
  return r.ok() ? std::string() : r.error();
}

std::string hex64(uint64_t h) {
  char b[17];
  std::snprintf(b, sizeof b, "%016llx", static_cast<unsigned long long>(h));
  return b;
}

// Replays a sequence of requests on a stream; same format as the generator's `stream_case`: "return,produced,FNV" per request.
std::string replay(audio::AdpStream& s, const std::vector<long long>& requests) {
  std::string out;
  for (long long req : requests) {
    std::vector<int16_t> buf(static_cast<size_t>(req) / 2 + 2, 0);
    auto r = s.decode(buf.data(), static_cast<uint32_t>(req));
    REQUIRE_MESSAGE(r.ok(), why(r));
    if (!out.empty()) out += ';';
    out += "1," + std::to_string(r.value()) + "," + hex64(fnv(buf.data(), r.value()));
    if (r.value() < static_cast<uint32_t>(req)) break;
  }
  return out;
}

void put32(std::vector<uint8_t>& v, uint32_t x) {
  for (int i = 0; i < 4; ++i) v.push_back(static_cast<uint8_t>(x >> (8 * i)));
}
void put16(std::vector<uint8_t>& v, uint16_t x) {
  v.push_back(static_cast<uint8_t>(x));
  v.push_back(static_cast<uint8_t>(x >> 8));
}

// A PCM WAV: `fmtSize` 16 or 18 (with `cbSize` = `cb`), an optional `junk` chunk before `data`.
std::vector<uint8_t> wavFile(uint32_t fmtSize, uint16_t cb, bool junk, uint16_t tag = 1) {
  std::vector<uint8_t> f;
  for (char c : std::string("RIFF")) f.push_back(static_cast<uint8_t>(c));
  put32(f, 0);
  for (char c : std::string("WAVEfmt ")) f.push_back(static_cast<uint8_t>(c));
  put32(f, fmtSize);
  put16(f, tag);
  put16(f, 1);
  put32(f, 22050);
  put32(f, 44100);
  put16(f, 2);
  put16(f, 16);
  if (fmtSize == 18) put16(f, cb);
  if (junk) {
    for (char c : std::string("LIST")) f.push_back(static_cast<uint8_t>(c));
    put32(f, 3);
    f.push_back(1), f.push_back(2), f.push_back(3);
  }
  for (char c : std::string("data")) f.push_back(static_cast<uint8_t>(c));
  put32(f, 4);
  f.push_back(0x10), f.push_back(0x20), f.push_back(0x30), f.push_back(0x40);
  return f;
}

}  // namespace

TEST_CASE("ADPCM: decoders and streams match the original machine code (tools/gen_adpcm_golden.py)") {
  std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/adpcm_golden.tsv");
  REQUIRE(in.good());
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  std::string line;
  int checked = 0, corpus = 0;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    const auto f = split(line, '\t');
    const std::string& kind = f[0];
    CAPTURE(kind);
    CAPTURE(f[1]);
    if (kind == "ima_mono" || kind == "ima_stereo") {
      auto src = hex(f[2]);
      src.resize(src.size() + 64, 0);
      const auto st = ints(f[3]);
      audio::ImaState s;
      s.sample[0] = static_cast<int16_t>(st[0]), s.index[0] = static_cast<int8_t>(st[1]), s.sample[1] = static_cast<int16_t>(st[2]), s.index[1] = static_cast<int8_t>(st[3]);
      s.lowNibble = static_cast<uint32_t>(st[4]), s.held = static_cast<int32_t>(st[5]), s.bytesRead = static_cast<uint32_t>(st[6]), s.bytesOut = static_cast<uint32_t>(st[7]);
      const uint32_t outBytes = static_cast<uint32_t>(std::stoul(f[4]));
      std::vector<int16_t> out(outBytes / 2 + 4, 0);
      const uint8_t* p = src.data();
      if (kind == "ima_mono")
        audio::decodeImaMono(p, out.data(), outBytes, s);
      else
        audio::decodeImaStereo(p, out.data(), outBytes, s);
      CHECK(static_cast<long long>(p - src.data()) == std::stoll(f[5]));
      CHECK(hex64(fnv(out.data(), std::stoul(f[6]))) == f[7]);
      const auto fin = ints(f[8]);
      CHECK(s.sample[0] == fin[0]);
      CHECK(s.index[0] == fin[1]);
      CHECK(s.sample[1] == fin[2]);
      CHECK(s.index[1] == fin[3]);
      CHECK(s.lowNibble == fin[4]);
      CHECK(s.held == fin[5]);
      CHECK(s.bytesRead == fin[6]);
      CHECK(s.bytesOut == fin[7]);
    } else if (kind == "filter_mono" || kind == "filter_stereo") {
      // The original still reads a byte at position 1 mod 4 of the stereo block once the allowed input is used up (the budget
      // goes to -1 and never stops); memory past the input is 0 in the emulator, hence the large padding.
      auto src = hex(f[2]);
      src.resize(src.size() + 60000, 0);
      const auto st = ints(f[3]);
      audio::FilterState s;
      s.counter = static_cast<uint32_t>(st[0]);
      s.prev1[0] = static_cast<int32_t>(st[1]), s.prev1[1] = static_cast<int32_t>(st[2]), s.prev2[0] = static_cast<int32_t>(st[3]), s.prev2[1] = static_cast<int32_t>(st[4]);
      s.shift[0] = static_cast<uint32_t>(st[5]), s.shift[1] = static_cast<uint32_t>(st[6]), s.filter[0] = static_cast<uint32_t>(st[7]), s.filter[1] = static_cast<uint32_t>(st[8]);
      s.held[0] = static_cast<uint32_t>(st[9]), s.held[1] = static_cast<uint32_t>(st[10]);
      int32_t outBytes = std::stoi(f[4]), inBytes = std::stoi(f[5]);
      std::vector<int16_t> out(200000, 0);
      const uint8_t* p = src.data();
      int16_t* o = out.data();
      const bool ok = kind == "filter_mono" ? audio::decodeFilterMono(p, o, outBytes, inBytes, s) : audio::decodeFilterStereo(p, o, outBytes, inBytes, s);
      CHECK(ok);
      CHECK(static_cast<long long>(p - src.data()) == std::stoll(f[6]));
      const size_t written = static_cast<size_t>(reinterpret_cast<uint8_t*>(o) - reinterpret_cast<uint8_t*>(out.data()));
      CHECK(static_cast<long long>(written) == std::stoll(f[7]));
      CHECK(hex64(fnv(out.data(), written)) == f[8]);
      CHECK(outBytes == std::stoi(f[9]));
      CHECK(inBytes == std::stoi(f[10]));
      const auto fin = ints(f[11]);
      CHECK(s.counter == static_cast<uint32_t>(fin[0]));
      CHECK(s.prev1[0] == fin[1]);
      CHECK(s.prev1[1] == fin[2]);
      CHECK(s.prev2[0] == fin[3]);
      CHECK(s.prev2[1] == fin[4]);
      CHECK(s.shift[0] == static_cast<uint32_t>(fin[5]));
      CHECK(s.shift[1] == static_cast<uint32_t>(fin[6]));
      CHECK(s.filter[0] == static_cast<uint32_t>(fin[7]));
      CHECK(s.filter[1] == static_cast<uint32_t>(fin[8]));
      CHECK(s.held[0] == static_cast<uint32_t>(fin[9]));
      CHECK(s.held[1] == static_cast<uint32_t>(fin[10]));
    } else if (kind == "stream") {
      auto data = std::make_shared<const std::vector<uint8_t>>(hex(f[2]));
      audio::AdpStream::Config cfg;
      cfg.channels = static_cast<uint32_t>(std::stoul(f[3]));
      auto s = audio::AdpStream::open(data, cfg, static_cast<uint32_t>(std::stoul(f[4])));
      REQUIRE(s.ok());
      CHECK(replay(s.value(), ints(f[5])) == f[6]);
      const auto fin = ints(f[7]);
      const auto c = s.value().counters();
      for (size_t i = 0; i < 5; ++i) CHECK(c[i] == static_cast<uint32_t>(fin[i]));
    } else if (kind == "corpus") {
      if (!gameDir) continue;
      const GameFiles files(gameDir);
      auto bytes = files.read(f[2]);
      REQUIRE(bytes.ok());
      bytes.value().resize(60000);
      audio::AdpStream::Config cfg;
      cfg.channels = static_cast<uint32_t>(std::stoul(f[3]));
      auto s = audio::AdpStream::open(std::make_shared<const std::vector<uint8_t>>(std::move(bytes.value())), cfg);
      REQUIRE(s.ok());
      CHECK(replay(s.value(), ints(f[4])) == f[5]);
      const auto fin = ints(f[6]);
      const auto c = s.value().counters();
      for (size_t i = 0; i < 4; ++i) CHECK(c[i + 1] == static_cast<uint32_t>(fin[i]));
      ++corpus;
    } else {
      FAIL("ligne inconnue");
    }
    ++checked;
  }
  CHECK(checked >= 112);
  if (gameDir) CHECK(corpus == 6);
}

TEST_CASE("ADP stream: output rate, 8 s buffer, end of stream") {
  // A mode 1 stereo stream: one 10-byte frame (10 stereo samples), no tracks or vertices.
  std::vector<uint8_t> f;
  put32(f, 1u << 24 | 10);
  put32(f, 0), put32(f, 1), put32(f, 0);
  for (int i = 0; i < 10; ++i) f.push_back(static_cast<uint8_t>(0x71 + i));
  auto s = audio::AdpStream::open(std::make_shared<const std::vector<uint8_t>>(f), audio::AdpStream::kMusic);
  REQUIRE(s.ok());
  CHECK(s.value().outputRate() == 22050);
  CHECK(s.value().ringBytes() == 22050 * 4 * 8);
  // The original's estimate counts 0xC motion bytes per frame even without a track: (26 - 16) / (10 + 0xC) = 0 (also what it
  // gives for every music track).
  CHECK(s.value().frameCount() == 0);
  std::vector<int16_t> out(64, 0);
  auto r = s.value().decode(out.data(), 100);
  REQUIRE(r.ok());
  CHECK(r.value() == 40);  // 10 bytes x 4
  CHECK(s.value().framesDecoded() == 1);
  r = s.value().decode(out.data(), 100);
  REQUIRE(r.ok());
  CHECK(r.value() == 0);
  // Rewind: same output.
  std::vector<int16_t> again(64, 0);
  s.value().reset();
  r = s.value().decode(again.data(), 100);
  REQUIRE(r.ok());
  s.value().reset();
  std::vector<int16_t> first(64, 0);
  REQUIRE(s.value().decode(first.data(), 40).ok());
  CHECK(again == first);
  // A last motion frame without audio (100 `MORPH` files): the stream stops instead of looping forever.
  std::vector<uint8_t> v;
  put32(v, 0u << 24 | 4);
  put32(v, 1), put32(v, 0), put32(v, 0);
  for (int k = 0; k < 2; ++k) {
    v.insert(v.end(), 0x18, 0);
    if (k == 0) v.insert(v.end(), {0x12, 0x34, 0x56, 0x78});
  }
  auto vs = audio::AdpStream::open(std::make_shared<const std::vector<uint8_t>>(v), audio::AdpStream::kVoice);
  REQUIRE(vs.ok());
  r = vs.value().decode(out.data(), 100);
  REQUIRE(r.ok());
  CHECK(r.value() == 32);  // 4 bytes x 8
  CHECK(vs.value().framesDecoded() == 1);
  r = vs.value().decode(out.data(), 100);
  REQUIRE(r.ok());
  CHECK(r.value() == 0);
  // Modes 2 and 3 output at 21,600 Hz.
  f[3] = 2;
  auto m2 = audio::AdpStream::open(std::make_shared<const std::vector<uint8_t>>(f), audio::AdpStream::kVoice);
  REQUIRE(m2.ok());
  CHECK(m2.value().outputRate() == 21600);
}

TEST_CASE("WAV: header, padding word, skipped chunks, rejections") {
  for (bool junk : {false, true}) {
    for (int variant = 0; variant < 2; ++variant) {
      const auto file = variant == 0 ? wavFile(16, 0, junk) : wavFile(18, 0, junk);
      auto w = formats::parseWav(file);
      REQUIRE_MESSAGE(w.ok(), why(w));
      CHECK(w.value().channels == 1);
      CHECK(w.value().samplesPerSec == 22050);
      CHECK(w.value().bitsPerSample == 16);
      REQUIRE(w.value().data.size() == 4);
      CHECK(w.value().data[0] == 0x10);
      CHECK(w.value().data[3] == 0x40);
    }
  }
  // An 18-byte `fmt ` with non-zero `cbSize`: the original takes it for the next chunk start and fails later.
  CHECK_FALSE(formats::parseWav(wavFile(18, 2, false)).ok());
  CHECK(formats::parseWav(wavFile(16, 0, false, 2)).error() == "bad wav format !");
  auto truncated = wavFile(16, 0, false);
  truncated.pop_back();
  CHECK(formats::parseWav(truncated).error() == "read error in wave file !");
  CHECK_FALSE(formats::parseWav(std::vector<uint8_t>()).ok());
}

TEST_CASE("Audio: every game sound and stream decodes") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  int wavs = 0;
  for (const char* dir : {"SOUNDS", "I2D/sounds"}) {
    auto names = files.list(dir);
    REQUIRE(names.ok());
    for (const auto& n : names.value()) {
      if (n.size() < 4 || (n.substr(n.size() - 4) != ".wav" && n.substr(n.size() - 4) != ".WAV")) continue;
      auto bytes = files.read(std::string(dir) + "/" + n);
      REQUIRE(bytes.ok());
      auto w = formats::parseWav(bytes.value());
      CAPTURE(n);
      REQUIRE_MESSAGE(w.ok(), why(w));
      CHECK(w.value().bitsPerSample == 16);
      CHECK(w.value().data.size() % w.value().blockAlign == 0);
      ++wavs;
    }
  }
  CHECK(wavs == 63);

  // WAV chunks of scripted scenes (`LoadWavFromFileHandle` reads from the start of the chunk data).
  auto scxNames = files.list("SCPTDATA");
  REQUIRE(scxNames.ok());
  int blocks = 0;
  for (const auto& n : scxNames.value()) {
    if (n.size() < 4 || (n.substr(n.size() - 4) != ".scx" && n.substr(n.size() - 4) != ".SCX")) continue;
    auto bytes = files.read("SCPTDATA/" + n);
    REQUIRE(bytes.ok());
    auto scx = formats::parseScx(bytes.value());
    REQUIRE(scx.ok());
    for (const auto& b : scx.value().blocks) {
      if (b.kind != formats::ScxBlock::Kind::Wav) continue;
      auto w = formats::parseWav(std::span<const uint8_t>(bytes.value()).subspan(b.dataOffset, b.size));
      CAPTURE(n);
      REQUIRE_MESSAGE(w.ok(), why(w));
      CHECK(w.value().bitsPerSample == 16);
      ++blocks;
    }
  }
  MESSAGE(blocks << " WAV chunks in SCX files");
  CHECK(blocks > 0);

  // Streams: decoded to the end, the output is exactly frames x frame size x expansion.
  int streams = 0;
  for (const char* dir : {"TRACKS", "VOICEOFF", "MORPH"}) {
    auto names = files.list(dir);
    REQUIRE(names.ok());
    for (const auto& n : names.value()) {
      auto bytes = files.read(std::string(dir) + "/" + n);
      REQUIRE(bytes.ok());
      const uint32_t word0 = bytes.value()[0] | bytes.value()[1] << 8 | bytes.value()[2] << 16 | static_cast<uint32_t>(bytes.value()[3]) << 24;
      const bool music = std::string(dir) == "TRACKS";
      auto s = audio::AdpStream::open(std::make_shared<const std::vector<uint8_t>>(std::move(bytes.value())), music ? audio::AdpStream::kMusic : audio::AdpStream::kVoice);
      CAPTURE(n);
      REQUIRE(s.ok());
      std::vector<int16_t> buf(0x8000);
      uint64_t total = 0;
      for (;;) {
        auto r = s.value().decode(buf.data(), 0x10000);
        if (!r.ok() && std::string(dir) == "MORPH") break;  // a truncated last motion frame ends the stream
        REQUIRE_MESSAGE(r.ok(), why(r));
        total += r.value();
        if (r.value() < 0x10000) break;
      }
      const uint32_t mode = word0 >> 24;
      const bool stereo = mode == 1 || mode == 3 || (mode == 0 && music);  // mode 0 keeps the configured channels
      const uint32_t expand = stereo ? 4 : 8;
      CHECK(s.value().framesDecoded() >= 1);
      CHECK(total == uint64_t{s.value().framesDecoded()} * (word0 & 0xFFFFFF) * expand);
      ++streams;
    }
  }
  CHECK(streams == 162 + 777);
}

TEST_CASE("Software 3D voices: volume, pan and frequency match the machine code (tools/gen_sound3d_golden.py)") {
  std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/sound3d_golden.tsv");
  REQUIRE(in.good());
  std::string line;
  int cases = 0, voices = 0;
  auto floats = [](const std::string& s) {
    std::vector<float> v;
    for (const auto& x : split(s, ',')) v.push_back(std::stof(x));
    return v;
  };
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    const auto f = split(line, '\t');
    CAPTURE(f[0]);
    audio::SoundDevice dev;
    dev.set3dMode(false);
    dev.setAllVoiceVolume(static_cast<uint32_t>(-std::stoi(f[1]) / 100));
    REQUIRE(dev.voiceVolume() == std::stoi(f[1]));
    auto listener = [&](const std::string& pos, const std::string& front) {
      audio::SoundDevice::Listener l;
      const auto p = floats(pos), fr = floats(front);
      for (int k = 0; k < 3; ++k) l.position[k] = p[static_cast<size_t>(k)], l.front[k] = fr[static_cast<size_t>(k)];
      dev.setListener(l);
    };
    listener(f[2], f[3]);
    const auto list = split(f[6], ';');
    std::vector<std::vector<float>> vals;
    auto params = [](const std::vector<float>& v, size_t at) {
      audio::SoundDevice::Voice3dParams p;
      for (size_t k = 0; k < 3; ++k) p.position[k] = v[at + k], p.velocity[k] = v[at + 3 + k];
      p.minDistance = v[at + 6];
      p.maxDistance = v[at + 7];
      return p;
    };
    for (size_t i = 0; i < list.size(); ++i) {
      vals.push_back(floats(list[i]));
      const auto& v = vals.back();
      audio::SoundDevice::Pcm pcm;
      pcm.sampleRate = static_cast<uint32_t>(v[16]);
      pcm.bytes.assign(4, 0);
      const uint16_t b = dev.createBuffer(std::move(pcm));
      const auto p0 = params(v, 0);
      REQUIRE(dev.playSound3D(b, v[17] != 0, &p0, 0) == static_cast<int>(i));
    }
    dev.update3DVoices();
    for (size_t i = 0; i < list.size(); ++i) {
      const auto& v = vals[i];
      const auto st = dev.voiceState(static_cast<int>(i));
      CHECK(st.volume == static_cast<int32_t>(v[18]));
      CHECK(st.pan == static_cast<int32_t>(v[19]));
      CHECK(st.frequency == static_cast<uint32_t>(v[20]));
      CHECK(st.playing == (v[21] != 0));
    }
    listener(f[4], f[5]);
    for (size_t i = 0; i < list.size(); ++i) dev.setVoice3dParams(static_cast<int>(i), params(vals[i], 8));
    dev.update3DVoices();
    for (size_t i = 0; i < list.size(); ++i) {
      const auto& v = vals[i];
      const auto st = dev.voiceState(static_cast<int>(i));
      CHECK(st.volume == static_cast<int32_t>(v[22]));
      CHECK(st.pan == static_cast<int32_t>(v[23]));
      CHECK(st.frequency == static_cast<uint32_t>(v[24]));
      CHECK(st.previousDistance == v[25]);
      ++voices;
    }
    ++cases;
  }
  CHECK(cases == 120);
  MESSAGE(voices << " voices compared");
}

TEST_CASE("Sound device: play, loop, end, out-of-range rejection, mixing") {
  audio::SoundDevice dev;
  audio::SoundDevice::Pcm pcm;
  pcm.sampleRate = 22050;
  pcm.channels = 1;
  pcm.bitsPerSample = 16;
  const int16_t samples[4] = {1000, 2000, -3000, 4000};
  pcm.bytes.assign(reinterpret_cast<const uint8_t*>(samples), reinterpret_cast<const uint8_t*>(samples) + 8);
  const uint16_t b = dev.createBuffer(pcm);
  REQUIRE(b == 0);
  CHECK(dev.durationMs(b) == 0);
  CHECK(dev.setVolume(b, -10000));
  CHECK_FALSE(dev.setVolume(b, 100));  // DirectSound rejects a positive volume
  CHECK_FALSE(dev.setPan(b, 10001));
  CHECK_FALSE(dev.setFrequency(b, 50));
  CHECK(dev.setVolume(b, 0));
  CHECK(dev.play(b, false, true));
  std::vector<int16_t> out(2 * 8);
  dev.render(out.data(), 8);
  CHECK(out[0] == 1000);
  CHECK(out[1] == 1000);
  CHECK(out[6] == 4000);
  CHECK(out[8] == 0);  // done: silence, buffer stopped and rewound
  CHECK_FALSE(dev.isPlaying(b));
  // Looping, panned right: left is attenuated by 60 dB.
  CHECK(dev.setPan(b, 6000));
  CHECK(dev.play(b, true, false));
  dev.render(out.data(), 8);
  CHECK(out[0] == 1);  // 1000 x 10^(-60/20)
  CHECK(out[1] == 1000);
  CHECK(out[3] == 2000);
  CHECK(out[7] == 4000);
  CHECK(out[9] == 1000);  // the loop restarts from the beginning
  CHECK(out[15] == 4000);
  CHECK(dev.isPlaying(b));
  // A 3D voice starts only on update, then is freed when done.
  CHECK(dev.stop(b));
  const int v = dev.playSound3D(b, false, nullptr, 7);
  REQUIRE(v == 0);
  CHECK(dev.findVoice(b, 7) == 0);
  CHECK_FALSE(dev.voiceState(v).playing);
  dev.update3DVoices();
  CHECK(dev.voiceState(v).playing);
  dev.render(out.data(), 8);
  dev.update3DVoices();
  CHECK_FALSE(dev.voiceState(v).active);
  CHECK(dev.activeVoiceCount() == 0);
  // Freeing the buffer frees its voices.
  REQUIRE(dev.playSound3D(b, true, nullptr, 1) == 0);
  CHECK(dev.releaseBuffer(b));
  CHECK(dev.activeVoiceCount() == 0);
  CHECK(dev.bufferCount() == 0);
}

// Effect 14 of area 222 (Kay'l out of the vortex) emits at a NaN position: its voices must not silence the rest of the mix.
TEST_CASE("Sound device: a DirectSound3D voice at a NaN position does not silence the mix") {
  audio::SoundDevice dev;
  dev.set3dMode(true);
  audio::SoundDevice::Pcm pcm;
  pcm.sampleRate = 22050;
  pcm.channels = 1;
  pcm.bitsPerSample = 16;
  const int16_t samples[4] = {1000, 2000, -3000, 4000};
  pcm.bytes.assign(reinterpret_cast<const uint8_t*>(samples), reinterpret_cast<const uint8_t*>(samples) + 8);
  const uint16_t music = dev.createBuffer(pcm);
  const uint16_t effect = dev.createBuffer(pcm);
  REQUIRE(dev.play(music, true, true));
  audio::SoundDevice::Voice3dParams p;
  for (float& c : p.position) c = std::nanf("");
  p.minDistance = 78.0f;
  p.maxDistance = 586.0f;
  REQUIRE(dev.playSound3D(effect, true, &p, 0) == 0);
  dev.update3DVoices();
  REQUIRE(dev.voiceState(0).playing);
  std::vector<int16_t> out(2 * 4);
  dev.render(out.data(), 4);
  CHECK(out[0] == 1000);  // the music alone: the NaN voice is inaudible
  CHECK(out[1] == 1000);
  CHECK(out[6] == 4000);
  CHECK(out[7] == 4000);
}

TEST_CASE("Game audio: music ramp-up, 0x83 fade, player death, settings volumes (UpdateAudioVolumes)") {
  const GameFiles files(std::filesystem::temp_directory_path() / "omikron-sans-jeu");
  game::GameAudio a(files);
  a.updateVolumes(1.0f, 30, 0, 40);
  CHECK(a.voiceStreamVolumeDb() == -3000);       // `SetSoundVolume(30)`
  CHECK(a.device().voiceVolume() == -4000);      // `SetAllVoiceVolume(40)`
  CHECK(a.musicVolumeDb() == 0);
  // `PlayMusicTrack(5, 1)`: 100 << 16 attenuation, applied at once (`UpdateAudioVolumes(1)`) minus one 109,226 step; the file
  // is missing (no installation) but the volume is set.
  CHECK_FALSE(a.playMusicTrack(5, 1));
  CHECK(a.musicVolumeDb() == -9800);  // (6,553,600 - 109,226) >> 16 = 98
  for (int i = 2; i <= 59; ++i) a.updateVolumes(1.0f, 30, 0, 40);
  CHECK(a.musicVolumeDb() == -100);  // 6,553,600 - 59 x 109,226 = 109,266 -> 1
  a.updateVolumes(1.0f, 30, 0, 40);
  CHECK(a.musicVolumeDb() == 0);  // 60 frames: the ramp is done
  // The music setting adds up: 25 percent.
  a.updateVolumes(1.0f, 30, 25, 40);
  CHECK(a.musicVolumeDb() == -2500);
  // `FadeMusicVolumeTo(50, 10)`: +327,680 per frame, clamped to the target.
  a.fadeMusicTo(50, 10);
  for (int i = 0; i < 9; ++i) a.updateVolumes(1.0f, 30, 0, 40);
  CHECK(a.musicVolumeDb() == -4500);
  a.updateVolumes(1.0f, 30, 0, 40);
  CHECK(a.musicVolumeDb() == -5000);
  a.updateVolumes(1.0f, 30, 0, 40);
  CHECK(a.musicVolumeDb() == -5000);
  // Player death: the target becomes 10, the volume moves one point per frame (applied the next frame).
  a.fadeMusicTo(0, 1);
  a.updateVolumes(1.0f, 30, 0, 40);
  CHECK(a.musicVolumeDb() == 0);
  // Original bug: the volume is applied BEFORE stepping and the function sleeps once the target is reached, so the last point
  // is never applied (9 instead of 10, 1 instead of 0) until something else changes.
  a.setMusicVolumeTarget(10);
  for (int i = 0; i < 12; ++i) a.updateVolumes(1.0f, 30, 0, 40);
  CHECK(a.musicVolumeDb() == -900);
  a.setMusicVolumeTarget(0);
  for (int i = 0; i < 12; ++i) a.updateVolumes(1.0f, 30, 0, 40);
  CHECK(a.musicVolumeDb() == -100);
  a.updateVolumes(1.0f, 30, 5, 40);  // a setting change wakes the function
  CHECK(a.musicVolumeDb() == -500);
  // Paused (dt = 0), the ramp does not progress.
  CHECK_FALSE(a.playMusicTrack(5, 1));
  const int32_t before = a.musicVolumeDb();
  a.updateVolumes(0.0f, 30, 5, 40);
  CHECK(a.musicVolumeDb() == before);
}

// Deviation: a `dt` below 1 (measured at 30 fps: 0.99) does not stall the music, as the original's `__ftol(dt)` would.
TEST_CASE("Game audio: music volume also advances with a measured dt") {
  const GameFiles files(std::filesystem::temp_directory_path() / "omikron-sans-jeu");
  for (const float dt : {1.0f, 0.99f, 0.5f, 2.0f}) {
    game::GameAudio a(files);
    a.updateVolumes(dt, 30, 0, 40);
    a.setMusicVolumeTarget(10);
    const int frames = static_cast<int>(12.0f / dt) + 2;
    for (int i = 0; i < frames; ++i) a.updateVolumes(dt, 30, 0, 40);
    CHECK(a.musicVolumeDb() <= -800);
    CHECK(a.musicVolumeDb() >= -1000);
  }
}

TEST_CASE("Game audio: scripted scene sounds play and are freed with it") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  auto names = files.list("SCPTDATA");
  REQUIRE(names.ok());
  std::string chosen;
  formats::Scx scene;
  for (const auto& n : names.value()) {
    if (n.size() < 4 || (n.substr(n.size() - 4) != ".scx" && n.substr(n.size() - 4) != ".SCX")) continue;
    auto bytes = files.read("SCPTDATA/" + n);
    REQUIRE(bytes.ok());
    auto scx = formats::parseScx(bytes.value());
    REQUIRE(scx.ok());
    if (scx.value().wavs.size() >= 3) {
      chosen = n;
      scene = std::move(scx.value());
      break;
    }
  }
  REQUIRE_FALSE(chosen.empty());
  game::GameAudio a(files);
  a.loadSceneSounds(7, chosen, scene);
  CHECK(a.errors().empty());
  REQUIRE(a.sceneSoundCount(7) == scene.wavs.size());
  for (size_t i = 0; i < scene.wavs.size(); ++i) {
    CHECK(a.soundAt(7, i) != game::GameAudio::kNone);
    CHECK(a.soundById(7, static_cast<int16_t>(scene.wavs[i].shortId)) != game::GameAudio::kNone);
  }
  CHECK(a.soundAt(7, scene.wavs.size()) == game::GameAudio::kNone);
  CHECK(a.soundAt(8, 0) == game::GameAudio::kNone);
  CHECK(a.device().bufferCount() == scene.wavs.size());
  // A looping positioned voice, found by its owner, started on update.
  const std::array<float, 3> where = {10, 0, 20};
  const int voice = a.play(a.soundAt(7, 0), true, &where, 78.0f, 1170.0f, 0x70001);
  REQUIRE(voice >= 0);
  CHECK(a.device().findVoice(a.soundAt(7, 0), 0x70001) == voice);
  const std::array<float, 3> camera = {0, 0, 0}, target = {0, 0, 1};
  a.endFrame(&camera, &target, 1.0f);
  CHECK(a.device().voiceState(voice).playing);
  std::vector<int16_t> out(2 * 512);
  a.device().render(out.data(), 512);
  // Reloading the scene does not duplicate its buffers; freeing it also frees the voice.
  a.loadSceneSounds(7, chosen, scene);
  CHECK(a.device().bufferCount() == scene.wavs.size());
  CHECK(a.device().activeVoiceCount() == 0);
  a.releaseSceneSounds(7);
  CHECK(a.device().bufferCount() == 0);
  CHECK(a.sceneSoundCount(7) == 0);
}

TEST_CASE("Game audio: UI sound table, footsteps, traffic engine") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  game::GameAudio a(files);

  // `LoadSceneSoundBuffers` / `PlaySoundByIndex` / `FreeSceneSoundBuffers`: the 12 Sneak sounds (screen 9), loaded twice (two
  // instances) then freed one by one.
  const game::ui::ScreenAsset* sneak = game::ui::screenAsset(9);
  REQUIRE(sneak != nullptr);
  size_t count = 0;
  for (int32_t id : sneak->sounds) count += id != -1 ? 1 : 0;
  a.loadUiSounds(sneak->sounds);
  CHECK(a.errors().empty());
  CHECK(a.device().bufferCount() == count);
  a.loadUiSounds(sneak->sounds);
  CHECK(a.device().bufferCount() == 2 * count);
  uint32_t before = a.voicesStarted();
  a.playUiSound(sneak->sounds[0]);
  CHECK(a.voicesStarted() == before + 1);
  a.playUiSound(-1);
  a.playUiSound(44);  // a sound no instance loaded
  CHECK(a.voicesStarted() == before + 1);
  a.freeUiSounds(sneak->sounds);
  CHECK(a.device().bufferCount() == count);
  a.playUiSound(sneak->sounds[0]);  // the second copy still plays
  CHECK(a.voicesStarted() == before + 2);
  a.freeUiSounds(sneak->sounds);
  CHECK(a.device().bufferCount() == 0);
  a.playUiSound(sneak->sounds[0]);
  CHECK(a.voicesStarted() == before + 2);

  // `PlayFootstepSounds`: `SCPTDATA` scene sounds; a normal step reaches 390 units at most, a "loud" one (negative frame)
  // 1,521 at most.
  auto bytes = files.read("SCPTDATA/aventure.SCX");
  REQUIRE(bytes.ok());
  auto scx = formats::parseScx(bytes.value());
  REQUIRE(scx.ok());
  REQUIRE_FALSE(scx.value().wavs.empty());
  a.loadSceneSounds(game::GameAudio::kGlobalScene, "aventure.SCX", scx.value());
  const int16_t id = static_cast<int16_t>(scx.value().wavs[0].shortId);
  formats::AniAnimation steps;
  steps.footFrame[0] = 5.0f;
  steps.footFrame[1] = -7.0f;
  steps.footSound[0] = id;
  steps.footSound[1] = id;
  const std::array<float, 3> camera = {0, 0, 0}, target = {0, 0, 1};
  a.endFrame(&camera, &target, 1.0f);  // listener at the origin
  before = a.voicesStarted();
  a.playFootsteps(&steps, 4.0f, 8.0f, {100, 0, 0});
  CHECK(a.voicesStarted() == before + 2);
  a.playFootsteps(&steps, 4.0f, 6.0f, {1000, 0, 0});  // the normal step is too far
  CHECK(a.voicesStarted() == before + 2);
  a.playFootsteps(&steps, 6.0f, 8.0f, {1000, 0, 0});  // the loud step carries up to 1,521
  CHECK(a.voicesStarted() == before + 3);
  a.playFootsteps(&steps, 6.0f, 8.0f, {2000, 0, 0});
  a.playFootsteps(&steps, 8.0f, 9.0f, {100, 0, 0});  // outside the interval
  CHECK(a.voicesStarted() == before + 3);

  // `UpdateTrafficMotorSound`: a looping voice within 585 of the listener, updated, freed beyond.
  for (int i = 0; i < 16; ++i) a.device().freeVoice(i);
  a.loadTrafficSound();
  CHECK(a.errors().empty());
  int voice = -1;
  a.updateTrafficSound(voice, {700, 0, 0}, {1, 0, 0}, 256.0f, false, 1.0f, 0x20000);
  CHECK(voice == -1);
  a.updateTrafficSound(voice, {300, 0, 0}, {1, 0, 0}, 256.0f, false, 1.0f, 0x20000);
  REQUIRE(voice >= 0);
  CHECK(a.device().voiceState(voice).active);
  a.updateTrafficSound(voice, {400, 0, 0}, {1, 0, 0}, 256.0f, true, 1.0f, 0x20000);
  CHECK(voice >= 0);
  a.updateTrafficSound(voice, {600, 0, 0}, {1, 0, 0}, 256.0f, false, 1.0f, 0x20000);
  CHECK(voice == -1);
  CHECK(a.device().activeVoiceCount() == 0);
}
