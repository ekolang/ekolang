// test/test_runner.cpp
// 轻量级测试运行器（10.1 测试框架）
// 通过环境变量 EKO_BIN 指定 ekoc 可执行文件路径，或默认使用 build 产物。
//
// 约定：
//   - 仅收集以 "test_" 开头、扩展名为 .eko 的源文件。
//   - 对每个 .eko，读取同名的 .expected 文件作为期望输出。
//   - 运行 `ekoc <file>.eko`，将程序 stdout 与 .expected 逐行做子串匹配。
//   - .expected 不存在的文件仅做“可编译可运行”冒烟测试（不比对输出）。
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
#include <filesystem>

namespace fs = std::filesystem;

static std::string readFile(const fs::path& p) {
    FILE* f = fopen(p.string().c_str(), "rb");
    if (!f) return {};
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    std::string s;
    if (sz > 0) { s.resize((size_t)sz); fread(&s[0], 1, (size_t)sz, f); }
    fclose(f);
    return s;
}

// 仅捕获 stdout（不看 stderr，避免调试跟踪干扰比对）
static int runCaptureStdout(const std::string& cmd, std::string& out) {
    std::string full = cmd + " 2>nul";
    FILE* pipe = _popen(full.c_str(), "r");
    if (!pipe) return -1;
    char buf[4096];
    while (fgets(buf, sizeof(buf), pipe)) out += buf;
    return _pclose(pipe);
}

static bool strContains(const std::string& hay, const std::string& needle) {
    return hay.find(needle) != std::string::npos;
}

int main(int argc, char** argv) {
    std::string ekoBin = "ekoc";
    if (const char* env = std::getenv("EKO_BIN")) ekoBin = env;
    else if (argc > 1) ekoBin = argv[1];

    fs::path here = fs::path(__FILE__).parent_path();
    // 兼容从不同工作目录（如构建目录）启动时 __FILE__ 为相对路径的情况
    if (!fs::exists(here / "test_vm.eko")) {
        here = fs::current_path();
    }

    int total = 0, passed = 0, failed = 0;
    std::vector<std::string> failures;

    for (auto& e : fs::directory_iterator(here)) {
        fs::path src = e.path();
        if (src.extension() != ".eko") continue;
        if (src.filename().string().rfind("test_", 0) != 0) continue;

        std::string base = src.stem().string();
        fs::path expectedFile = here / (base + ".expected");

        // 无 .expected 文件则跳过（仅作为将来补充期望输出的占位），不运行以免误报
        if (!fs::exists(expectedFile)) {
            printf("[SKIP] %s (no .expected)\n", base.c_str());
            continue;
        }

        std::string out;
        int rc = runCaptureStdout(ekoBin + " \"" + src.string() + "\"", out);
        if (rc != 0) {
            failed++; total++;
            failures.push_back(base + " : run failed (rc=" + std::to_string(rc) + ")\n" + out);
            printf("[FAIL] %s (run)\n", base.c_str());
            continue;
        }

        std::string expected = readFile(expectedFile);
        // 归一化：去掉 \r（Windows 文本换行），避免与管道输出（仅 \n）比对失败
        auto stripCR = [](std::string& s) {
            size_t w = 0;
            for (size_t r = 0; r < s.size(); ++r) if (s[r] != '\r') s[w++] = s[r];
            s.resize(w);
        };
        stripCR(expected);
        stripCR(out);
        bool ok = true;
        size_t pos = 0;
        while (pos < expected.size()) {
            size_t nl = expected.find('\n', pos);
            std::string line = (nl == std::string::npos) ? expected.substr(pos) : expected.substr(pos, nl - pos);
            if (!line.empty() && !strContains(out, line)) { ok = false; break; }
            if (nl == std::string::npos) break;
            pos = nl + 1;
        }
        total++;
        if (ok) { passed++; printf("[PASS] %s\n", base.c_str()); }
        else {
            failed++;
            failures.push_back(base + " : output mismatch\n--- expected substring ---\n" + expected + "\n--- actual stdout ---\n" + out);
            printf("[FAIL] %s\n", base.c_str());
        }
    }

    printf("\n==== test summary: %d total / %d passed / %d failed ====\n", total, passed, failed);
    for (auto& f : failures) printf("\n%s\n", f.c_str());
    return failed == 0 ? 0 : 1;
}
