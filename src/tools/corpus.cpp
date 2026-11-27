// Scans the game corpus, without a window or reference traces, to see what the game really uses and where the engine fails:
//
//   corpus [--game-dir D] scripts              disassembles every IAM tag script: opcode histogram, failures
//   corpus [--game-dir D] scripts --sites OP   also prints every instruction of opcode OP (e.g. 0x8e) with its script and operands
//   corpus [--game-dir D] files                loads every file the engine has a loader for
//   corpus [--game-dir D] run                  runs each area script in a real `GameSession` (area in slot 0, start state)
//   corpus [--game-dir D] cameras [--bind T]   camera records: bind type histogram, records of bind type T (4: scene entity)
//   corpus [--game-dir D] support              injects each tag opcode in a real `GameSession`: supported, no effect or not ported
//
// `run` and `support` isolate each trial in a `fork()` of the started session so a crash does not stop the scan: not on Windows.

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#ifndef _WIN32
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "core/game_files.h"
#include "formats/animation.h"
#include "formats/ctl.h"
#include "formats/effects.h"
#include "formats/iam_area.h"
#include "formats/iam_container.h"
#include "formats/iam_dialog.h"
#include "formats/iam_global.h"
#include "formats/iam_objects.h"
#include "formats/iam_scene.h"
#include "formats/fnt.h"
#include "formats/mpt.h"
#include "formats/opt.h"
#include "formats/scx.h"
#include "formats/three_do.h"
#include "game/game_session.h"
#include "vm/tag_disasm.h"
#include "vm/tag_opcodes.h"
#include "vm/tag_script_refs.h"

using namespace omikron;
namespace fs = std::filesystem;

namespace {

std::string lower(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

// --- scripts -------------------------------------------------------------------------------------------------------------------------

int g_bindType = 4;     // `--bind T`: bind type listed by `cameras`
int g_siteOpcode = -1;  // `--sites OP`

struct OpcodeStats {
  size_t occurrences = 0;
  size_t scripts = 0;
  size_t indirectJumps = 0;
  std::string firstSeen;  // "scene 12 @0x34"
};

struct ScriptReport {
  size_t sources = 0;
  size_t scripts = 0;
  size_t instructions = 0;
  size_t indirectJumps = 0;
  std::map<std::string, std::vector<std::string>> failures;  // message -> scripts
  std::map<int, OpcodeStats> opcodes;
  std::map<std::string, size_t> perKind;
};

void addScript(ScriptReport& report, const std::string& kind, size_t index, std::span<const uint8_t> record, uint32_t entry) {
  const std::string where = kind + " " + std::to_string(index) + " @0x" + [&] {
    char b[16];
    std::snprintf(b, sizeof b, "%x", entry);
    return std::string(b);
  }();
  ++report.scripts;
  ++report.perKind[kind];
  auto script = vm::disassembleTagScript(record, entry);
  if (!script.ok()) {
    report.failures[script.error()].push_back(where);
    return;
  }
  report.instructions += script.value().instructions.size();
  report.indirectJumps += script.value().indirectJumps;
  std::set<int> seen;
  for (const vm::TagInstruction& ins : script.value().instructions) {
    OpcodeStats& s = report.opcodes[ins.opcode];
    ++s.occurrences;
    if (s.firstSeen.empty()) s.firstSeen = where;
    if (seen.insert(ins.opcode).second) ++s.scripts;
    if (ins.opcode == g_siteOpcode) std::printf("site %s: %s\n", where.c_str(), vm::formatTagInstruction(ins).c_str());
    if (ins.indirectTarget) ++s.indirectJumps;
  }
}

int runScripts(const GameFiles& files) {
  ScriptReport report;
  const auto container = [&](const char* file) -> std::optional<formats::IamContainer> {
    auto bytes = files.read(file);
    if (!bytes.ok()) {
      std::fprintf(stderr, "%s: %s\n", file, bytes.error().c_str());
      return std::nullopt;
    }
    auto c = formats::IamContainer::parse(std::move(bytes.value()));
    if (!c.ok()) {
      std::fprintf(stderr, "%s: %s\n", file, c.error().c_str());
      return std::nullopt;
    }
    return std::move(c.value());
  };
  const auto each = [&](const char* file, const char* kind, auto&& handle) {
    auto c = container(file);
    if (!c) return;
    for (size_t i = 0; i < c->count(); ++i) {
      if (c->entry(i).size == 0) continue;
      auto record = c->record(i);
      if (!record.ok()) {
        report.failures["unreadable record: " + record.error()].push_back(std::string(kind) + " " + std::to_string(i));
        continue;
      }
      ++report.sources;
      handle(i, record.value());
    }
  };
  each("IAM/SCENE", "scene", [&](size_t i, std::span<const uint8_t> record) {
    auto v = formats::parseScene(record);
    if (!v.ok()) {
      report.failures["scene parse: " + v.error()].push_back("scene " + std::to_string(i));
      return;
    }
    for (uint32_t e : vm::tagScriptEntries(v.value())) addScript(report, "scene", i, v.value().record, e);
  });
  each("IAM/AREA", "area", [&](size_t i, std::span<const uint8_t> record) {
    auto v = formats::parseArea(record);
    if (!v.ok()) {
      report.failures["area parse: " + v.error()].push_back("area " + std::to_string(i));
      return;
    }
    for (uint32_t e : vm::tagScriptEntries(v.value())) addScript(report, "area", i, v.value().record, e);
  });
  each("IAM/DIALOG", "dialog", [&](size_t i, std::span<const uint8_t> record) {
    auto v = formats::parseDialog(record);
    if (!v.ok()) {
      report.failures["dialog parse: " + v.error()].push_back("dialog " + std::to_string(i));
      return;
    }
    for (uint32_t e : vm::tagScriptEntries(v.value())) addScript(report, "dialog", i, v.value().record, e);
  });
  if (auto bytes = files.read("IAM/GLOBAL"); bytes.ok()) {
    auto g = formats::parseGlobal(bytes.value());
    if (g.ok()) {
      ++report.sources;
      for (uint32_t e : vm::tagScriptEntries(g.value())) addScript(report, "global", 0, g.value().record, e);
    } else {
      report.failures["IAM\\GLOBAL parse: " + g.error()].push_back("global 0");
    }
  }

  std::printf("%zu resources, %zu scripts (", report.sources, report.scripts);
  bool first = true;
  for (const auto& [kind, n] : report.perKind) {
    std::printf("%s%s %zu", first ? "" : ", ", kind.c_str(), n);
    first = false;
  }
  std::printf("), %zu instructions, %zu indirect jumps\n", report.instructions, report.indirectJumps);
  size_t failed = 0;
  for (const auto& [message, where] : report.failures) failed += where.size();
  std::printf("disassembly failures: %zu\n", failed);
  for (const auto& [message, where] : report.failures) {
    std::printf("  %zu x %s (e.g. %s)\n", where.size(), message.c_str(), where.front().c_str());
  }
  std::printf("\nopcode name                                scripts  occurrences  indirect-jumps   first\n");
  size_t unused = 0;
  for (int op = 0; op <= vm::kMaxTagOpcode; ++op) {
    const vm::TagOpcodeInfo* info = vm::tagOpcodeInfo(static_cast<uint8_t>(op));
    if (!info) continue;
    const auto it = report.opcodes.find(op);
    if (it == report.opcodes.end()) {
      ++unused;
      continue;
    }
    std::printf("0x%02x   %-34s %7zu %12zu %16zu  %s\n", op, info->name, it->second.scripts, it->second.occurrences, it->second.indirectJumps, it->second.firstSeen.c_str());
  }
  std::printf("\nopcodes never used by a game script (%zu):", unused);
  for (int op = 0; op <= vm::kMaxTagOpcode; ++op) {
    const vm::TagOpcodeInfo* info = vm::tagOpcodeInfo(static_cast<uint8_t>(op));
    if (info && !report.opcodes.count(op)) std::printf(" %02x(%s)", op, info->name);
  }
  std::printf("\n");
  return failed == 0 ? 0 : 1;
}

// --- files ---------------------------------------------------------------------------------------------------------------------------

struct Loader {
  std::string name;                       // "3DO"
  std::vector<std::string> directories;   // under the game root, recursive
  std::string extension;                  // lowercase, with the dot
  std::function<std::optional<std::string>(std::span<const uint8_t>)> load;  // the error, if any
};

template <class R>
std::optional<std::string> errorOf(const R& r) {
  if (r.ok()) return std::nullopt;
  return r.error();
}

int runFiles(const GameFiles& files) {
  const std::vector<Loader> loaders = {
      {"3DO", {"MESHES"}, ".3do", [](std::span<const uint8_t> b) { return errorOf(formats::parseThreeDo(b)); }},
      {"SCX", {"SCPTDATA"}, ".scx", [](std::span<const uint8_t> b) { return errorOf(formats::parseScx(b)); }},
      {"SFX", {"SCPTDATA"}, ".sfx", [](std::span<const uint8_t> b) { return errorOf(formats::parseEffectFile(b)); }},
      {"CTL", {"ANIMS"}, ".ctl", [](std::span<const uint8_t> b) { return errorOf(formats::parseCtl(b)); }},
      {"ANI", {"ANIMS"}, ".ani", [](std::span<const uint8_t> b) { return errorOf(formats::parseAni(b)); }},
      {"3DA", {"ANIMS", "MESHES", "MORPH"}, ".3da", [](std::span<const uint8_t> b) { return errorOf(formats::parse3da(b)); }},
      {"OPT", {"TRAJECTOIRES"}, ".opt", [](std::span<const uint8_t> b) { return errorOf(formats::parseOpt(b)); }},
      {"MPT", {"MAP2D"}, ".mpt", [](std::span<const uint8_t> b) { return errorOf(formats::parseMpt(b)); }},
      {"FNT", {"FONTS"}, ".fnt", [](std::span<const uint8_t> b) { return errorOf(formats::parseFnt(b)); }},
  };
  std::map<std::string, std::set<std::string>> unmatched;  // extension -> directories of files without a loader
  std::map<std::string, size_t> unmatchedCount;
  struct Tally {
    size_t ok = 0;
    std::map<std::string, std::vector<std::string>> failures;
  };
  std::map<std::string, Tally> tallies;
  for (const fs::directory_entry& e : fs::recursive_directory_iterator(files.root())) {
    if (!e.is_regular_file()) continue;
    const fs::path rel = fs::relative(e.path(), files.root());
    const std::string ext = lower(e.path().extension().string());
    const std::string top = rel.begin()->string();
    if (top == "CD1" || top == "CD2" || top == "CD3") continue;  // copies of the installation discs
    const Loader* found = nullptr;
    for (const Loader& l : loaders) {
      if (l.extension != ext) continue;
      for (const std::string& d : l.directories) {
        if (lower(top) == lower(d)) found = &l;
      }
    }
    if (!found) {
      unmatched[ext].insert(top);
      ++unmatchedCount[ext];
      continue;
    }
    auto bytes = files.read(rel.generic_string());
    Tally& t = tallies[found->name];
    if (!bytes.ok()) {
      t.failures["read: " + bytes.error()].push_back(rel.generic_string());
      continue;
    }
    if (const auto error = found->load(bytes.value())) {
      t.failures[*error].push_back(rel.generic_string());
    } else {
      ++t.ok;
    }
  }
  int status = 0;
  size_t unexpected = 0;
  for (const Loader& l : loaders) {
    const Tally& t = tallies[l.name];
    size_t failed = 0;
    for (const auto& [m, w] : t.failures) failed += w.size();
    std::printf("%-4s: %zu load, %zu fail\n", l.name.c_str(), t.ok, failed);
    for (const auto& [message, where] : t.failures) {
      std::printf("    %zu x %s (e.g. %s)\n", where.size(), message.c_str(), where.front().c_str());
    }
    for (const auto& [message, where] : t.failures) {
      for (const std::string& file : where) {
        if (file != "MESHES/OBJETS/GUNBL2.3DO") ++unexpected;  // version 3: never referenced by the game, the original rejects it too
      }
    }
    if (failed) status = 1;
  }
  if (unexpected == 0) status = 0;
  std::printf("\nfiles without a loader in this scan (extension: count, directories):\n");
  for (const auto& [ext, n] : unmatchedCount) {
    std::printf("  %-8s %5zu  ", ext.empty() ? "(none)" : ext.c_str(), n);
    for (const std::string& d : unmatched[ext]) std::printf("%s ", d.c_str());
    std::printf("\n");
  }
  return status;
}

// --- support -------------------------------------------------------------------------------------------------------------------------

// Runs one opcode (zero operands, then 0x03) on the session VM. "no effect": the world counted it in `unsupported()`;
// "not ported": the VM does not know it; "supported": anything else, argument errors included (zero operands are not always valid).
const char* probeOpcode(game::GameSession& session, int opcode) {
  const vm::TagOpcodeInfo* info = vm::tagOpcodeInfo(static_cast<uint8_t>(opcode));
  std::vector<uint8_t> code(1u + info->operandSize + 1u, 0);
  code[0] = static_cast<uint8_t>(opcode);
  code.back() = 0x03;
  vm::TagVm& machine = session.vm();
  vm::TagContext* ctx = machine.createContext(0, code, 0);
  if (!ctx) return "pool full";
  ctx->state = vm::kTagStateRunning;
  ctx->cursor = 0;
  ctx->mode = 2;
  ctx->locals = std::array<int16_t, 4>{0, 0, 0, 0};
  machine.activeScriptDepth = 1;
  const auto before = session.world().unsupported();
  const auto presentedBefore = session.presented();
  const auto stepped = machine.step(*ctx, vm::TagPass::Execute);
  const auto after = session.world().unsupported();
  if (session.presented().size() != presentedBefore.size() || (session.presented().count(static_cast<uint16_t>(opcode)) && session.presented().at(static_cast<uint16_t>(opcode)) != (presentedBefore.count(static_cast<uint16_t>(opcode)) ? presentedBefore.at(static_cast<uint16_t>(opcode)) : 0))) return "forwarded to the presentation host";
  const size_t b = before.count(static_cast<uint16_t>(opcode)) ? before.at(static_cast<uint16_t>(opcode)) : 0;
  const size_t a = after.count(static_cast<uint16_t>(opcode)) ? after.at(static_cast<uint16_t>(opcode)) : 0;
  if (stepped.ok() && stepped.value() == vm::TagStatus::NotPorted) return "not ported";
  if (a > b) return "no effect";
  return stepped.ok() ? "supported" : "supported (argument error)";
}

int runSupport(const GameFiles& files) {
#ifdef _WIN32
  (void)files;
  std::fprintf(stderr, "support: each trial runs in a forked child process, unavailable on Windows\n");
  return 1;
#else
  auto created = game::GameSession::create(files);
  if (!created.ok()) {
    std::fprintf(stderr, "session: %s\n", created.error().c_str());
    return 1;
  }
  game::GameSession& session = *created.value();
  session.start();
  std::map<std::string, std::vector<int>> classes;
  for (int op = 0; op <= vm::kMaxTagOpcode; ++op) {
    if (!vm::tagOpcodeInfo(static_cast<uint8_t>(op))) continue;
    int fds[2];
    if (pipe(fds) != 0) return 1;
    const pid_t pid = fork();
    if (pid == 0) {
      close(fds[0]);
      const char* verdict = probeOpcode(session, op);
      const ssize_t written = write(fds[1], verdict, std::strlen(verdict));
      (void)written;
      _exit(0);
    }
    close(fds[1]);
    char buffer[128] = {};
    const ssize_t n = read(fds[0], buffer, sizeof buffer - 1);
    close(fds[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    std::string verdict = n > 0 ? std::string(buffer, static_cast<size_t>(n)) : "";
    if (verdict.empty()) verdict = WIFSIGNALED(status) ? "crashes (signal " + std::to_string(WTERMSIG(status)) + ")" : "crashes";
    classes[verdict].push_back(op);
  }
  for (const auto& [verdict, ops] : classes) {
    std::printf("%s (%zu):", verdict.c_str(), ops.size());
    for (int op : ops) std::printf(" %02x", op);
    std::printf("\n");
  }
  return 0;
#endif
}

// --- run -----------------------------------------------------------------------------------------------------------------------------

// A message with its numbers masked, to group errors that differ only by an id.
std::string normalized(const std::string& message) {
  std::string out;
  bool inNumber = false;
  for (char c : message) {
    if (std::isdigit(static_cast<unsigned char>(c))) {
      if (!inNumber) out += 'N';
      inNumber = true;
    } else {
      out += c;
      inNumber = false;
    }
  }
  return out;
}

int runScriptsDynamic(const GameFiles& files) {
#ifdef _WIN32
  (void)files;
  std::fprintf(stderr, "run: each trial runs in a forked child process, unavailable on Windows\n");
  return 1;
#else
  auto created = game::GameSession::create(files);
  if (!created.ok()) {
    std::fprintf(stderr, "session: %s\n", created.error().c_str());
    return 1;
  }
  game::GameSession& session = *created.value();
  session.start();
  auto bytes = files.read("IAM/AREA");
  if (!bytes.ok()) return 1;
  auto container = formats::IamContainer::parse(std::move(bytes.value()));
  if (!container.ok()) return 1;
  struct Job {
    size_t area;
    uint32_t entry;
  };
  std::vector<Job> jobs;
  for (size_t i = 0; i < container.value().count(); ++i) {
    if (container.value().entry(i).size == 0) continue;
    auto record = container.value().record(i);
    if (!record.ok()) continue;
    auto area = formats::parseArea(record.value());
    if (!area.ok()) continue;
    for (uint32_t e : vm::tagScriptEntries(area.value())) jobs.push_back({i, e});
  }
  std::map<std::string, std::vector<std::string>> outcomes;  // normalized verdict -> scripts
  std::map<int, size_t> reachedUnsupported;                  // opcode -> scripts that reached it with no effect
  for (const Job& job : jobs) {
    int fds[2];
    if (pipe(fds) != 0) return 1;
    const pid_t pid = fork();
    if (pid == 0) {
      close(fds[0]);
      std::string line;
      const auto emit = [&] {
        const ssize_t w = write(fds[1], line.data(), line.size());
        (void)w;
        _exit(0);
      };
      if (auto e = session.slots().loadArea(static_cast<uint32_t>(job.area), 0)) {
        line = "area load: " + e->message;
        emit();
      }
      const auto& slot = session.slots().slot(0);
      if (!slot.area) {
        line = "area missing after load";
        emit();
      }
      vm::TagVm& machine = session.vm();
      vm::TagContext* ctx = machine.createContext(0, slot.area->record, job.entry);
      ctx->state = vm::kTagStateRunning;
      ctx->cursor = job.entry;
      ctx->mode = 2;
      ctx->locals = std::array<int16_t, 4>{0, 0, 0, 0};
      machine.activeScriptDepth = 1;
      const auto before = session.world().unsupported();
      auto result = machine.run(*ctx, 100000);
      line = result.ok() ? (result.value().status == vm::TagStatus::NotPorted ? "opcode not ported" : result.value().status == vm::TagStatus::Yield ? "suspended (0x3D)" : "ends (state " + std::to_string(ctx->state) + ")")
                         : "ERROR: " + result.error();
      std::string reached;
      for (const auto& [op, n] : session.world().unsupported()) {
        const size_t b = before.count(op) ? before.at(op) : 0;
        if (n > b) reached += " " + std::to_string(op);
      }
      line += "\x1f" + reached;
      emit();
    }
    close(fds[1]);
    std::string data;
    char buffer[512];
    for (ssize_t n; (n = read(fds[0], buffer, sizeof buffer)) > 0;) data.append(buffer, static_cast<size_t>(n));
    close(fds[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    const std::string where = "area " + std::to_string(job.area) + " @0x" + [&] {
      char b[16];
      std::snprintf(b, sizeof b, "%x", job.entry);
      return std::string(b);
    }();
    if (data.empty()) {
      outcomes[WIFSIGNALED(status) ? "CRASH (signal " + std::to_string(WTERMSIG(status)) + ")" : "CRASH"].push_back(where);
      continue;
    }
    const size_t sep = data.find('\x1f');
    outcomes[normalized(data.substr(0, sep))].push_back(where);
    if (sep != std::string::npos) {
      std::string rest = data.substr(sep + 1);
      for (size_t pos = 0; pos < rest.size();) {
        const size_t next = rest.find(' ', pos + 1);
        const std::string token = rest.substr(pos, next == std::string::npos ? std::string::npos : next - pos);
        if (!token.empty() && token != " ") ++reachedUnsupported[std::atoi(token.c_str())];
        if (next == std::string::npos) break;
        pos = next;
      }
    }
  }
  std::printf("%zu area scripts run\n", jobs.size());
  for (const auto& [verdict, where] : outcomes) std::printf("  %5zu x %s   (e.g. %s)\n", where.size(), verdict.c_str(), where.front().c_str());
  std::printf("\nopcodes reached with no effect (scripts):");
  for (const auto& [op, n] : reachedUnsupported) std::printf(" 0x%02x:%zu", op, n);
  std::printf("\n");
  return 0;
#endif
}

// --- cameras ---------------------------------------------------------------------------------------------------------------------------

// Camera records of scenes, areas, dialogs and IAM\GLOBAL: histogram of (`aimBindMode`, `pivotBindMode`), and each record
// bound with type `--bind` (default 4: scene entity, `BindCameraToSceneEntity`).
int runCameras(const GameFiles& files) {
  std::map<std::pair<int, int>, size_t> histogram;
  size_t total = 0;
  const auto note = [&](const char* kind, size_t index, const formats::CameraRecord& c) {
    ++total;
    ++histogram[{c.aimBindMode, c.pivotBindMode}];
    if (c.aimBindMode == g_bindType || c.pivotBindMode == g_bindType)
      std::printf("%s %zu: camera tag %d, mode %u, aim bind %d, pivot bind %d, position (%d, %d, %d), target (%d, %d, %d)\n", kind, index, c.tag, c.mode, c.aimBindMode, c.pivotBindMode,
                  c.position[0], c.position[1], c.position[2], c.target[0], c.target[1], c.target[2]);
  };
  const auto each = [&](const char* file, const char* kind, auto&& handle) {
    auto bytes = files.read(file);
    if (!bytes.ok()) return;
    auto c = formats::IamContainer::parse(std::move(bytes.value()));
    if (!c.ok()) return;
    for (size_t i = 0; i < c.value().count(); ++i) {
      if (c.value().entry(i).size == 0) continue;
      auto record = c.value().record(i);
      if (record.ok()) handle(kind, i, record.value());
    }
  };
  each("IAM/SCENE", "scene", [&](const char* kind, size_t i, std::span<const uint8_t> record) {
    if (auto v = formats::parseScene(record); v.ok())
      for (const auto& c : v.value().cameras) note(kind, i, c);
  });
  each("IAM/AREA", "area", [&](const char* kind, size_t i, std::span<const uint8_t> record) {
    if (auto v = formats::parseArea(record); v.ok())
      for (const auto& c : v.value().cameras) note(kind, i, c);
  });
  each("IAM/DIALOG", "dialog", [&](const char* kind, size_t i, std::span<const uint8_t> record) {
    if (auto v = formats::parseDialog(record); v.ok())
      for (const auto& c : v.value().cameras) note(kind, i, c);
  });
  if (auto bytes = files.read("IAM/GLOBAL"); bytes.ok())
    if (auto g = formats::parseGlobal(bytes.value()); g.ok())
      for (const auto& c : g.value().cameras) note("global", 0, c);
  std::printf("%zu camera records; (aim bind, pivot bind): count\n", total);
  for (const auto& [key, count] : histogram) std::printf("  (%d, %d): %zu\n", key.first, key.second, count);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  std::string gameDir;
  std::vector<std::string> args;
  for (int i = 1; i < argc; ++i) {
    if (std::string(argv[i]) == "--game-dir" && i + 1 < argc) gameDir = argv[++i];
    else if (std::string(argv[i]) == "--sites" && i + 1 < argc) g_siteOpcode = static_cast<int>(std::strtol(argv[++i], nullptr, 0));
    else if (std::string(argv[i]) == "--bind" && i + 1 < argc) g_bindType = static_cast<int>(std::strtol(argv[++i], nullptr, 0));
    else args.push_back(argv[i]);
  }
  if (gameDir.empty()) {
    if (const char* env = std::getenv("OMIKRON_GAME_DIR")) gameDir = env;
  }
  if (gameDir.empty() || args.empty()) {
    std::fprintf(stderr, "usage: corpus [--game-dir D] scripts|files|support|run|cameras   (D defaults to OMIKRON_GAME_DIR)\n");
    return 2;
  }
  const GameFiles files(gameDir);
  if (args[0] == "scripts") return runScripts(files);
  if (args[0] == "files") return runFiles(files);
  if (args[0] == "support") return runSupport(files);
  if (args[0] == "run") return runScriptsDynamic(files);
  if (args[0] == "cameras") return runCameras(files);
  std::fprintf(stderr, "corpus: unknown command: %s\n", args[0].c_str());
  return 2;
}
