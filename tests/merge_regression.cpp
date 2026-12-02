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
        // Repeat the actual production condition-variable handoff. A lost
        // notification would hang this test (CTest enforces a timeout).
        for (int i = 0; i < 256; ++i)
        {
            g_ProgressCancelPromptActive.store(true);
            std::thread waiter([] { WaitWhileProgressCancelPromptActive(); });
            if (i % 2) std::this_thread::yield();
            ClearProgressCancelPrompt();
            waiter.join();
        }
        Check(!g_ProgressCancelPromptActive.load(), "cancel confirmation wakeup");

        HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        Check(SUCCEEDED(co), "initialize test COM apartment");
        BackgroundShellPasteJob shellJob;
        IShellItem* sourceItem = nullptr;
        Check(SUCCEEDED(SHCreateItemFromParsingName(src.c_str(), nullptr,
              IID_PPV_ARGS(&sourceItem))) && sourceItem, "create Shell fixture item");
        IShellItemArray* sourceArray = nullptr;
        Check(SUCCEEDED(SHCreateShellItemArrayFromShellItem(sourceItem,
              IID_PPV_ARGS(&sourceArray))) && sourceArray, "create Shell fixture array");
        Check(SUCCEEDED(SnapshotShellIds(sourceArray, shellJob.SourceIds)), "snapshot absolute PIDLs");
        sourceArray->Release();
        sourceItem->Release();
        CoUninitialize();
        bool recreated = false;
        std::thread shellWorker([&] {
            auto report = [](const char* step, HRESULT hr) {
                std::cerr << "Shell recreation: " << step << " HRESULT=0x"
                          << std::hex << static_cast<unsigned long>(hr) << std::dec << '\n';
                return SUCCEEDED(hr);
            };
            HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            if (!report("CoInitializeEx", hr)) return;
            std::vector<PCIDLIST_ABSOLUTE> ids(shellJob.SourceIds.begin(), shellJob.SourceIds.end());
            IShellItemArray* array = nullptr;
            hr = SHCreateShellItemArrayFromIDLists(static_cast<UINT>(ids.size()), ids.data(), &array);
            if (report("SHCreateShellItemArrayFromIDLists", hr) && array)
            {
                DWORD count = 0;
                IShellItem* item = nullptr;
                hr = array->GetCount(&count);
                std::cerr << "Shell recreation: item count=" << count << '\n';
                if (report("GetCount", hr) && count == 1)
                {
                    hr = array->GetItemAt(0, &item);
                    if (report("GetItemAt", hr) && item)
                    {
                        PWSTR path = nullptr;
                        hr = item->GetDisplayName(SIGDN_FILESYSPATH, &path);
                        if (report("GetDisplayName", hr) && path)
                        {
                            // Shell may return a different spelling of the same directory.
                            // Require identity of the actual filesystem object, not its name.
                            std::error_code ec;
                            recreated = fs::equivalent(src, fs::path(path), ec) && !ec;
                            std::cerr << "Shell recreation: same filesystem object=" << recreated
                                      << ", filesystem error=" << ec.value() << '\n';
                            if (!recreated)
                                std::wcerr << L"Expected: " << src.wstring()
                                           << L"\nActual: " << path << L'\n';
                        }
                        CoTaskMemFree(path);
                    }
                    if (item) item->Release();
                }
            }
            if (array) array->Release();
            CoUninitialize();
        });
        shellWorker.join();
        Check(recreated, "recreate Shell item independently of original COM apartment");

        HANDLE reader = nullptr, writer = nullptr;
        Check(CreatePipe(&reader, &writer, nullptr, 0) != FALSE, "create blocked I/O fixture");
        HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        Check(ready && done, "create cancellation fixture events");
        DWORD readError = ERROR_SUCCESS;
        std::thread ioWorker([&] {
            HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            WorkerCancelMonitor monitor;
            SetEvent(ready);
            char byte = 0;
            DWORD read = 0;
            if (!ReadFile(reader, &byte, 1, &read, nullptr)) readError = GetLastError();
            monitor.Stop();
            if (SUCCEEDED(hr)) CoUninitialize();
            SetEvent(done);
        });
        const bool started = WaitForSingleObject(ready, 5000) == WAIT_OBJECT_0;
        g_ProgressCancelRequested.store(true);
        const bool stopped = WaitForSingleObject(done, 5000) == WAIT_OBJECT_0;
        if (!stopped) { DWORD written = 0; WriteFile(writer, "x", 1, &written, nullptr); }
        ioWorker.join();
        g_ProgressCancelRequested.store(false);
        CloseHandle(reader); CloseHandle(writer); CloseHandle(ready); CloseHandle(done);
        Check(started && stopped && readError == ERROR_OPERATION_ABORTED, "interrupt blocked synchronous read");
        return 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << "FAIL: " << e.what() << '\n';
        return 1;
    }
}
