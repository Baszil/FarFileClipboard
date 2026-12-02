// Exercise the real implementation without Far's UI or the Explorer ZIP provider.
#include "../src/plugin.cpp"
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;

static void Check(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
    std::cout << "PASS: " << message << '\n';
}

static void Write(const fs::path& path, const char* bytes)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << bytes;
    out.close();
    if (!out) throw std::runtime_error("Cannot create fixture");
}

int main()
{
    try
    {
        ShellMergeStage stage;
        Check(SUCCEEDED(stage.Create()), "create isolated temporary directory");
        const fs::path root(stage.Root), src = root / L"source", dst = root / L"destination";
        fs::create_directories(src / L"Effects" / L"QWAmbl3_1");
        fs::create_directories(src / L"Effects" / L"empty");
        fs::create_directories(dst / L"Effects");
        fs::create_directories(dst / L"Backup");
        const auto relative = fs::path(L"Effects") / L"existing.txt";
        const auto newFile = fs::path(L"Effects") / L"QWAmbl3_1" / L"new.txt";
        Write(src / relative, "NEW");
        Write(dst / relative, "OLD");
        Write(src / newFile, "NEW EFFECT");
        Write(dst / L"Backup" / L"keep.txt", "KEEP");
        stage.Sources.push_back(src.wstring());
        stage.Targets.push_back(dst.wstring());
        std::wstring errorPath;
        Check(VerifyStagedFile(src / relative, dst / relative) == HRESULT_FROM_WIN32(ERROR_CRC),
              "detect same-length stale content");
        Check(FAILED(VerifyStagedMerge(stage, errorPath)), "detect incomplete destination");
        int rc = 0;
        bool aborted = false, unsupported = false;
        Check(RunCancellableFileSystemOperation(FO_COPY, stage.Sources, stage.Targets,
              FOF_MULTIDESTFILES, rc, aborted, unsupported), "native recursive merge");
        Check(SUCCEEDED(VerifyStagedMerge(stage, errorPath)), "verify merged bytes and directories");
        Check(fs::is_regular_file(dst / newFile), "new nested file present");
        Check(fs::is_directory(dst / L"Effects" / L"empty"), "empty directory present");
        std::ifstream keep(dst / L"Backup" / L"keep.txt", std::ios::binary);
        std::string contents((std::istreambuf_iterator<char>(keep)), std::istreambuf_iterator<char>());
        keep.close();
        Check(contents == "KEEP", "destination-only file preserved");
        fs::remove(dst / newFile);
        Check(FAILED(VerifyStagedMerge(stage, errorPath)) && errorPath == (dst / newFile).wstring(),
              "missing nested file reported with path");
        g_ProgressCancelRequested.store(true);
        const auto cancelled = VerifyStagedMerge(stage, errorPath);
        g_ProgressCancelRequested.store(false);
        Check(cancelled == E_ABORT, "verification cancellation");
        FileOperationProgressSink sink;
        sink.PostCopyItem(0, nullptr, nullptr, nullptr, COPYENGINE_S_USER_IGNORED, nullptr);
        Check(FAILED(sink.Result()), "Shell skipped copy treated as incomplete");
        FileOperationProgressSink sink2;
        sink2.PostMoveItem(0, nullptr, nullptr, nullptr, E_ACCESSDENIED, nullptr);
        sink2.FinishOperations(S_OK);
        Check(sink2.Result() == E_ACCESSDENIED, "first item failure survives successful final status");
        FileOperationProgressSink sink3;
        sink3.FinishOperations(E_FAIL);
        Check(sink3.Result() == E_FAIL, "final failure captured");
        return 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << "FAIL: " << e.what() << '\n';
        return 1;
    }
}
