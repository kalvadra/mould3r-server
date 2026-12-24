// ===========================================================================
// App.cpp — the Mould3r compute server's entry point.
//
// The same program is its own worker: launched as
//     Mould3rServer.exe --mesh-worker | --fill-worker <in> <out>
// it solves that one job and exits, with no window (see core/m3sim/MeshWorker.h).
// ===========================================================================
#include <wx/wx.h>
#include <wx/snglinst.h>

#include <filesystem>
#include <memory>

#include "MeshWorker.h"
#include "ServerWindow.h"

class ServerApp : public wxApp
{
public:
    bool OnInit() override
    {
        // Worker mode: before anything else, and without a window.
        if (argc >= 4)
        {
            int (*run)(const std::filesystem::path&, const std::filesystem::path&) = nullptr;
            if (argv[1] == kMeshWorkerSwitch) run = &RunMeshWorker;
            else if (argv[1] == kFillWorkerSwitch) run = &RunFillWorker;
            if (run)
            {
                m_worker = true;
                m_exitCode = run(std::filesystem::path(argv[2].ToStdWstring()), std::filesystem::path(argv[3].ToStdWstring()));
                return true;
            }
        }

#if defined(__WXMSW__) && wxCHECK_VERSION(3, 3, 0)
        MSWEnableDarkMode(DarkMode_Always);   // title bar, list header and scroll bars to match ours
#endif
        SetAppName("Mould3rServer");   // names the settings and data folders
        SetAppDisplayName("Mould3r Compute Server");
        m_single = std::make_unique<wxSingleInstanceChecker>();
        if (m_single->IsAnotherRunning())
        {
            wxMessageBox("The server is already running. If you don't see its window, look for its icon "
                         "near the clock and double-click it.", "Mould3r Compute Server", wxOK | wxICON_INFORMATION);
            return false;
        }
        (new ServerWindow())->Show();
        return true;
    }
    int OnRun() override { return m_worker ? m_exitCode : wxApp::OnRun(); }

private:
    bool m_worker = false;
    int  m_exitCode = 0;
    std::unique_ptr<wxSingleInstanceChecker> m_single;
};

wxIMPLEMENT_APP(ServerApp);
