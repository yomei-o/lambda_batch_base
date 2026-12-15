// MP4 → ナンバープレートの一覧（CSV と JSON）。Batch の「plate」ジョブが使う。
//
//   lpr_video --models DIR --out DIR [--threads N] [--start S] [--end S] [--coarse 0.5] [--engine E] input.mp4
//
// 推論は既定で自前のインタプリタ（CPU、依存なし）。-DLPR_ORT_DIR=<ONNX Runtime> でビルドすると ONNX Runtime も
// 使えて、既定がそちらになる（--engine ort。CUDA が使えれば GPU、無ければ CPU と言って CPU で）。
// --engine builtin で自前のものに戻せる。モデル（onnx）はどちらも同じ。
// 中身は lpr_analyzer_cpp（https://github.com/yomei-o/lpr_analyzer_cpp）のブラウザ版と同じ解析
// （lpr_analyzer.hpp: yolo_lpr_cpp の検出・4 隅補正・認識 ＋ 追跡）。MP4 の読み込みと H.264 のデコードは
// 同梱の mediakit（FFmpeg 7.1.1 を平坦化したもの）なので、ffmpeg コマンドは要らない。
//
// 長い動画は時間で N 個に分けて、スレッドごとに別の reader / decoder / 解析器で並べて解く。
// 区間 k は start_k - OVERLAP から解き始め、end_k を過ぎても追っている車がいれば追い終わるまで（最大 TAIL 秒）
// 続ける。結果は最初に見えた時刻（t_first）が [start_k, end_k) にあるものだけを区間 k が出す。
// 画面全体を検出する時刻（--coarse の間隔）は、どの区間も --start から数えた同じ時刻にそろえる。
// こうすると、分け方を変えても 1 本で通したときと同じコマを見る（1 コマしか写らない車も分け方で落ちない）。
//
// --models DIR に置くもの（lpr_analyzer_cpp のブラウザ版の「自前学習（BSD）」と同じ組み合わせ）:
//   plate_det_640.onnx  plate_det_320.onnx  plate_ocr.onnx  plate_corner.onnx  labels.txt
//
// 出力: DIR/plates.csv（UTF-8 BOM 付き、Excel でそのまま開ける）、DIR/plates.json、
//       DIR/progress.json（途中経過。ワーカーがログに出す）
#include "lpr_analyzer.hpp"
#include "mk_codec.h"

#include <algorithm>
#include <cmath>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#ifdef _OPENMP
#include <omp.h>
#endif
#ifdef LPR_ORT
#include <map>
#include <memory>
#include <onnxruntime_cxx_api.h>
#endif

namespace {

const double OVERLAP = 5.0;  // s。前の区間の終わりから少し前から解き始めて、追跡を立ち上げておく
const double TAIL = 30.0;    // s。区間の終わりを過ぎて、追っている車を追い続ける長さの上限

std::string arg_of(int argc, char** argv, const char* k, const char* def) {
  for (int i = 1; i + 1 < argc; ++i)
    if (!std::strcmp(argv[i], k)) return argv[i + 1];
  return def;
}

std::string read_text(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

double now_s() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

#ifdef LPR_ORT
// ---- ONNX Runtime: onx::run_onnx の差し替え口（batch/lpr/lpr_ort_hook.patch）から呼ばれる ----
// グラフ（onx::Graph のアドレス）ごとに 1 つのセッション。区間のスレッドはそれぞれ自分のグラフを持つ
struct OrtSession {
  std::unique_ptr<Ort::Session> s;
  std::vector<std::string> in, out;
};
std::mutex ort_mu;
// 終了時に壊さない（静的なものの壊れる順番で、セッションが Env より後に壊れると落ちる。後片付けは OS に任せる）
std::map<const onx::Graph*, OrtSession>& ort_sessions = *new std::map<const onx::Graph*, OrtSession>;
std::atomic<bool> ort_said{false};

Ort::Env& ort_env() {
  static Ort::Env* e = new Ort::Env(ORT_LOGGING_LEVEL_WARNING, "lpr_video");  // 壊さない（上と同じ理由）
  return *e;
}

#ifdef _WIN32
std::wstring ort_path(const std::string& s) { return std::wstring(s.begin(), s.end()); }  // モデルの場所は ASCII
#else
const std::string& ort_path(const std::string& s) { return s; }
#endif

// cuda: CUDA を試す（失敗したら CPU で続けて、そう言う）
bool ort_open(const onx::Graph* g, const std::string& path, bool cuda, std::string& err) {
  try {
    ort_env();  // 先に Env を作る（無いまま CUDA を足すと「DefaultLogger が無い」で失敗する）
    Ort::SessionOptions so;
    so.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
    so.SetIntraOpNumThreads(1);  // CPU のときも区間のスレッドで並べる
    std::string dev = "CPU";
    if (cuda) {
      try {
        OrtCUDAProviderOptions co{};
        so.AppendExecutionProvider_CUDA(co);
        dev = "CUDA";
      } catch (const Ort::Exception& e) {
        if (!ort_said.exchange(true)) std::fprintf(stderr, "inference: CUDA is not available (%s); using CPU\n", e.what());
      }
    }
    OrtSession os;
    os.s = std::make_unique<Ort::Session>(ort_env(), ort_path(path).c_str(), so);
    Ort::AllocatorWithDefaultOptions al;
    for (size_t i = 0; i < os.s->GetInputCount(); ++i) os.in.push_back(os.s->GetInputNameAllocated(i, al).get());
    for (size_t i = 0; i < os.s->GetOutputCount(); ++i) os.out.push_back(os.s->GetOutputNameAllocated(i, al).get());
    if (os.in.size() != 1) {
      err = path + ": expected 1 input";
      return false;
    }
    if (dev == "CUDA" && !ort_said.exchange(true)) std::fprintf(stderr, "inference: onnxruntime %s, CUDA\n", OrtGetApiBase()->GetVersionString());
    std::lock_guard<std::mutex> lk(ort_mu);
    ort_sessions[g] = std::move(os);
    return true;
  } catch (const Ort::Exception& e) {
    err = path + ": " + e.what();
    return false;
  }
}

bool ort_run(const onx::Graph& g, const Tensor& x, std::map<std::string, Tensor>& out) {
  OrtSession* os = nullptr;
  {
    std::lock_guard<std::mutex> lk(ort_mu);
    auto it = ort_sessions.find(&g);
    if (it == ort_sessions.end()) return false;
    os = &it->second;
  }
  static const Ort::MemoryInfo mi = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
  Ort::Value in = Ort::Value::CreateTensor<float>(mi, x->data.data(), x->data.size(), x->shape.data(), x->shape.size());
  const char* in_name = os->in[0].c_str();
  std::vector<const char*> out_names;
  for (const std::string& n : os->out) out_names.push_back(n.c_str());
  std::vector<Ort::Value> r = os->s->Run(Ort::RunOptions{nullptr}, &in_name, &in, 1, out_names.data(), out_names.size());
  for (size_t i = 0; i < r.size(); ++i) {
    const auto info = r[i].GetTensorTypeAndShapeInfo();
    const float* p = r[i].GetTensorData<float>();
    out[os->out[i]] = from_data(info.GetShape(), std::vector<float>(p, p + info.GetElementCount()));
  }
  return true;
}
#endif

struct Shared {  // 全スレッドで読むだけのもの
  bool ort = false;   // ONNX Runtime で推論する
  bool cuda = true;   // そのとき CUDA を試す
  spec::Spec spec;
  lpa::Config cfg;
  std::string models;
  double t0 = 0, t1 = 0;  // 解く範囲（--start / --end）
};

struct Segment {
  int index = 0;
  double start = 0, end = 0;  // 担当（end は含まない）
  double t = 0;               // いまどこまで進んだか
  int analyzed = 0;
  double t_decode = 0, t_convert = 0, t_analyze = 0;  // 区間ごとの所要（秒。どこに時間がかかるかをログに出す）
  bool done = false;
  std::string error;
  std::vector<lpa::Result> results;
};

// 1 区間を解く。グラフは区間ごとに読み込む（モデルは小さいので、共有で悩むより安全）
void run_segment(const std::string& input, const Shared& sh, Segment& seg, int inner) {
#ifdef _OPENMP
  omp_set_num_threads(inner);  // 区間を並べるので、推論の中の並列はコアの残りだけ
#else
  (void)inner;
#endif
  onx::Graph det640 = onx::load_onnx(sh.models + "/plate_det_640.onnx");
  onx::Graph det320 = onx::load_onnx(sh.models + "/plate_det_320.onnx");
  onx::Graph ocr = onx::load_onnx(sh.models + "/plate_ocr.onnx");
  onx::Graph corner = onx::load_onnx(sh.models + "/plate_corner.onnx");
  if (det640.nodes.empty() || det320.nodes.empty() || ocr.nodes.empty()) {
    seg.error = "cannot load models from " + sh.models;
    seg.done = true;
    return;
  }
#ifdef LPR_ORT
  if (sh.ort) {
    std::string err;
    const std::pair<const onx::Graph*, const char*> gs[] = {
        {&det640, "plate_det_640.onnx"}, {&det320, "plate_det_320.onnx"}, {&ocr, "plate_ocr.onnx"}, {&corner, "plate_corner.onnx"}};
    for (const auto& [g, f] : gs)
      if (!g->nodes.empty() && !ort_open(g, sh.models + "/" + f, sh.cuda, err)) {
        seg.error = "onnxruntime: " + err;
        seg.done = true;
        return;
      }
  }
#endif
  lpa::Models m;
  m.det_full = &det640;
  m.det_roi = &det320;
  m.ocr = &ocr;
  m.corner = corner.nodes.empty() ? nullptr : &corner;
  m.spec = &sh.spec;

  lpa::Analyzer az;
  az.cfg = sh.cfg;
  mk::Mp4Reader reader;
  mk::VideoDecoder dec;
  mk::FrameConverter conv;
  mk::VideoFrame rgb;
  if (!reader.open(input) || !reader.info().has_video) {
    seg.error = "cannot open the video: " + reader.error();
    seg.done = true;
    return;
  }
  if (!dec.open(false)) {
    seg.error = "no H.264 decoder: " + dec.error();
    seg.done = true;
    return;
  }
  const double from = std::max(0.0, seg.start - (seg.index > 0 ? OVERLAP : 0.0));
  if (from > 0) reader.seek((int64_t)(from * 1e6));
  {  // 画面全体を見る時刻を --start からの格子にそろえる（区間の分け方で見るコマが変わらないように）
    const double ci = sh.cfg.coarse_interval;
    az.start_at(ci > 0 ? sh.t0 + std::ceil((from - sh.t0) / ci - 1e-9) * ci : from);
  }
  const bool last = seg.end > sh.t1;

  std::vector<mk::VideoFrame> out;
  auto handle = [&](std::vector<mk::VideoFrame>& frames) -> bool {  // false: 区間の終わりまで来た
    for (mk::VideoFrame& f : frames) {
      const double t = f.pts_us / 1e6;
      if (t < from) continue;  // シーク先の手前のキーフレームから出てくる分
      if (t >= seg.end) {  // 担当の終わり。追っている車がいれば追い終わるまで続ける
        if (last || t >= sh.t1 || t >= seg.end + TAIL || !az.tracking()) return false;
      } else {
        seg.t = t;
      }
      if (!az.wants(t)) continue;
      const double c0 = now_s();
      if (!conv.convert(f, rgb, mk::PixelFormat::RGB24)) {
        seg.error = "pixel conversion failed";
        return false;
      }
      const double c1 = now_s();
      az.process(m, rgb.data[0], rgb.width, rgb.height, t);
      seg.t_convert += c1 - c0;
      seg.t_analyze += now_s() - c1;
      ++seg.analyzed;
    }
    return true;
  };
  bool more = true;
  mk::Packet p;
  while (more && reader.read(p)) {
    if (p.type != mk::MediaType::Video) continue;
    out.clear();
    const double d0 = now_s();
    const bool ok = dec.decode(p, out);
    seg.t_decode += now_s() - d0;
    if (!ok) {
      seg.error = "decode: " + dec.error();
      break;
    }
    more = handle(out);
  }
  if (more) {
    out.clear();
    dec.drain(out);
    handle(out);
  }
  az.finish();
#ifdef LPR_ORT
  {  // この区間のセッションを閉じる（GPU のメモリを返す。終了時に Env より後に壊れて落ちるのも防ぐ）
    std::lock_guard<std::mutex> lk(ort_mu);
    for (const onx::Graph* g : {&det640, &det320, &ocr, &corner}) ort_sessions.erase(g);
  }
#endif
  for (const lpa::Result& r : az.results())
    if ((seg.index == 0 || r.t_first >= seg.start) && (last || r.t_first < seg.end)) seg.results.push_back(r);
  seg.t = seg.end;
  seg.done = true;
}

std::string csv_field(const std::string& s) {
  if (s.find_first_of(",\"\n") == std::string::npos) return s;
  std::string o = "\"";
  for (char c : s) o += (c == '"') ? std::string("\"\"") : std::string(1, c);
  return o + "\"";
}

}  // namespace

int main(int argc, char** argv) {
  std::string input = argc > 1 ? argv[argc - 1] : "";
  const std::string models = arg_of(argc, argv, "--models", "models");
  const std::string outdir = arg_of(argc, argv, "--out", ".");
  int threads = std::atoi(arg_of(argc, argv, "--threads", "0").c_str());
  if (threads <= 0) threads = (int)std::max(1u, std::thread::hardware_concurrency());
  if (input.empty() || input[0] == '-') {
    std::fprintf(stderr, "usage: lpr_video --models DIR --out DIR [--threads N] [--start S] [--end S] input.mp4\n");
    return 2;
  }

  {
    std::error_code ec;
    std::filesystem::create_directories(outdir, ec);  // 無ければ作る（手で試すとき）
  }
  Shared sh;
  sh.models = models;
  sh.spec = spec::parse(read_text(models + "/labels.txt"));
  if (sh.spec.groups.empty()) {
    std::fprintf(stderr, "no labels.txt in %s\n", models.c_str());
    return 1;
  }
  sh.cfg.coarse_interval = std::atof(arg_of(argc, argv, "--coarse", "0.5").c_str());
  sh.cfg.dense_interval = std::atof(arg_of(argc, argv, "--dense", "0.2").c_str());
  sh.cfg.min_legible = (float)std::atof(arg_of(argc, argv, "--min-legible", "0.5").c_str());
#ifdef LPR_ORT
  const std::string engine = arg_of(argc, argv, "--engine", "ort");
  sh.ort = engine == "ort" || engine == "ort-cpu";
  sh.cuda = engine == "ort";
  if (sh.ort) onx::external_runner() = &ort_run;
#else
  const std::string engine = arg_of(argc, argv, "--engine", "builtin");
#endif
  if (engine != "builtin" && !sh.ort) {
    std::fprintf(stderr, "unknown --engine %s (this build: builtin%s)\n", engine.c_str(),
#ifdef LPR_ORT
                 ", ort, ort-cpu"
#else
                 ""
#endif
    );
    return 2;
  }
  if (!sh.ort) std::fprintf(stderr, "inference: builtin (CPU)\n");

  double duration = 0;
  {
    mk::Mp4Reader r;
    if (!r.open(input) || !r.info().has_video) {
      std::fprintf(stderr, "cannot open the video: %s\n", r.error().c_str());
      return 1;
    }
    duration = r.info().duration_us / 1e6;
    std::fprintf(stderr, "video: %dx%d %.1f fps, %.1f s\n", r.info().width, r.info().height, r.info().fps, duration);
  }
  const double t0 = std::max(0.0, std::atof(arg_of(argc, argv, "--start", "0").c_str()));
  double t1 = std::atof(arg_of(argc, argv, "--end", "0").c_str());
  if (t1 <= 0 || t1 > duration) t1 = duration;
  if (t1 <= t0) {
    std::fprintf(stderr, "nothing to do (start %.1f, end %.1f)\n", t0, t1);
    return 1;
  }
  // 区間は 60 秒より短くしない（追跡の立ち上がりと重なりの分が無駄になる）
  sh.t0 = t0, sh.t1 = t1;
  int n = std::max(1, std::min(threads, (int)((t1 - t0) / 60.0)));
  std::vector<Segment> segs(n);
  for (int i = 0; i < n; ++i) {
    segs[i].index = i;
    segs[i].start = t0 + (t1 - t0) * i / n;
    segs[i].end = (i + 1 == n) ? t1 + 1e-3 : t0 + (t1 - t0) * (i + 1) / n;
    segs[i].t = segs[i].start;
  }
  std::fprintf(stderr, "segments: %d (threads %d)\n", n, threads);

  const double w0 = now_s();
  std::vector<std::thread> th;
  const int inner = std::max(1, threads / n);
  for (auto& s : segs) th.emplace_back([&input, &sh, &s, inner] { run_segment(input, sh, s, inner); });

  // 進み具合を 30 秒ごとに出す（progress.json と標準エラー）
  for (;;) {
    bool all = true;
    double done_s = 0;
    int analyzed = 0;
    size_t found = 0;
    for (auto& s : segs) {
      all = all && s.done;
      done_s += std::min(s.t, s.end) - s.start;
      analyzed += s.analyzed;
      found += s.results.size();
    }
    const double frac = std::min(1.0, done_s / (t1 - t0));
    const double el = now_s() - w0;
    char b[256];
    std::snprintf(b, sizeof b, "{\"fraction\":%.4f,\"elapsed\":%.0f,\"analyzed_frames\":%d,\"video_seconds\":%.0f}", frac, el,
                  analyzed, t1 - t0);
    std::ofstream(outdir + "/progress.json", std::ios::binary) << b;
    std::fprintf(stderr, "progress %.1f%% (%.0f s elapsed, %d frames analysed)\n", frac * 100, el, analyzed);
    if (all) break;
    for (int i = 0; i < 300 && !std::all_of(segs.begin(), segs.end(), [](const Segment& s) { return s.done; }); ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  for (auto& t : th) t.join();

  std::vector<const lpa::Result*> all;
  for (auto& s : segs) {
    if (!s.error.empty()) {
      std::fprintf(stderr, "segment %d: %s\n", s.index, s.error.c_str());
      return 1;
    }
    for (auto& r : s.results) all.push_back(&r);
  }
  std::stable_sort(all.begin(), all.end(), [](const lpa::Result* a, const lpa::Result* b) { return a->t_first < b->t_first; });

  std::string csv = "\xEF\xBB\xBF";  // Excel で文字化けしないように BOM
  csv += "no,time,t_first,t_last,plate,region,class,hiragana,number,num_conf,region_conf,frames,x1,y1,x2,y2\n";
  std::string js = "[\n";
  for (size_t i = 0; i < all.size(); ++i) {
    const lpa::Result& r = *all[i];
    char b[512];
    std::snprintf(b, sizeof b, "%zu,%s,%.2f,%.2f,", i + 1, lpa::fmt_time(r.t_first).c_str(), r.t_first, r.t_last);
    csv += b;
    csv += csv_field(r.plate.text) + "," + csv_field(r.plate.region) + "," + csv_field(r.plate.cls) + "," +
           csv_field(r.plate.hira) + "," + csv_field(r.number) + ",";
    std::snprintf(b, sizeof b, "%.3f,%.3f,%d,%.0f,%.0f,%.0f,%.0f\n", lpa::number_conf(r.conf), r.conf.empty() ? 0.f : r.conf[0],
                  r.frames, r.first_box.x1, r.first_box.y1, r.first_box.x2, r.first_box.y2);
    csv += b;
    js += "  " + lpa::result_json(r) + (i + 1 < all.size() ? ",\n" : "\n");
  }
  js += "]\n";
  std::ofstream(outdir + "/plates.csv", std::ios::binary) << csv;
  std::ofstream(outdir + "/plates.json", std::ios::binary) << js;
  int frames = 0;
  double td = 0, tc = 0, ta = 0;
  for (auto& s : segs) frames += s.analyzed, td += s.t_decode, tc += s.t_convert, ta += s.t_analyze;
  std::fprintf(stderr, "time (sum over segments): decode %.0f s, convert %.0f s, analyze %.0f s\n", td, tc, ta);
  std::fprintf(stderr, "done: %zu plates, %d frames analysed, %.0f s\n", all.size(), frames, now_s() - w0);
  return 0;
}
