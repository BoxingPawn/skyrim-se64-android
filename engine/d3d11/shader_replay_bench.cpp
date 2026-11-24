/* Standalone HOST DXVK shader-replay benchmark (worker se64-vb-shadercache).
 *
 * Replays the private captured original SkyrimSE DXBC shaders (captured in
 * .work/agents/se64-fp64/native-local/asset-local-[run]/original-shader-[stage]-N.dxbc)
 * through the HOST DXVK v1.9.2 build (native-local/dxgi-headless) and times
 *  - ID3D11Device::CreateVertexShader / CreatePixelShader /
 *    CreateComputeShader  (DXBC parse + synchronous SPIR-V translation)
 *  - ID3D11Device::CreateInputLayout (signature parse)
 *  - first Draw()+Flush()+event completion per VS/PS pair (includes deferred
 *    pipeline compilation, queue execution and GPU work)
 * with per-stage totals, mean/min/max, plus per-file JSON records.
 *
 * The shaders are ORIGINAL private game bytes; this binary only reads them
 * from a read-only path and never copies them into Git. No game state, no
 * device, no SE64 guest CPU is involved.
 *
 * Build/run: see shader_replay_bench.sh.
 */
#include "d3d11.h"
#include "dxgi.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <dirent.h>
#include <map>
#include <string>
#include <sys/stat.h>
#include <vector>
#include <thread>

using namespace std::chrono;

namespace {

struct ShaderFile {
  std::string path;
  std::string stage;   // "VS" | "PS" | "CS"
  std::vector<uint8_t> bytes;
  uint64_t hash[2];
};

struct StageStats {
  const char* stage = "";
  uint64_t count = 0;
  double total_ms = 0.0;
  double min_ms = 1e30;
  double max_ms = 0.0;
  std::vector<double> samples;
  void add(double ms) {
    count += 1;
    total_ms += ms;
    min_ms = std::min(min_ms, ms);
    max_ms = std::max(max_ms, ms);
    samples.push_back(ms);
  }
  double mean() const { return count ? total_ms / double(count) : 0.0; }
  double p(double q) const {
    if (samples.empty()) return 0.0;
    std::vector<double> s(samples);
    std::sort(s.begin(), s.end());
    size_t i = size_t(q * double(s.size() - 1) + 0.5);
    return s[i];
  }
};

double now_ms() {
  static const steady_clock::time_point t0 = steady_clock::now();
  return duration<double, std::milli>(steady_clock::now() - t0).count();
}

// 128-bit FNV-1a, only used to dedupe identical DXBC inside one process run.
void fnv128(const uint8_t* p, size_t n, uint64_t h[2]) {
  uint64_t lo = 0xcbf29ce484222325ULL, hi = 0xb729bec1530c22afULL;
  for (size_t i = 0; i < n; ++i) {
    uint64_t byte = p[i];
    uint64_t lo2 = lo ^ byte;
    uint64_t hi2 = hi ^ (byte >> 7);
    lo = lo2 * 0x100000001b3ULL;
    hi = hi2 * 0x100000001b3ULL;
  }
  h[0] = lo; h[1] = hi;
}

bool read_file(const std::string& path, std::vector<uint8_t>* out) {
  FILE* f = fopen(path.c_str(), "rb");
  if (!f) return false;
  struct stat st;
  if (fstat(fileno(f), &st) != 0 || st.st_size < 16) { fclose(f); return false; }
  out->resize(size_t(st.st_size));
  bool ok = fread(out->data(), 1, out->size(), f) == out->size();
  fclose(f);
  return ok;
}

void collect(const std::string& dir, const std::string& prefix,
             std::vector<std::string>* out) {
  DIR* d = opendir(dir.c_str());
  if (!d) return;
  struct dirent* e;
  while ((e = readdir(d)) != nullptr) {
    std::string n = e->d_name;
    if (n.size() > prefix.size() && n.compare(0, prefix.size(), prefix) == 0)
      out->push_back(dir + "/" + n);
  }
  closedir(d);
  std::sort(out->begin(), out->end());
}

bool load_corpus(const std::string& root, std::vector<ShaderFile>* vs,
                 std::vector<ShaderFile>* ps, std::vector<ShaderFile>* cs,
                 uint64_t* files_seen) {
  std::vector<std::string> dirs;
  DIR* d = opendir(root.c_str());
  if (!d) return false;
  struct dirent* e;
  while ((e = readdir(d)) != nullptr) {
    std::string n = e->d_name;
    if (n.compare(0, 12, "asset-local-") == 0)
      dirs.push_back(root + "/" + n);
  }
  closedir(d);
  std::sort(dirs.begin(), dirs.end());

  std::map<std::pair<uint64_t, uint64_t>, ShaderFile> uniq;
  for (const std::string& dir : dirs) {
    std::vector<std::string> files;
    collect(dir, "original-shader-", &files);
    for (const std::string& path : files) {
      const size_t s = path.find("original-shader-");
      std::string tail = path.substr(s + strlen("original-shader-"));
      std::string stage;
      if (tail.compare(0, 3, "VS-") == 0) stage = "VS";
      else if (tail.compare(0, 3, "PS-") == 0) stage = "PS";
      else if (tail.compare(0, 3, "CS-") == 0) stage = "CS";
      else continue;
      ShaderFile f;
      f.path = path;
      f.stage = stage;
      if (!read_file(path, &f.bytes)) continue;
      fnv128(f.bytes.data(), f.bytes.size(), f.hash);
      *files_seen += 1;
      uniq[std::make_pair(f.hash[0], f.hash[1])] = f;
    }
  }
  for (auto& kv : uniq) {
    if (kv.second.stage == "VS") vs->push_back(kv.second);
    else if (kv.second.stage == "PS") ps->push_back(kv.second);
    else cs->push_back(kv.second);
  }
  return !vs->empty();
}

struct DxbcInput {
  std::string semantic;
  uint32_t index = 0;
  uint32_t component_type = 3;
};

bool parse_isgn(const std::vector<uint8_t>& b, std::vector<DxbcInput>* out) {
  if (b.size() < 32) return false;
  if (memcmp(b.data(), "DXBC", 4) != 0) return false;
  uint32_t chunk_count;
  memcpy(&chunk_count, b.data() + 28, 4);
  if (chunk_count == 0 || chunk_count > 64) return false;
  // The DXBC chunk table is an array of 4-byte chunk offsets; each chunk is
  // fourcc + u32 size + data. ISGN entry names are relative to the fourcc.
  for (uint32_t i = 0; i < chunk_count; ++i) {
    size_t toff = 32 + size_t(i) * 4;
    if (toff + 4 > b.size()) return false;
    uint32_t coff;
    memcpy(&coff, b.data() + toff, 4);
    if (size_t(coff) + 16 > b.size()) continue;
    if (memcmp(b.data() + coff, "ISGN", 4) != 0) continue;
    const uint8_t* c = b.data() + coff;
    uint32_t csize, n;
    memcpy(&csize, c + 4, 4);
    memcpy(&n, c + 8, 4);
    if (csize < 16 || size_t(coff) + 8 + csize > b.size() || n > 32) return false;
    for (uint32_t k = 0; k < n; ++k) {
      size_t e = 16 + size_t(k) * 24;
      if (e + 24 > csize) return false;
      uint32_t name_off, sem_idx, sysval, ctype;
      memcpy(&name_off, c + e, 4);
      memcpy(&sem_idx, c + e + 4, 4);
      memcpy(&sysval, c + e + 8, 4);
      memcpy(&ctype, c + e + 12, 4);
      // Names are relative to the chunk data after fourcc + size and can end
      // at the padded chunk boundary, so validate against the file bounds.
      if (size_t(coff) + 8 + size_t(name_off) >= b.size()) return false;
      DxbcInput in;
      in.semantic = std::string(reinterpret_cast<const char*>(c) + 8 + name_off);
      in.index = sem_idx;
      in.component_type = sysval ? 3 : ctype;
      out->push_back(in);
    }
    return true;
  }
  return false;
}

const char* kOutJson = nullptr;

void print_stage(FILE* f, const StageStats& s) {
  fprintf(f, "{\"stage\":\"%s\",\"count\":%llu,\"total_ms\":%.3f,\"mean_ms\":%.4f,"
             "\"min_ms\":%.4f,\"p50_ms\":%.4f,\"p95_ms\":%.4f,\"max_ms\":%.4f}",
          s.stage, (unsigned long long)s.count, s.total_ms, s.mean(),
          s.count ? s.min_ms : 0.0, s.p(0.5), s.p(0.95),
          s.count ? s.max_ms : 0.0);
}

}  // namespace

int main(int argc, char** argv) {
  const char* corpus_root = nullptr;
  const char* label = "default";
  int repeat = 3;
  int draw_pairs = 8;
  int keep_objects = 1;
  for (int i = 1; i < argc; ++i) {
    if (!strcmp(argv[i], "--corpus") && i + 1 < argc) corpus_root = argv[++i];
    else if (!strcmp(argv[i], "--out") && i + 1 < argc) kOutJson = argv[++i];
    else if (!strcmp(argv[i], "--label") && i + 1 < argc) label = argv[++i];
    else if (!strcmp(argv[i], "--repeat") && i + 1 < argc) repeat = atoi(argv[++i]);
    else if (!strcmp(argv[i], "--draw-pairs") && i + 1 < argc) draw_pairs = atoi(argv[++i]);
    else if (!strcmp(argv[i], "--release") && i + 1 < argc) keep_objects = atoi(argv[++i]);
  }
  if (!corpus_root || !kOutJson) {
    fprintf(stderr, "usage: %s --corpus DIR --out JSON [--label L] [--repeat N] "
                    "[--draw-pairs N] [--release 0|1]\n", argv[0]);
    return 2;
  }

  std::vector<ShaderFile> vs, ps, cs;
  uint64_t files_seen = 0;
  if (!load_corpus(corpus_root, &vs, &ps, &cs, &files_seen)) {
    fprintf(stderr, "no shader captures under %s\n", corpus_root);
    return 1;
  }
  fprintf(stderr, "corpus: %llu files -> %zu VS %zu PS %zu CS unique\n",
          (unsigned long long)files_seen, vs.size(), ps.size(), cs.size());

  // Device creation through the HOST DXVK build (llvmpipe ICD chosen by env).
  ID3D11Device* device = nullptr;
  const D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
  D3D_FEATURE_LEVEL fl_out = fl;
  double t0 = now_ms();
  HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                  0, &fl, 1, D3D11_SDK_VERSION,
                                  &device, &fl_out, nullptr);
  double device_ms = now_ms() - t0;
  if (hr != S_OK || !device) {
    fprintf(stderr, "D3D11CreateDevice failed hr=0x%08lx\n", (long)hr);
    return 1;
  }
  ID3D11DeviceContext* ctx = nullptr;
  device->GetImmediateContext(&ctx);

  StageStats s_vs{"VS"}, s_ps{"PS"}, s_cs{"CS"}, s_il{"InputLayout"};
  StageStats s_draw{"DrawFlushEventFirstPair"}, s_draw_repeat{"DrawFlushEventRepeat"};
  ID3D11Query* completion = nullptr;
  D3D11_QUERY_DESC completion_desc = { D3D11_QUERY_EVENT, 0 };
  if (device->CreateQuery(&completion_desc, &completion) != S_OK || !completion) return 1;
  auto finish_draw = [&]() {
    // Flush only submits work. Waiting for the event includes deferred pipeline
    // compilation and GPU completion; this is not compiler CPU time alone.
    ctx->End(completion);
    ctx->Flush();
    const double deadline = now_ms() + 30000.0;
    for (;;) {
      BOOL finished = FALSE;
      HRESULT status = ctx->GetData(completion, &finished, sizeof finished, D3D11_ASYNC_GETDATA_DONOTFLUSH);
      if (status == S_OK && finished) return true;
      if ((status != S_OK && status != S_FALSE) || now_ms() >= deadline) return false;
      std::this_thread::sleep_for(std::chrono::microseconds(50));
    }
  };
  std::vector<ID3D11VertexShader*> vs_objs;
  std::vector<ID3D11PixelShader*> ps_objs;
  std::vector<ID3D11ComputeShader*> cs_objs;
  std::vector<std::vector<uint8_t>> vs_kept_code;

  for (int rep = 0; rep < repeat; ++rep) {
    for (size_t i = 0; i < vs.size(); ++i) {
      ID3D11VertexShader* obj = nullptr;
      double a = now_ms();
      hr = device->CreateVertexShader(vs[i].bytes.data(), vs[i].bytes.size(), nullptr, &obj);
      s_vs.add(now_ms() - a);
      if (hr != S_OK) { fprintf(stderr, "CreateVertexShader[%zu] hr=0x%08lx\n", i, (long)hr); continue; }
      if (rep == 0 && keep_objects) { vs_objs.push_back(obj); vs_kept_code.push_back(vs[i].bytes); }
      else obj->Release();
    }
    for (size_t i = 0; i < ps.size(); ++i) {
      ID3D11PixelShader* obj = nullptr;
      double a = now_ms();
      hr = device->CreatePixelShader(ps[i].bytes.data(), ps[i].bytes.size(), nullptr, &obj);
      s_ps.add(now_ms() - a);
      if (hr != S_OK) { fprintf(stderr, "CreatePixelShader[%zu] hr=0x%08lx\n", i, (long)hr); continue; }
      if (rep == 0 && keep_objects) ps_objs.push_back(obj);
      else obj->Release();
    }
    for (size_t i = 0; i < cs.size(); ++i) {
      ID3D11ComputeShader* obj = nullptr;
      double a = now_ms();
      hr = device->CreateComputeShader(cs[i].bytes.data(), cs[i].bytes.size(), nullptr, &obj);
      s_cs.add(now_ms() - a);
      if (hr != S_OK) { fprintf(stderr, "CreateComputeShader[%zu] hr=0x%08lx\n", i, (long)hr); continue; }
      if (rep == 0 && keep_objects) cs_objs.push_back(obj);
      else obj->Release();
    }
  }

  // Input layouts + first-draw pipeline compile for the first draw_pairs VS.
  const size_t pairs = std::min<size_t>(std::min(vs_objs.size(), ps_objs.size()),
                                        size_t(draw_pairs > 0 ? draw_pairs : 0));
  ID3D11RenderTargetView* rtv = nullptr;
  ID3D11Buffer* vbo = nullptr;
  if (pairs > 0) {
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = 64; td.Height = 64; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;
    ID3D11Texture2D* tex = nullptr;
    if (device->CreateTexture2D(&td, nullptr, &tex) == S_OK && tex) {
      device->CreateRenderTargetView(tex, nullptr, &rtv);
      tex->Release();
    }
    D3D11_BUFFER_DESC bd = {};
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.ByteWidth = 16 * 16 * 3;  // 16 float4 registers x 3 vertices
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    std::vector<float> zero(16 * 16 * 3, 0.0f);
    D3D11_SUBRESOURCE_DATA idata = { zero.data(), 0, 0 };
    device->CreateBuffer(&bd, &idata, &vbo);
  }
  ID3D11InputLayout* last_layout = nullptr;
  for (size_t i = 0; i < pairs; ++i) {
    std::vector<DxbcInput> inputs;
    if (!parse_isgn(vs_kept_code[i], &inputs)) {
      fprintf(stderr, "pair %zu: ISGN parse failed\n", i);
      continue;
    }
    fprintf(stderr, "pair %zu: ISGN has %zu inputs:", i, inputs.size());
    for (const DxbcInput& in : inputs)
      fprintf(stderr, " %s%u", in.semantic.c_str(), in.index);
    fprintf(stderr, "\n");
    std::vector<D3D11_INPUT_ELEMENT_DESC> elems;
    for (const DxbcInput& in : inputs) {
      D3D11_INPUT_ELEMENT_DESC e = {};
      e.SemanticName = in.semantic.c_str();
      e.SemanticIndex = in.index;
      e.Format = in.component_type == 2 ? DXGI_FORMAT_R32G32B32A32_SINT
                : in.component_type == 1 ? DXGI_FORMAT_R32G32B32A32_UINT
                : DXGI_FORMAT_R32G32B32A32_FLOAT;
      e.InputSlot = 0;
      e.AlignedByteOffset = D3D11_APPEND_ALIGNED_ELEMENT;
      e.InputSlotClass = D3D11_INPUT_PER_VERTEX_DATA;
      elems.push_back(e);
    }
    ID3D11InputLayout* layout = nullptr;
    double a = now_ms();
    hr = device->CreateInputLayout(elems.data(), UINT(elems.size()),
                                   vs_kept_code[i].data(), vs_kept_code[i].size(),
                                   &layout);
    s_il.add(now_ms() - a);
    if (hr != S_OK || !layout) {
      fprintf(stderr, "pair %zu: CreateInputLayout hr=0x%08lx (%zu elems)\n",
              i, (long)hr, elems.size());
      continue;
    }
    UINT stride = 256;
    UINT offset = 0;
    D3D11_VIEWPORT vp = { 0, 0, 64, 64, 0.0f, 1.0f };
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    ctx->RSSetViewports(1, &vp);
    ctx->IASetInputLayout(layout);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->IASetVertexBuffers(0, 1, &vbo, &stride, &offset);
    ctx->VSSetShader(vs_objs[i], nullptr, 0);
    ctx->PSSetShader(ps_objs[i], nullptr, 0);
    // Measure submitted and completed work, including any first-use compilation.
    // The arbitrary VS/PS pair is not a Skyrim render-state equivalence proof.
    double b = now_ms();
    ctx->Draw(3, 0);
    if (!finish_draw()) { fprintf(stderr, "first draw completion failed/timeout\n"); return 1; }
    s_draw.add(now_ms() - b);
    double c = now_ms();
    ctx->Draw(3, 0);
    if (!finish_draw()) { fprintf(stderr, "repeat draw completion failed/timeout\n"); return 1; }
    s_draw_repeat.add(now_ms() - c);
    if (last_layout) last_layout->Release();
    last_layout = layout;
  }
  if (last_layout) last_layout->Release();

  double device_release_ms = now_ms();
  for (auto o : vs_objs) o->Release();
  for (auto o : ps_objs) o->Release();
  for (auto o : cs_objs) o->Release();
  if (vbo) vbo->Release();
  if (rtv) rtv->Release();
  completion->Release();
  ctx->Release();
  device->Release();
  device_release_ms = now_ms() - device_release_ms;

  double shader_create_total = s_vs.total_ms + s_ps.total_ms + s_cs.total_ms;
  uint64_t shader_create_count = s_vs.count + s_ps.count + s_cs.count;

  FILE* f = fopen(kOutJson, "w");
  fprintf(f, "{\"label\":\"%s\",\"corpus_root\":\"%s\",\"files_seen\":%llu,"
             "\"unique\":%zu,\"device_create_ms\":%.3f,"
             "\"shader_create_count\":%llu,\"shader_create_total_ms\":%.3f,"
             "\"stages\":[", label, corpus_root, (unsigned long long)files_seen,
          vs.size() + ps.size() + cs.size(), device_ms,
          (unsigned long long)shader_create_count, shader_create_total);
  print_stage(f, s_vs); fprintf(f, ",");
  print_stage(f, s_ps); fprintf(f, ",");
  print_stage(f, s_cs); fprintf(f, ",");
  print_stage(f, s_il);
  fprintf(f, "],\"draw\":{");
  fprintf(f, "\"pairs\":%zu,", pairs);
  fprintf(f, "\"first\":");
  print_stage(f, s_draw); fprintf(f, ",\"repeat\":");
  print_stage(f, s_draw_repeat);
  fprintf(f, "},\"draw_waits_for_gpu\":true,\"draw_time_includes_queue_and_gpu\":true,"
             "\"original_pipeline_state_equivalence\":false,\"release_ms\":%.3f}\n", device_release_ms);
  fclose(f);
  fprintf(stderr, "done: create %llu shaders in %.1f ms (%.2f ms/shader), "
          "first-draw mean %.2f ms, repeat-draw mean %.4f ms\n",
          (unsigned long long)shader_create_count, shader_create_total,
          shader_create_count ? shader_create_total / double(shader_create_count) : 0.0,
          s_draw.mean(), s_draw_repeat.mean());
  return 0;
}
