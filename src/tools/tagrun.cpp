// Headless developer tool: lists, disassembles and runs the game's tag scripts, optionally writing a trace comparable with one
// recorded from the original.
//
//   tagrun [--game-dir D] list   <scene|area|dialog|global> <index>
//   tagrun [--game-dir D] disasm <scene|area|dialog|global> <index> <entry>
//   tagrun [--game-dir D] run    <scene|area|dialog|global> <index> <entry> [--trace F.bin] [--seed N]
//
// `run` executes the VM on `game::World` (variables, zones and addresses of the `IAM\START` state); other effects (scene, camera,
// audio...) are listed as ignored at the end.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "core/game_random.h"
#include "core/trace_writer.h"
#include "formats/iam_area.h"
#include "formats/iam_container.h"
#include "formats/iam_dialog.h"
#include "formats/iam_global.h"
#include "formats/iam_scene.h"
#include "formats/iam_state.h"
#include "game/world.h"
#include "vm/tag_disasm.h"
#include "vm/tag_interpreter.h"
#include "vm/tag_script_refs.h"
#include "vm/tag_trace.h"

using namespace omikron;

namespace {

struct Source {
  std::vector<uint8_t> record;
  std::vector<uint32_t> entries;
};

Result<Source> loadSource(const GameFiles& files, const std::string& kind, size_t index) {
  if (kind == "global") {
    auto bytes = files.read("IAM/GLOBAL");
    if (!bytes.ok()) return fail(bytes.error());
    auto g = formats::parseGlobal(bytes.value());
    if (!g.ok()) return fail(g.error());
    return Source{g.value().record, vm::tagScriptEntries(g.value())};
  }
  const char* file = kind == "scene" ? "IAM/SCENE" : kind == "area" ? "IAM/AREA" : kind == "dialog" ? "IAM/DIALOG" : nullptr;
  if (!file) return fail("tagrun: unknown source: " + kind);
  auto bytes = files.read(file);
  if (!bytes.ok()) return fail(bytes.error());
  auto container = formats::IamContainer::parse(bytes.value());
  if (!container.ok()) return fail(container.error());
  if (index >= container.value().count()) return fail("tagrun: index out of range (" + std::to_string(container.value().count()) + " records)");
  auto record = container.value().record(index);
  if (!record.ok()) return fail(record.error());
  if (kind == "scene") {
    auto v = formats::parseScene(record.value());
    if (!v.ok()) return fail(v.error());
    return Source{v.value().record, vm::tagScriptEntries(v.value())};
  }
  if (kind == "area") {
    auto v = formats::parseArea(record.value());
    if (!v.ok()) return fail(v.error());
    return Source{v.value().record, vm::tagScriptEntries(v.value())};
  }
  auto v = formats::parseDialog(record.value());
  if (!v.ok()) return fail(v.error());
  return Source{v.value().record, vm::tagScriptEntries(v.value())};
}

int usage() {
  std::fprintf(stderr,
               "usage: tagrun [--game-dir D] list   <scene|area|dialog|global> <index>\n"
               "       tagrun [--game-dir D] disasm <scene|area|dialog|global> <index> <entry>\n"
               "       tagrun [--game-dir D] run    <scene|area|dialog|global> <index> <entry> [--trace F.bin]\n");
  return 2;
}

}  // namespace

int main(int argc, char** argv) {
  std::string gameDir, tracePath;
  uint32_t seed = 12345;  // forced random seed, as when recording traces from the original
  if (const char* env = std::getenv("OMIKRON_GAME_DIR")) gameDir = env;
  std::vector<std::string> args;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--game-dir") == 0 && i + 1 < argc) gameDir = argv[++i];
    else if (std::strcmp(argv[i], "--trace") == 0 && i + 1 < argc) tracePath = argv[++i];
    else if (std::strcmp(argv[i], "--seed") == 0 && i + 1 < argc) seed = static_cast<uint32_t>(std::strtoull(argv[++i], nullptr, 0));
    else args.push_back(argv[i]);
  }
  if (gameDir.empty() || args.size() < 3) return usage();
  const std::string command = args[0], kind = args[1];
  const size_t index = std::strtoull(args[2].c_str(), nullptr, 0);

  const GameFiles files(gameDir);
  auto source = loadSource(files, kind, index);
  if (!source.ok()) {
    std::fprintf(stderr, "tagrun: %s\n", source.error().c_str());
    return 1;
  }

  if (command == "list") {
    for (uint32_t e : source.value().entries) {
      auto s = vm::disassembleTagScript(source.value().record, e);
      if (s.ok()) std::printf("%#x: %zu instructions, end %#x\n", e, s.value().instructions.size(), s.value().end);
      else std::printf("%#x: %s\n", e, s.error().c_str());
    }
    return 0;
  }

  if (args.size() < 4) return usage();
  const uint32_t entry = static_cast<uint32_t>(std::strtoull(args[3].c_str(), nullptr, 0));

  if (command == "disasm") {
    auto s = vm::disassembleTagScript(source.value().record, entry);
    if (!s.ok()) {
      std::fprintf(stderr, "tagrun: %s\n", s.error().c_str());
      return 1;
    }
    for (const auto& ins : s.value().instructions) std::printf("%s\n", vm::formatTagInstruction(ins).c_str());
    return 0;
  }

  if (command != "run") return usage();

  auto start = files.read("IAM/START");
  if (!start.ok()) {
    std::fprintf(stderr, "tagrun: %s\n", start.error().c_str());
    return 1;
  }
  auto state = formats::ScenarioState::fromStartFile(start.value());
  if (!state.ok()) {
    std::fprintf(stderr, "tagrun: %s\n", state.error().c_str());
    return 1;
  }
  game::World host(std::move(state.value()));
  vm::TagVm machine(host);
  GameRandom random(seed);
  machine.setRandom(&random);

  std::optional<TraceWriter> writer;
  std::optional<vm::OracleTagTracer> tracer;
  if (!tracePath.empty()) {
    auto w = TraceWriter::create(tracePath, {{"profile", "tagrun"}, {"script", kind + " " + args[2] + " @" + args[3]}});
    if (!w.ok()) {
      std::fprintf(stderr, "tagrun: %s\n", w.error().c_str());
      return 1;
    }
    writer.emplace(std::move(w.value()));
    tracer.emplace(*writer);
    machine.setTracer(&*tracer);
    random.setTrace(&*writer);
  }

  vm::TagContext* ctx = machine.createContext(0, source.value().record, entry);
  ctx->state = vm::kTagStateRunning;
  ctx->cursor = entry;
  ctx->mode = 2;
  ctx->locals = std::array<int16_t, 4>{0, 0, 0, 0};
  machine.activeScriptDepth = 1;
  auto run = machine.run(*ctx);
  if (!run.ok()) {
    std::fprintf(stderr, "tagrun: %s\n", run.error().c_str());
    return 1;
  }
  std::printf("%zu instructions executed, state %d, depth %u%s\n", run.value().steps, ctx->state, ctx->depth,
              run.value().status == vm::TagStatus::Yield ? " (suspended by 0x3D)" : "");
  for (const auto& [opcode, calls] : host.unsupported()) {
    std::printf("  opcode %#04x has no world system: %zu call(s) ignored\n", opcode, calls);
  }
  if (writer) {
    writer->flush();
    std::printf("trace: %s (%u records)\n", tracePath.c_str(), writer->recordCount());
  }
  return 0;
}
