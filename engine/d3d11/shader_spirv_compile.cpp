// Offline only. DXBC/SPIR-V outputs must remain in private scratch storage.
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>
#include "dxbc/dxbc_module.h"
#include "util/log/log.h"

namespace dxvk { Logger Logger::s_instance("shader-spv-compiler.log"); }

static std::string escape(const std::string& value) {
  std::string out;
  for (unsigned char c : value) {
    if (c == '"' || c == '\\') { out += '\\'; out += char(c); }
    else if (c < 32) out += ' ';
    else out += char(c);
  }
  return out;
}

// Explicit options, never the zero-initialized DxbcModuleInfo default profile.
static dxvk::DxbcOptions options(const char* path) {
  dxvk::DxbcOptions o;
  std::ifstream in(path);
  if (!in) throw std::runtime_error("cannot open option manifest");
  std::string key, line, extra;
  uint64_t value;
  std::set<std::string> seen;
  while (std::getline(in, line)) {
    if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
    std::istringstream row(line);
    if (!(row >> key >> value) || (row >> extra)) throw std::runtime_error("malformed compiler option");
    if (!seen.insert(key).second) throw std::runtime_error("duplicate compiler option: " + key);
#define BOOL_OPTION(name) if (key == #name) { if (value > 1) throw std::runtime_error("nonboolean option"); o.name = value; continue; }
    BOOL_OPTION(useDepthClipWorkaround)
    BOOL_OPTION(useStorageImageReadWithoutFormat)
    BOOL_OPTION(useSubgroupOpsForAtomicCounters)
    BOOL_OPTION(useDemoteToHelperInvocation)
    BOOL_OPTION(useSubgroupOpsForEarlyDiscard)
    BOOL_OPTION(useSdivForBufferIndex)
    BOOL_OPTION(enableRtOutputNanFixup)
    BOOL_OPTION(dynamicIndexedConstantBufferAsSsbo)
    BOOL_OPTION(zeroInitWorkgroupMemory)
    BOOL_OPTION(invariantPosition)
    BOOL_OPTION(forceTgsmBarriers)
    BOOL_OPTION(disableMsaa)
#undef BOOL_OPTION
    if (key == "minSsboAlignment") { o.minSsboAlignment = value; continue; }
    if (key == "floatControl") {
      if (value > 15) throw std::runtime_error("invalid floatControl bits");
      for (unsigned i = 0; i < 4; ++i)
        if (value & (1u << i)) o.floatControl.set(dxvk::DxbcFloatControlFlag(i));
      continue;
    }
    throw std::runtime_error("unknown compiler option: " + key);
  }
  if (!in.eof() || seen.size() != 14) throw std::runtime_error("expected fourteen explicit compiler options");
  return o;
}

int main(int argc, char** argv) {
  if (argc != 3) { std::cerr << "usage: compiler options.txt private-output-dir\n"; return 2; }
  try {
    const auto opts = options(argv[1]);
    std::string hash, path, line, extra;
    uint64_t offset, size;
    while (std::getline(std::cin, line)) {
      if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
      std::istringstream row(line);
      if (!(row >> hash >> offset >> size >> std::quoted(path)) || (row >> extra))
        throw std::runtime_error("malformed input manifest row");
      if (hash.size() != 64 || hash.find_first_not_of("0123456789abcdef") != std::string::npos)
        throw std::runtime_error("invalid SHA256 identifier");
      try {
        if (size < 32 || size > 1048576 || offset > uint64_t(std::numeric_limits<std::streamoff>::max()) - size)
          throw std::runtime_error("invalid input range");
        std::ifstream input(path, std::ios::binary);
        input.seekg(std::streamoff(offset));
        std::vector<char> bytes(size);
        input.read(bytes.data(), std::streamsize(size));
        if (!input || uint64_t(input.gcount()) != size) throw std::runtime_error("short input read");
        dxvk::DxbcReader reader(bytes.data(), bytes.size());
        dxvk::DxbcModule module(reader);
        dxvk::DxbcModuleInfo info{};
        info.options = opts;
        const auto shader = module.compile(info, hash);
        const std::string output = std::string(argv[2]) + "/" + hash + ".spv";
        std::ofstream out(output, std::ios::binary);
        shader->dump(out);
        out.close();
        if (!out) throw std::runtime_error("SPIR-V output failed");
        const auto iface = shader->interfaceSlots();
        std::cout << "{\"hash\":\"" << hash << "\",\"compiled\":true,\"vk_stage\":"
                  << unsigned(shader->stage()) << ",\"push_constant_offset\":" << iface.pushConstOffset
                  << ",\"push_constant_size\":" << iface.pushConstSize << "}\n";
      } catch (const dxvk::DxvkError& error) {
        std::cout << "{\"hash\":\"" << hash << "\",\"compiled\":false,\"reason\":\"" << escape(error.message()) << "\"}\n";
      } catch (const std::exception& error) {
        std::cout << "{\"hash\":\"" << hash << "\",\"compiled\":false,\"reason\":\"" << escape(error.what()) << "\"}\n";
      }
      std::cout.flush();
    }
    if (!std::cin.eof()) throw std::runtime_error("malformed input manifest");
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 2; }
  return 0;
}
